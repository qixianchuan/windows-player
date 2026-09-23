// PacketQueue.h — 读包线程与解码线程之间的有界队列（生产者消费者，M3）
// 元素为独立引用计数的 AVPacket*，队列拥有所有权；nullptr 作为 EOF 哨兵
#pragma once

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <queue>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace core {

class PacketQueue {
public:
    explicit PacketQueue(size_t limit = 256) : limit_(limit) {}

    // 阻塞式入队；队列已关闭或被 flush（世代变化）时丢弃并释放。
    // 返回 true=已入队；false=本包属旧世代/已关闭，已被释放（调用方应丢弃、回循环头重新取 seek 请求）
    bool push(AVPacket* pkt)
    {
        std::unique_lock<std::mutex> lk(mu_);
        const uint64_t gen = gen_;
        full_cv_.wait(lk, [&] { return q_.size() < limit_ || closed_ || gen_ != gen; });
        if (closed_ || gen_ != gen) { // 关闭或期间被 flush：丢弃旧世代包
            if (pkt) av_packet_free(&pkt);
            return false;
        }
        q_.push(pkt);
        lk.unlock();
        empty_cv_.notify_one();
        return true;
    }

    // 阻塞式出队；nullptr = EOF 哨兵或已关闭
    AVPacket* pop()
    {
        std::unique_lock<std::mutex> lk(mu_);
        empty_cv_.wait(lk, [&] { return !q_.empty() || closed_; });
        if (q_.empty()) return nullptr;
        AVPacket* pkt = q_.front();
        q_.pop();
        lk.unlock();
        full_cv_.notify_one();
        return pkt;
    }

    size_t size() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return q_.size();
    }

    // 关闭队列（唤醒所有等待者；复用前需 reset）
    void close()
    {
        std::lock_guard<std::mutex> lk(mu_);
        closed_ = true;
        empty_cv_.notify_all();
        full_cv_.notify_all();
    }

    // 清空队列内容但保持可用（seek 时冲刷用）；唤醒等满位的 push
    void flush()
    {
        std::lock_guard<std::mutex> lk(mu_);
        while (!q_.empty()) {
            AVPacket* pkt = q_.front();
            q_.pop();
            av_packet_free(&pkt);
        }
        ++gen_; // 作废阻塞在 push 上的生产者：使其醒后丢弃旧包，不再把满队列重新填回
        full_cv_.notify_all();
    }

    // 清空并复位为可用状态（重新 open 前调用）
    void reset()
    {
        std::lock_guard<std::mutex> lk(mu_);
        while (!q_.empty()) {
            AVPacket* pkt = q_.front();
            q_.pop();
            av_packet_free(&pkt);
        }
        closed_ = false;
    }

private:
    std::queue<AVPacket*> q_;
    size_t limit_;
    bool closed_ = false;
    uint64_t gen_ = 0; // flush 递增；push 据此判断所持包是否已过期
    mutable std::mutex mu_;
    std::condition_variable full_cv_, empty_cv_;
};

} // namespace core
