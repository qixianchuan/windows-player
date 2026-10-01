// VideoImageProvider.h — QML Image 的数据源适配器（无状态）
//
// QML 端 <Image> 的 source 填 "image://videoframes/frame"，配合
// frameTick 变化触发重新取图。
//
// 关键设计（曾导致退出期堆损坏的坑，务必保留）：
//   本类**不持有任何状态**（无 mutex、无 QImage），全部状态在外部的
//   VideoFrameSink 里，构造时注入非拥有指针。
//   原因：QQmlEngine::addImageProvider 有两种重载——
//     · 指针重载 QQmlImageProviderBase*：**接管所有权**，引擎析构时 delete
//     · 引用重载 const QQuickImageProvider&：**内部值复制**一份
//   早期版本把 std::mutex/QImage 直接作为成员，又把 controller 的成员地址交给
//   引擎，于是：带锁的类被值复制（UB：锁状态一并复制，两个副本各持一把锁），
//   且 QImage 的隐式共享计数跨越副本；引擎销毁释放其中一份后，残留的共享计数
//   指向已释放控制块 → STATUS_HEAP_CORRUPTION。堆损坏在 free 时才被检出，
//   堆栈落在 QQmlImageProviderBase::~ 那一帧，很有迷惑性。
//   无状态 + 构造注入使本类同时满足"值复制安全"与"所有权无关"两个要求。
#pragma once

#include <QImage>
#include <QQuickImageProvider>
#include <QString>

#include "VideoFrameSink.h"

class VideoImageProvider : public QQuickImageProvider {
public:
    // sink 生命周期必须覆盖 provider（由 main.cpp 保证：controller 先于 engine 存活）
    explicit VideoImageProvider(VideoFrameSink* sink)
        : QQuickImageProvider(QQuickImageProvider::Image), sink_(sink) {}

    QImage requestImage(const QString& id, QSize* size, const QSize& requested) override
    {
        Q_UNUSED(requested);
        return sink_ ? sink_->acquire(id, size) : QImage();
    }

private:
    VideoFrameSink* sink_ = nullptr; // 非拥有
};
