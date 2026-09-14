// VideoRhiItem.h — GPU YUV 渲染（R5）：QQuickRhiItem 子类（Qt 6.8 renderer 对象模式）
// 数据流：视频线程 presentYuv() 深拷贝 → item 缓冲（gui 线程锁）→
//        renderer::synchronize() 渲染线程同步点取走 → render() 上传 R8 纹理 + shader 上色
#pragma once

#include <QQuickRhiItem>
#include <QMutex>
#include <rhi/qrhi.h>

#include <atomic>
#include <array>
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
    void presentYuv(const uint8_t* const src[3], const int stride[3], int w, int h);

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
        std::array<std::vector<uint8_t>, 3> planes;
        std::array<int, 3> stride = {0, 0, 0};
    };
    Frame pending_;        // gui 线程写（mu_），renderer synchronize 读
    QMutex mu_;
    std::atomic<bool> active_{false};
    std::atomic<bool> firstFrameLogged_{false}; // 首帧日志只打一次（黑屏排查的正向锚点）
    std::atomic<int> frameW_{0}, frameH_{0};
};

// 渲染线程对象：全部 RHI 资源归属这里
class VideoRhiRenderer : public QQuickRhiItemRenderer
{
protected:
    void initialize(QRhiCommandBuffer* cb) override;
    void synchronize(QQuickRhiItem* item) override;
    void render(QRhiCommandBuffer* cb) override;

private:
    void rebuildPipeline(QRhiRenderTarget* rt);
    // synchronize 阶段从 item 拷来的最新帧（渲染线程私有）
    VideoRhiItem::Frame frame_; // 借用 item 的 Frame 定义（同型结构）
    bool active_ = false;

    QRhi* rhi_ = nullptr;
    std::array<QRhiTexture*, 3> tex_ = {nullptr, nullptr, nullptr};
    QSize texSize_;
    bool framesUploaded_ = false;
    QRhiSampler* sampler_ = nullptr;
    QRhiBuffer* vbuf_ = nullptr;
    QRhiBuffer* ubuf_ = nullptr;
    QRhiShaderResourceBindings* srb_ = nullptr;
    QRhiGraphicsPipeline* pipeline_ = nullptr;
};
