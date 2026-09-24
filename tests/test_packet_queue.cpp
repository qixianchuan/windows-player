// test_packet_queue.cpp — PacketQueue 单元测试（R41 补 R22 评审修复的回归网）
// 被测：世代计数 flush（push 阻塞中的生产者醒来丢弃旧包，不再把满队列重新填回）
// 依赖：仅 FFmpeg 头（av_packet_alloc）+ std；零 Qt
#include "core/PacketQueue.h"

#include <cstdio>
#include <thread>
#include <chrono>

using core::PacketQueue;

static int fails = 0;

#define CHECK(cond, msg) do { \
    if (cond) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s\n", msg); ++fails; } \
} while (0)

int main()
{
    // 1) 基本 push/pop/fifo
    //    注意：push 所有权移交队列，pop 取回后由调用方 free
    {
        PacketQueue q(4);
        AVPacket* a = av_packet_alloc();
        AVPacket* b = av_packet_alloc();
        q.push(a); q.push(b);
        CHECK(q.pop() == a, "FIFO：先入先出（a 先出）");
        CHECK(q.pop() == b, "FIFO：b 后出");
        av_packet_free(&a); av_packet_free(&b); // pop 取回，这里才归我们
    }

    // 2) flush 后 pop 返回 nullptr（关闭语义不变）
    //    注意：flush 只清队列不置 closed_——空且未关的队列上 pop() 会阻塞，
    //    消费端感知"队列已空"必须经 close()（内核中 demux 退出时正是这么做的）。
    //    所有权：flush 会释放队列内的包，main 不再 free（否则双重释放）
    {
        PacketQueue q(4);
        AVPacket* a = av_packet_alloc();
        q.push(a); // 所有权移交队列
        q.flush(); // flush 内部已 av_packet_free(a)
        q.close();
        CHECK(q.pop() == nullptr, "flush+close 后 pop 返回 nullptr");
    }

    // 3) 世代计数：flush 唤醒阻塞中的生产者，其旧包被丢弃释放
    //    注意：flush 只清队列不关闭——空队列上 pop() 会阻塞，测完须 close() 再 pop
    {
        PacketQueue q(1);
        AVPacket* fill = av_packet_alloc();
        q.push(fill); // 队列满（limit=1），所有权归队列
        AVPacket* late = av_packet_alloc();
        std::thread producer([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            q.push(late); // 阻塞在 full_cv_；flush 后应被丢弃并释放
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        q.flush();        // bump 世代 → 唤醒 producer
        producer.join();
        // flush 后新 push（新世代）应正常入队
        AVPacket* fresh = av_packet_alloc();
        CHECK(q.push(fresh), "flush 后新世代 push 返回 true");
        q.close(); // 避免 pop 在空队列上阻塞（flush 不等于 close）
        CHECK(q.pop() == fresh, "close 前入队的新包可正常取出");
        av_packet_free(&fresh);
        CHECK(q.pop() == nullptr, "close 后 pop 返回 nullptr");
    }

    // 4) close 后 push 丢弃并返回 false
    {
        PacketQueue q(2);
        q.close();
        AVPacket* a = av_packet_alloc();
        CHECK(!q.push(a), "close 后 push 返回 false");
        // push 已释放包（不泄漏），无需再 free
    }

    printf(fails == 0 ? "ALL PASS\n" : "%d FAILURES\n", fails);
    return fails == 0 ? 0 : 1;
}
