// VideoImageProvider.h — 把内核解码线程产出的 RGB 帧交给 QML 显示
// QML 端 <Image> 的 source 填 "image://videoframes/frame"，配合
// requestId 变化触发重新取图。取图与解码线程通过互斥锁交接同一块缓冲
#pragma once

#include <QImage>
#include <QQuickImageProvider>
#include <cstdio>
#include <mutex>

class VideoImageProvider : public QQuickImageProvider {
public:
    explicit VideoImageProvider()
        : QQuickImageProvider(QQuickImageProvider::Image) {}

    // QML 引擎在渲染线程/主线程调用；返回最近一帧的拷贝
    QImage requestImage(const QString& id, QSize* size, const QSize& requested) override
    {
        Q_UNUSED(requested);
        std::lock_guard<std::mutex> lk(mu_);
        if (!logged_req_) { // 诊断：确认 QML 确实来取图了
            fprintf(stderr, "[qml] requestImage id=\"%s\" image=%dx%d\n",
                    id.toUtf8().constData(), image_.width(), image_.height());
            logged_req_ = true;
        }
        if (image_.isNull())
            return QImage();
        if (size) *size = image_.size();
        return image_;
    }

    // 解码线程回调里调用：深拷贝存帧（回调给的 rgb_buf_ 下一帧就会被覆盖）
    void updateFrame(const uint8_t* rgb, int w, int h)
    {
        QImage img(rgb, w, h, w * 3, QImage::Format_RGB888);
        std::lock_guard<std::mutex> lk(mu_);
        image_ = img.copy();
        if (!logged_first_) { // 诊断：确认帧确实到达了 provider
            fprintf(stderr, "[video] 首帧到达 provider: %dx%d\n", w, h);
            logged_first_ = true;
        }
    }

private:
    std::mutex mu_;
    QImage image_;
    bool logged_first_ = false;
    bool logged_req_ = false;
};
