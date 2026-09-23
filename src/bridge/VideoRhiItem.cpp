#include "VideoRhiItem.h"

#include <QFile>
#include <cstdio>

// 顶点：两三角全屏 quad（pos2 + uv2）。UV 翻转适配 RHI 的 V 向下约定
static const float kQuad[] = {
    -1.f, -1.f, 0.f, 1.f,
     1.f, -1.f, 1.f, 1.f,
    -1.f,  1.f, 0.f, 0.f,
     1.f,  1.f, 1.f, 0.f,
};

VideoRhiItem::VideoRhiItem(QQuickItem* parent)
    : QQuickRhiItem(parent)
{
    setSampleCount(1);
}

void VideoRhiItem::presentYuv(const uint8_t* const src[3], const int stride[3],
                              int w, int h)
{
    active_.store(true); // 有帧到达即进入绘制状态（render() 的 if(active_) 门）
    // 首帧正向锚点：GPU(YUV→Rhi) 与 RGB(provider) 是两条静默切换的路径，
    // 而 "[video] 首帧到达 provider" 只在 RGB 回退路径打印。黑屏时靠这行判断
    // GPU 路径到底有没有收到帧（有它=帧到了渲染端，问题在 QML 层或着色器）
    if (!firstFrameLogged_.exchange(true))
        fprintf(stderr, "[rhi] 首帧 YUV %dx%d -> GPU 直渲路径激活\n", w, h);
    {
        QMutexLocker lk(&mu_);
        pending_.valid = true;
        pending_.w = w;
        pending_.h = h;
        for (int p = 0; p < 3; ++p) {
            pending_.stride[p] = stride[p];
            const size_t bytes = size_t(stride[p]) * size_t(p == 0 ? h : (h + 1) / 2);
            auto& dst = pending_.planes[p];
            dst.resize(bytes);
            memcpy(dst.data(), src[p], bytes);
        }
    }
    const bool sizeChanged = frameW_.exchange(w) != w || frameH_.exchange(h) != h;
    if (sizeChanged)
        emit frameSizeChanged();
    // presentYuv 由解码线程调用；QQuickItem::update() 只允许 GUI 线程，
    // 直接调用会刷 "Updates can only be scheduled from GUI thread" 警告
    // （长时间运行下实测可恶化为 0xc0000005 崩溃），必须排队投递
    QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
}

QQuickRhiItemRenderer* VideoRhiItem::createRenderer()
{
    return new VideoRhiRenderer;
}

// ---- 渲染线程 ----

void VideoRhiRenderer::synchronize(QQuickRhiItem* item)
{
    auto* src = static_cast<VideoRhiItem*>(item);
    active_ = src->active_.load();
    QMutexLocker lk(&src->mu_);
    if (src->pending_.valid) {
        frame_ = std::move(src->pending_);
        src->pending_ = {};
        framesUploaded_ = false; // 新帧待上传
    }
}

void VideoRhiRenderer::rebuildPipeline(QRhiRenderTarget* rt)
{
    // 尺寸变化：重建三张 R8 纹理与 srb
    texSize_ = QSize(frame_.w, frame_.h);
    for (int p = 0; p < 3; ++p) {
        if (tex_[p]) { tex_[p]->destroy(); delete tex_[p]; }
        const QSize sz(p == 0 ? texSize_ : QSize((texSize_.width() + 1) / 2,
                                                 (texSize_.height() + 1) / 2));
        tex_[p] = rhi_->newTexture(QRhiTexture::R8, sz, 1, QRhiTexture::UsedAsTransferSource);
        tex_[p]->create();
    }
    if (!sampler_) {
        sampler_ = rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
                                    QRhiSampler::None, QRhiSampler::ClampToEdge,
                                    QRhiSampler::ClampToEdge);
        sampler_->create();
    }
    if (srb_) srb_->destroy();
    else srb_ = rhi_->newShaderResourceBindings();
    srb_->setBindings({
        QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage, tex_[0], sampler_),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, tex_[1], sampler_),
        QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, tex_[2], sampler_),
        QRhiShaderResourceBinding::uniformBuffer(3, QRhiShaderResourceBinding::FragmentStage, ubuf_),
    });
    srb_->create();

    // delete 后立即置空：若下方 shader 校验失败提前 return，避免 pipeline_ 成为悬垂非空指针（UAF）
    if (pipeline_) { pipeline_->destroy(); delete pipeline_; pipeline_ = nullptr; }
    auto loadQsb = [](const QString& path) -> QShader {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            fprintf(stderr, "[rhi] shader 缺失: %s\n", path.toUtf8().constData());
        return QShader::fromSerialized(f.readAll());
    };
    const QShader vs = loadQsb(":/shaders/app/shaders/yuv.vert.qsb");
    const QShader fs = loadQsb(":/shaders/app/shaders/yuv.frag.qsb");
    if (!vs.isValid() || !fs.isValid()) {
        fprintf(stderr, "[rhi] shader 无效，回退 RGB 路径\n");
        return;
    }
    pipeline_ = rhi_->newGraphicsPipeline();
    pipeline_->setShaderStages({
        QRhiShaderStage(QRhiShaderStage::Vertex, vs),
        QRhiShaderStage(QRhiShaderStage::Fragment, fs),
    });
    pipeline_->setShaderResourceBindings(srb_);
    QRhiVertexInputLayout inputLayout;
    inputLayout.setBindings({ { 4 * sizeof(float) } });
    inputLayout.setAttributes({
        { 0, 0, QRhiVertexInputAttribute::Float2, 0 },
        { 0, 1, QRhiVertexInputAttribute::Float2, 8 },
    });
    pipeline_->setVertexInputLayout(inputLayout);
    pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipeline_->setCullMode(QRhiGraphicsPipeline::None);
    pipeline_->setRenderPassDescriptor(rt->renderPassDescriptor());
    pipeline_->create();
}

