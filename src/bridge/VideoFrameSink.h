// VideoFrameSink.h — 解码线程 → QML Image 之间的 RGB 帧交接
//
// 把"帧状态"从 QQuickImageProvider 里抽出来（原因见 VideoImageProvider.h）：
// provider 实例的所有权归 Qt 引擎（addImageProvider 或接管指针、或内部值复制），
// 两种路径下 provider 对象本身的存亡不由我们决定。帧数据若放在 provider 成员里，
// 就会随副本分裂（QImage 共享计数跨副本、mutex 被一并复制 → UB）。
// 抽成独立对象后：provider 无状态（可自由复制/释放），数据只有一个权威副本。
#pragma once

#include <QImage>
#include <QString>
#include <cstdint>
#include <cstdio>
#include <mutex>

class VideoFrameSink {
public:
    // 解码线程调用：深拷贝存帧。
    // 参数校验缺一不可——QImage 对非正尺寸/空指针会构造出引用野指针的脏图，
    // 后续任何一次浅拷贝都会把野指针扩散到 Qt 的纹理缓存里。
    void publish(const uint8_t* rgb, int w, int h)
    {
        if (!rgb || w <= 0 || h <= 0)
            return;
        QImage img(rgb, w, h, w * 3, QImage::Format_RGB888);
        QImage copy = img.copy(); // 深拷贝：rgb 指向的内核缓冲下一帧就被覆写
        if (copy.isNull())
            return;
        std::lock_guard<std::mutex> lk(mu_);
        image_ = std::move(copy);
        if (!logged_first_) {
            fprintf(stderr, "[video] 首帧到达 sink: %dx%d\n", w, h);
            logged_first_ = true;
        }
    }

    // QML 引擎（渲染线程/主线程）调用：取当前帧的拷贝
    QImage acquire(const QString& id, QSize* size) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!logged_req_) { // 诊断锚点：确认 QML 确实来取图了
            fprintf(stderr, "[qml] requestImage id=\"%s\" image=%dx%d\n",
                    id.toUtf8().constData(), image_.width(), image_.height());
            logged_req_ = true;
        }
        if (image_.isNull())
            return QImage();
        if (size)
            *size = image_.size();
        return image_;
    }

private:
    mutable std::mutex mu_;
    mutable QImage image_;
    mutable bool logged_req_ = false;
    bool logged_first_ = false;
};
