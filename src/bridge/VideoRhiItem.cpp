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
                              int w, int h, int hdrMode, int maxLum,
                              int colorMatrix, bool fullRange)
{
    active_.store(true); // 有帧到达即进入绘制状态（render() 的 if(active_) 门）
    // 首帧正向锚点：GPU(YUV→Rhi) 与 RGB(provider) 是两条静默切换的路径，
    // 而 "[video] 首帧到达 provider" 只在 RGB 回退路径打印。黑屏时靠这行判断
    // GPU 路径到底有没有收到帧（有它=帧到了渲染端，问题在 QML 层或着色器）
    if (!firstFrameLogged_.exchange(true))
        fprintf(stderr, "[rhi] 首帧 YUV %dx%d -> GPU 直渲路径激活\n", w, h);
    // 尺寸非法直接拒收：下面的 memcpy 会按 stride×行高读满整块，
    // 负 stride 或空指针会立刻越界。正常路径由内核保证是 YUV420P 正尺寸
    if (!src || !src[0] || !src[1] || !src[2] || w <= 0 || h <= 0
        || stride[0] <= 0 || stride[1] <= 0 || stride[2] <= 0) {
        fprintf(stderr, "[rhi] presentYuv 参数非法（%dx%d），丢帧\n", w, h);
        return;
    }
    {
        QMutexLocker lk(&mu_);
        pending_.valid = true;
        pending_.w = w;
        pending_.h = h;
        pending_.hdrMode = hdrMode;
        pending_.maxLum = maxLum;
        pending_.colorMatrix = colorMatrix;
        pending_.fullRange = fullRange;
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

// R25：字幕位图入口。valid 与 w/h 分离，"无字幕"同样要同步给渲染线程，
// 否则渲染线程无法区分"这帧没喂字幕"与"这帧确定没有字幕"。
void VideoRhiItem::presentSubtitle(int w, int h, const uint8_t* rgba)
{
    {
        QMutexLocker lk(&mu_);
        subPending_.valid = true;
        if (rgba && w > 0 && h > 0) {
            subPending_.w = w;
            subPending_.h = h;
            subPending_.rgba.assign(rgba, rgba + size_t(w) * size_t(h) * 4u);
        } else {
            subPending_.w = 0;
            subPending_.h = 0;
            subPending_.rgba.clear();
        }
    }
    QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
}

// R29：画面调节——参数存 atomics，渲染线程 render() 每帧读取填 ubuf，
// 滑杆拖动即生效（R11：即使暂停、没有新帧，也靠 uniformDirty_ 单独刷新 48B）
void VideoRhiItem::setAdjust(float brightness, float contrast, float saturation, float temp)
{
    adjBrightness_.store(brightness);
    adjContrast_.store(contrast);
    adjSaturation_.store(saturation);
    adjTemp_.store(temp);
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
    // R29：画面调节参数每帧同步（atomics 读，不持锁）
    const float nb = src->adjBrightness_.load();
    const float nc = src->adjContrast_.load();
    const float ns = src->adjSaturation_.load();
    const float nt = src->adjTemp_.load();
    if (nb != adjB_ || nc != adjC_ || ns != adjS_ || nt != adjT_)
        uniformDirty_ = true; // R11：暂停态下也要重传 uniform
    adjB_ = nb;
    adjC_ = nc;
    adjS_ = ns;
    adjT_ = nt;
    QMutexLocker lk(&src->mu_);
    if (src->pending_.valid) {
        frame_ = std::move(src->pending_);
        src->pending_ = {};
        framesUploaded_ = false; // 新帧待上传
    }
    if (src->subPending_.valid) {
        sub_ = std::move(src->subPending_);
        src->subPending_ = {};
        subUploaded_ = false; // 新字幕待上传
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
    // R25：字幕层纹理 —— 与视频帧同尺寸的 RGBA8（预乘 alpha）
    if (texSub_) { texSub_->destroy(); delete texSub_; texSub_ = nullptr; }
    texSubSize_ = texSize_;
    texSub_ = rhi_->newTexture(QRhiTexture::RGBA8, texSubSize_, 1, QRhiTexture::UsedAsTransferSource);
    texSub_->create();
    subUploaded_ = false; // 新纹理内容是未定义的，必须等下一帧字幕重新上传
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
    // 字幕 srb：单张纹理 + 同一个采样器（边缘 clamp，避免字幕贴边被拉伸出杂色）
    if (srbSub_) srbSub_->destroy();
    else srbSub_ = rhi_->newShaderResourceBindings();
    srbSub_->setBindings({
        QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage, texSub_, sampler_),
    });
    srbSub_->create();

    // delete 后立即置空：若下方 shader 校验失败提前 return，避免 pipeline_ 成为悬垂非空指针（UAF）
    if (pipeline_) { pipeline_->destroy(); delete pipeline_; pipeline_ = nullptr; }
    if (pipelineSub_) { pipelineSub_->destroy(); delete pipelineSub_; pipelineSub_ = nullptr; }
    auto loadQsb = [](const QString& path) -> QShader {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            fprintf(stderr, "[rhi] shader 缺失: %s\n", path.toUtf8().constData());
        return QShader::fromSerialized(f.readAll());
    };
    const QShader vs = loadQsb(":/shaders/app/shaders/yuv.vert.qsb");
    const QShader fs = loadQsb(":/shaders/app/shaders/yuv.frag.qsb");
    if (!vs.isValid() || !fs.isValid()) {
        // 失败时不能就此固化：函数开头已把 texSize_ 写成新尺寸，
        // render() 的重建条件（texSize_ != 帧尺寸）随即为假 → 永不重试 → 永久黑屏。
        // 清回空尺寸让下一帧重进本函数，再用 pipelineRetry_ 节流避免每帧重建纹理
        constexpr int kMaxRetries = 30; // ~0.5s@60fps，足够覆盖资源异步就绪
        if (++pipelineRetry_ <= kMaxRetries) {
            texSize_ = {};
            return;
        }
        fprintf(stderr, "[rhi] shader 连续 %d 次不可用，放弃本片 GPU 路径（保持黑屏）\n",
                pipelineRetry_);
        // 放弃后仍要清空 texSize_，否则下面每帧都会进本函数做无谓的纹理重建
        texSize_ = {};
        return;
    }
    pipelineRetry_ = 0; // 重建成功，重置节流计数
    QRhiVertexInputLayout inputLayout;
    inputLayout.setBindings({ { 4 * sizeof(float) } });
    inputLayout.setAttributes({
        { 0, 0, QRhiVertexInputAttribute::Float2, 0 },
        { 0, 1, QRhiVertexInputAttribute::Float2, 8 },
    });

    pipeline_ = rhi_->newGraphicsPipeline();
    pipeline_->setShaderStages({
        QRhiShaderStage(QRhiShaderStage::Vertex, vs),
        QRhiShaderStage(QRhiShaderStage::Fragment, fs),
    });
    pipeline_->setShaderResourceBindings(srb_);
    pipeline_->setVertexInputLayout(inputLayout);
    pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipeline_->setCullMode(QRhiGraphicsPipeline::None);
    pipeline_->setRenderPassDescriptor(rt->renderPassDescriptor());
    pipeline_->create();

    // R25 字幕管线：顶点阶段复用 yuv.vert（同一套 quad 与 UV 约定），只换片元阶段。
    // 混合公式必须是预乘 alpha 的 One / OneMinusSrcAlpha —— CPU 侧合成时已把 rgb 乘过
    // 覆盖度与不透明度，若这里再用 SrcAlpha 会乘第二次，字幕会整体发暗。
    const QShader fsSub = loadQsb(":/shaders/app/shaders/sub.frag.qsb");
    if (fsSub.isValid()) {
        pipelineSub_ = rhi_->newGraphicsPipeline();
        pipelineSub_->setShaderStages({
            QRhiShaderStage(QRhiShaderStage::Vertex, vs),
            QRhiShaderStage(QRhiShaderStage::Fragment, fsSub),
        });
        pipelineSub_->setShaderResourceBindings(srbSub_);
        pipelineSub_->setVertexInputLayout(inputLayout);
        pipelineSub_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
        pipelineSub_->setCullMode(QRhiGraphicsPipeline::None);
        pipelineSub_->setRenderPassDescriptor(rt->renderPassDescriptor());
        QRhiGraphicsPipeline::TargetBlend sb;
        sb.enable = true;
        sb.srcColor = QRhiGraphicsPipeline::One;
        sb.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        sb.srcAlpha = QRhiGraphicsPipeline::One;
        sb.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        pipelineSub_->setTargetBlends({ sb });
        pipelineSub_->create();
    } else {
        fprintf(stderr, "[rhi] sub.frag.qsb 无效，特效字幕层不可用（视频路径不受影响）\n");
    }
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
        if (texSub_)   { delete texSub_;   texSub_   = nullptr; }
        if (srbSub_)   { delete srbSub_;   srbSub_   = nullptr; }
        if (pipelineSub_) { delete pipelineSub_; pipelineSub_ = nullptr; }
        for (auto& t : tex_) { if (t) { t->destroy(); delete t; } t = nullptr; }
        texSize_ = {};
        texSubSize_ = {};
        subLogged_ = false;
        pipelineRetry_ = 0; // 新 RHI 下资源全部重建，重试节流归零
    }
    if (!vbuf_) {
        vbuf_ = rhi_->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(kQuad));
        vbuf_->create();
        QRhiResourceUpdateBatch* b = rhi_->nextResourceUpdateBatch();
        b->uploadStaticBuffer(vbuf_, kQuad);
        cb->resourceUpdate(b); // 顶点数据提交（initialize 时 cb 可用）
    }
    if (!ubuf_) {
        // R29：ColorInfo 布局扩到 vec2+float×3+vec4 = 48 字节（std140：vec4 对齐 16）
        // uniform buffer 48 字节：std140 下 rangeScale(8)+对齐、hdrMode、maxLum、
        // 对齐填充、adjust(vec4)。改 yuv.frag 里的 ColorInfo 布局时这里必须同步改 ——
        // 小了会让 updateDynamicBuffer 写超界，RHI 静默丢弃超出部分，
        // 表现为"参数永远是默认值"，不报错。
        ubuf_ = rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, 48);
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
        // pipelineRetry_ 超限 = 已确认 shader 不可用，不再重试（否则每帧重建纹理）
        if (pipelineRetry_ > 30) {
            cb->beginPass(renderTarget(), QColor(0.f, 0.f, 0.f, 1.f),
                          QRhiDepthStencilClearValue(1.f, 0), batch);
            cb->endPass();
            return;
        }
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
    }
    // uniform 单独一门：新帧要传（色彩矩阵随帧变），暂停时画面调节也要传。
    // R11：原实现把它锁在 !framesUploaded_ 里，暂停拖亮度/对比度/饱和度/色温全无反应。
    if (!framesUploaded_ || uniformDirty_) {
        // ---- 色彩矩阵与色域范围 ----------------------------------------
        // 优先用流元数据（colorSpace / colorRange，来自内核 open 时解析的
        // color_space / color_range）。流未标注时才按帧高兜底 —— 那是本项
        // 修复前的唯一依据，实测会在两类内容上偏色：
        //   · >=720p 的 BT.601 内容（老 DVD / 模拟录制 / 早期监控录屏）
        //   · <720p  的 BT.709 内容（网络小视频、竖屏短视频）
        // 偏差量实测：饱和色最大 39/255(15%)，中性色 0 —— 所以第一眼
        // 看不出来，看久了只觉得"发闷/发艳"，属最难自查的一类缺陷。
        //
        // rangeScale = (偏移, 缩放)：
        //   limited (16-235 / 16-240) → (16/255, 255/219)
        //   full    (0-255)            → (0,     255/255)
        // 色度分量按 limited 标定展开时缩放应为 255/224（与 Y 的 219 不同），
        // 但历史上一直沿用 255/219 —— 差值在 ±0.5% 量级，肉眼不可见，
        // 而改动它会让所有画面整体偏色。保持原值，此处仅标注，不动。
        const bool use709 = frame_.colorMatrix > 0
                          ? (frame_.colorMatrix == 709)
                          : (texSize_.height() >= 720);
        const float yScale = frame_.fullRange ? 255.f / 255.f : 255.f / 219.f;
        const float yOff   = frame_.fullRange ? 0.f : 16.f / 255.f;
        const float range[12] = { yOff, yScale, use709 ? 1.f : 0.f,
                                  (float)frame_.hdrMode,
                                  (float)frame_.maxLum,
                                  0.f, 0.f, 0.f,       // offset 16~31：std140 对齐填充
                                  adjB_, adjC_, adjS_, adjT_ };
        batch->updateDynamicBuffer(ubuf_, 0, sizeof(range), range);
        framesUploaded_ = true;
        uniformDirty_ = false;
    }

    // R25：字幕位图上传（只在内容/位置变化时才会被调用方喂新数据）
    if (!subUploaded_) {
        const bool sizeOk = sub_.valid && sub_.w > 0 && sub_.h > 0 && texSub_
            && sub_.w == texSubSize_.width() && sub_.h == texSubSize_.height()
            && sub_.rgba.size() == size_t(sub_.w) * size_t(sub_.h) * 4u;
        if (sizeOk) {
            QRhiTextureSubresourceUploadDescription desc(sub_.rgba.data(), quint32(sub_.rgba.size()));
            desc.setDataStride(quint32(sub_.w * 4));
            batch->uploadTexture(texSub_, QRhiTextureUploadDescription(
                { QRhiTextureUploadEntry(0, 0, desc) }));
            if (!subLogged_) {
                subLogged_ = true;
                fprintf(stderr, "[rhi] 首帧字幕 %dx%d -> 字幕叠加层激活\n", sub_.w, sub_.h);
            }
        }
        subUploaded_ = true;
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
        // R25：字幕层叠在视频之上（同一 pass 内第二次 draw，预乘 alpha 混合）
        // 只在"这一帧确实有字幕"时画；无字幕时不画，视频层已把上一帧整幅覆盖掉
        if (pipelineSub_ && sub_.valid && sub_.w > 0 && sub_.h > 0) {
            cb->setGraphicsPipeline(pipelineSub_);
            cb->setShaderResources();
            cb->setVertexInput(0, 1, &binding);
            cb->draw(4);
        }
    }
    cb->endPass();
}