void VideoRhiRenderer::initialize(QRhiCommandBuffer* cb)
{
    if (rhi_ != rhi()) {
        rhi_ = rhi();
        // rhi 变更：全部重建。旧 RHI 资源必须先 delete（QRhiResource 析构会自动 destroy），
        // 否则只置空指针会把 C++ 堆对象永久泄漏（此前仅 tex_ 做了释放）
        if (sampler_)  { delete sampler_;  sampler_  = nullptr; }
        if (pipeline_) { delete pipeline_; pipeline_ = nullptr; }
        if (srb_)      { delete srb_;      srb_      = nullptr; }
        if (vbuf_)     { delete vbuf_;     vbuf_     = nullptr; }
        if (ubuf_)     { delete ubuf_;     ubuf_     = nullptr; }
        for (auto& t : tex_) { if (t) { t->destroy(); delete t; } t = nullptr; }
        texSize_ = {};
    }
    if (!vbuf_) {
        vbuf_ = rhi_->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(kQuad));
        vbuf_->create();
        QRhiResourceUpdateBatch* b = rhi_->nextResourceUpdateBatch();
        b->uploadStaticBuffer(vbuf_, kQuad);
        cb->resourceUpdate(b); // 顶点数据提交（initialize 时 cb 可用）
    }
    if (!ubuf_) {
        ubuf_ = rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, 32);
        ubuf_->create();
    }
}

void VideoRhiRenderer::render(QRhiCommandBuffer* cb)
{
    if (!frame_.valid) {
        // 还没有内容：清屏即可
        QRhiResourceUpdateBatch* b = rhi_->nextResourceUpdateBatch();
        cb->beginPass(renderTarget(), QColor(0.f, 0.f, 0.f, 1.f),
                      QRhiDepthStencilClearValue(1.f, 0), b);
        cb->endPass();
        return;
    }

    QRhiResourceUpdateBatch* batch = rhi_->nextResourceUpdateBatch();

    if (texSize_ != QSize(frame_.w, frame_.h)) {
        rebuildPipeline(renderTarget());
        framesUploaded_ = false;
        if (!pipeline_) { // shader 缺失等致命情况：不再尝试，QML 侧由 renderMode 兜底
            cb->beginPass(renderTarget(), QColor(0.f, 0.f, 0.f, 1.f),
                          QRhiDepthStencilClearValue(1.f, 0), batch);
            cb->endPass();
            return;
        }
    }

    if (!framesUploaded_) {
        for (int p = 0; p < 3; ++p) {
            QRhiTextureSubresourceUploadDescription desc(frame_.planes[p].data(),
                                                         quint32(frame_.planes[p].size()));
            desc.setDataStride(quint32(frame_.stride[p]));
            batch->uploadTexture(tex_[p], QRhiTextureUploadDescription(
                { QRhiTextureUploadEntry(0, 0, desc) }));
        }
        // range/matrix：HDTV(>=720p) 判 709 否则 601；按 limited range（8bit 消费内容事实标准）
        const float is709 = texSize_.height() >= 720 ? 1.f : 0.f;
        const float range[8] = { 16.f / 255.f, 255.f / 219.f, is709, 0.f, 0, 0, 0, 0 };
        batch->updateDynamicBuffer(ubuf_, 0, sizeof(range), range);
        framesUploaded_ = true;
    }

    cb->beginPass(renderTarget(), QColor(0.f, 0.f, 0.f, 1.f),
                  QRhiDepthStencilClearValue(1.f, 0), batch);
    if (active_) {
        cb->setGraphicsPipeline(pipeline_);
        cb->setShaderResources();
        const QSize rs = renderTarget()->pixelSize();
        cb->setViewport(QRhiViewport(0, 0, float(rs.width()), float(rs.height())));
        QRhiCommandBuffer::VertexInput binding(vbuf_, 0);
        cb->setVertexInput(0, 1, &binding);
        cb->draw(4);
    }
    cb->endPass();
}
