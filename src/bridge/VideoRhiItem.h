// VideoRhiItem.h — GPU YUV 渲染（R5）+ libass 字幕叠加（R25）：QQuickRhiItem 子类
// 数据流：视频线程 presentYuv()/presentSubtitle() 深拷贝 → item 缓冲（gui 线程锁）→
//        renderer::synchronize() 渲染线程同步点取走 → render() 上传纹理 + shader 合成
#pragma once

#include <QQuickRhiItem>
#include <QMutex>
#include <rhi/qrhi.h>

#include <atomic>
#include <array>
#include <cstdint>
#include <vector>

class VideoRhiRenderer;

class VideoRhiItem : public QQuickRhiItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int frameWidth READ frameWidth NOTIFY frameSizeChanged)
    Q_PROPERTY(int frameHeight READ frameHeight NOTIFY frameSizeChanged)

public:
    explicit VideoRhiItem(QQuickItem* parent = nullptr);

    // 视频线程调用：深拷贝一帧（YUV420 系平面），随后安排重绘
    void presentYuv(const uint8_t* const src[3], const int stride[3], int w, int h,
                    int hdrMode = 0, int maxLum = 0,
                    // 色彩矩阵/色域范围来自流元数据（0=未标注时由渲染层按分辨率兜底）
                    int colorMatrix = 0, bool fullRange = false);

    // R25：视频线程调用，喂一帧字幕位图（与视频帧同尺寸的**预乘 alpha** RGBA8）。
    // rgba 为 nullptr（或 w/h 非正）表示"该时刻无字幕"——不绘制字幕层即可，
    // 视频层每帧整体重绘，上一帧的字幕自然被覆盖，不需要额外的擦除操作。
    void presentSubtitle(int w, int h, const uint8_t* rgba);

    // R29：画面调节（GUI 线程调用）：亮度 -1~1 / 对比度 0~2 / 饱和度 0~2 / 色温 -1~1
    void setAdjust(float brightness, float contrast, float saturation, float temp);

    int frameWidth() const { return frameW_; }
    int frameHeight() const { return frameH_; }

signals:
    void frameSizeChanged();

protected:
    QQuickRhiItemRenderer* createRenderer() override;

private:
    friend class VideoRhiRenderer;
    struct Frame {
        bool valid = false;
        int w = 0, h = 0;
        int hdrMode = 0; // R28：0=SDR 1=PQ 2=HLG（随帧走，换片自动生效）
        int colorMatrix = 0;   // 0=未标注（按分辨率兜底）/ 709 / 601
        bool fullRange = false;// true=full(0-255) / false=limited(16-235)
        int maxLum = 0;  // R54：HDR 白点 nits（0=未知 → shader 按 1000 兜底）
        std::array<std::vector<uint8_t>, 3> planes;
        std::array<int, 3> stride = {0, 0, 0};
    };
    // R25 字幕帧：valid 与 w/h 分离，因为"无字幕"也是一个需要同步给渲染线程的状态
    struct SubFrame {
        bool valid = false;
        int w = 0, h = 0;
        std::vector<uint8_t> rgba; // w*h*4，预乘 alpha
    };
    Frame pending_;     // gui 线程写（mu_），renderer synchronize 读
    SubFrame subPending_;
    QMutex mu_;
    std::atomic<bool> active_{false};
    std::atomic<bool> firstFrameLogged_{false}; // 首帧日志只打一次（黑屏排查的正向锚点）
    // R29：画面调节（setAdjust 写，renderer synchronize 读）
    std::atomic<float> adjBrightness_{0.f}, adjContrast_{1.f}, adjSaturation_{1.f}, adjTemp_{0.f};
    std::atomic<int> frameW_{0}, frameH_{0};
};

// 渲染线程对象：全部 RHI 资源归属这里
class VideoRhiRenderer : public QQuickRhiItemRenderer
{
public:
    // RHI 资源必须显式释放。缺了这个析构，engine 销毁时这批 QRhiTexture/Buffer/
    // Pipeline/SRB 全部泄漏（渲染线程创建、无人 delete）——反复开关窗口会持续
    // 吃掉显存与堆，最终在退出期表现为 0xc0000374 堆损坏。
    // 析构由 Qt 保证在渲染线程执行（QQuickRhiItem 的生命周期契约），
    // 且 delete QRhiResource 时其析构会自动 destroy，无需手工 destroy()
    ~VideoRhiRenderer() override
    {
        for (auto& t : tex_)
            if (t) { t->destroy(); delete t; t = nullptr; }
        if (texSub_) { texSub_->destroy(); delete texSub_; texSub_ = nullptr; }
        if (pipeline_) { delete pipeline_; pipeline_ = nullptr; }
        if (pipelineSub_) { delete pipelineSub_; pipelineSub_ = nullptr; }
        if (srb_) { delete srb_; srb_ = nullptr; }
        if (srbSub_) { delete srbSub_; srbSub_ = nullptr; }
        if (sampler_) { delete sampler_; sampler_ = nullptr; }
        if (vbuf_) { delete vbuf_; vbuf_ = nullptr; }
        if (ubuf_) { delete ubuf_; ubuf_ = nullptr; }
    }

protected:
    void initialize(QRhiCommandBuffer* cb) override;
    void synchronize(QQuickRhiItem* item) override;
    void render(QRhiCommandBuffer* cb) override;

private:
    void rebuildPipeline(QRhiRenderTarget* rt);
    // synchronize 阶段从 item 拷来的最新帧（渲染线程私有）
    VideoRhiItem::Frame frame_; // 借用 item 的 Frame 定义（同型结构）
    VideoRhiItem::SubFrame sub_;
    bool active_ = false;
    // R29：画面调节（synchronize 从 item atomics 拷入，render 填 ubuf）
    float adjB_ = 0.f, adjC_ = 1.f, adjS_ = 1.f, adjT_ = 0.f;
    // R93：画面调节变化时只重传 48B uniform，不依赖"有没有新帧"。
    // 原实现把 uniform 更新塞在 !framesUploaded_ 里，暂停时拖滑杆画面不动（第七轮 review 挂账）。
    bool uniformDirty_ = true;

    QRhi* rhi_ = nullptr;
    std::array<QRhiTexture*, 3> tex_ = {nullptr, nullptr, nullptr};
    QSize texSize_;
    bool framesUploaded_ = false;
    // shader 资源缺失导致重建失败时的重试节流：每帧重试会不停 new/destroy
    // 三张纹理（4K 下每帧几 MB 的显存抖动）。留出窗口让资源有机会就绪，
    // 超窗仍未成功就放弃（黑屏 + 日志已说明原因，总好过每帧重建）
    int pipelineRetry_ = 0;
    QRhiSampler* sampler_ = nullptr;
    QRhiBuffer* vbuf_ = nullptr;
    QRhiBuffer* ubuf_ = nullptr;
    QRhiShaderResourceBindings* srb_ = nullptr;
    QRhiGraphicsPipeline* pipeline_ = nullptr;

    // ---- R25 字幕层：与视频帧同尺寸的第 4 张纹理 + 预乘 alpha 混合管线 ----
    QRhiTexture* texSub_ = nullptr;
    QSize texSubSize_;
    QRhiShaderResourceBindings* srbSub_ = nullptr;
    QRhiGraphicsPipeline* pipelineSub_ = nullptr;
    bool subUploaded_ = false;
    bool subLogged_ = false; // 首个字幕上传的正向锚点，只打一次
};
