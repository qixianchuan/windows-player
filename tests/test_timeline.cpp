// tests/test_timeline.cpp — R92：容器起点归一化 + 解码器 EOF drain 回归
//
// 两条都是"没有 GPU/没有人眼就发现不了"的缺陷：
//   1) MPEG-TS 的 start_time 常见 1.44s。旧实现直接用原始 PTS，
//      进度/时长/字幕/seek 整体偏移，且首帧被误判"已播 1.4s"。
//   2) 视频解码器从不 send_packet(nullptr)。多线程软解在 EOF 时缓存着
//      thread_count 帧，每个文件结尾稳定丢 0.3~0.6s（25fps）。
//
// 素材 third_party/testmedia/t_ts_offset.ts 由 ffmpeg 生成（6s / 25fps / 320x240，
// start_time=1.44s）。测试不需要声卡（素材无音轨），也不需要 Qt。
// 重新生成（仓库自带 ffmpeg，第三方目录不进 git，素材需 -f 单独入库）：
//   third_party\ffmpeg\bin\ffmpeg.exe -y -f lavfi -i testsrc2=size=320x240:rate=25 -t 6 ^
//     -c:v mpeg4 -bf 2 -g 25 -q:v 5 -f mpegts third_party\testmedia\t_ts_offset.ts
// 注意必须是带 B 帧的编码（-bf 2）：无 B 帧时去掉 drain 修复也几乎不丢帧，测试区分不出。
//
//   cmake --build build --config Release --target wp-timeline-tests
//   build\Release\wp-timeline-tests.exe

#include "core/VideoPlayer.h"

#include <chrono>
#include <limits>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_fail = 0;
int g_checks = 0;

void check(const char* what, bool ok, const std::string& detail = std::string())
{
    ++g_checks;
    if (!ok) ++g_fail;
    std::printf("  [%s] %-52s %s\n", ok ? "PASS" : "FAIL", what, detail.c_str());
}

void checkNear(const char* what, double got, double want, double tol)
{
    const bool ok = (got >= want - tol && got <= want + tol);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "got=%.3f want=%.3f±%.3f", got, want, tol);
    check(what, ok, buf);
}

struct FrameLog {
    mutable std::mutex mu;
    std::vector<double> pts;

    void add(double t)
    {
        std::lock_guard<std::mutex> lk(mu);
        pts.push_back(t);
    }
    size_t size() const
    {
        std::lock_guard<std::mutex> lk(mu);
        return pts.size();
    }
    std::vector<double> snapshot() const
    {
        std::lock_guard<std::mutex> lk(mu);
        return pts;
    }
};

bool waitFor(const std::function<bool()>& pred, int timeout_ms)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

// 返回第一条 >= from 的 pts；没有则 -1
double firstAtOrAfter(const std::vector<double>& v, double from)
{
    for (double t : v)
        if (t >= from)
            return t;
    return -1.0;
}

} // namespace

int main()
{
    const std::string path =
        std::string(WP_SOURCE_DIR) + "/third_party/testmedia/t_ts_offset.ts";

    // ---- 0. 素材自检：必须真的带非零 start_time，否则本测试什么也没证明 ----
    {
        AVFormatContext* fc = nullptr;
        if (avformat_open_input(&fc, path.c_str(), nullptr, nullptr) < 0 || !fc) {
            std::printf("cannot open fixture: %s\n", path.c_str());
            return 2;
        }
        avformat_find_stream_info(fc, nullptr);
        const double st = fc->start_time != AV_NOPTS_VALUE
            ? (double)fc->start_time / AV_TIME_BASE : 0.0;
        checkNear("fixture: MPEG-TS start_time ≈ 1.44s", st, 1.44, 0.05);
        avformat_close_input(&fc);
    }

    // ---- 1. 起点归一化 + EOF drain ----
    {
        core::VideoPlayer p;
        std::string err;
        const bool opened = p.open(path, &err);
        check("open .ts", opened, err);
        if (!opened)
            return 1;
        checkNear("duration ≈ 6.0s", p.duration(), 6.0, 0.15);
        checkNear("initial position = 0", p.position(), 0.0, 0.001);
        check("width = 320", p.width() == 320, "got=" + std::to_string(p.width()));

        FrameLog log;
        p.set_yuv_callback([&](const uint8_t* const*, const int*, int, int, double t) {
            log.add(t);
        });
        p.set_frame_callback([&](const uint8_t*, int, int, double t) { log.add(t); });
        p.set_playback_speed(4.0f); // 无音轨：video_loop 按 frame_dur/4 走，6s 片≈1.5s 跑完
        p.start();

        waitFor([&] { return log.size() >= 5; }, 3000);
        const auto early = log.snapshot();
        if (!early.empty())
            checkNear("first frame pts normalized to ~0", early.front(), 0.0, 0.12);
        else
            check("first frame arrives", false);

        // 150 帧（6s×25fps）在 4x 下约 1.5s；给 6s 余量
        waitFor([&] { return log.size() >= 150; }, 6000);
        p.stop();

        const auto v = log.snapshot();
        check("frame count >= 145（drain 尾帧没丢）", v.size() >= 145,
              "got=" + std::to_string(v.size()));
        check("last frame pts > 5.7s（drain 到尾）", !v.empty() && v.back() > 5.7,
              v.empty() ? "no frames" : "got=" + std::to_string(v.back()));
    }

    // ---- 2. 未消费的跳转不能泄漏到下一次 open（同路径也属于新会话） ----
    {
        FrameLog log;
        core::VideoPlayer p;
        std::string err;
        if (!p.open(path, &err)) return 1;
        const auto gen = p.openGeneration();
        check("queue seek before start", p.seek(4.0));
        if (!p.open(path, &err)) return 1;
        check("reopen advances generation", p.openGeneration() != gen);
        p.set_yuv_callback([&](const uint8_t* const*, const int*, int, int, double t) { log.add(t); });
        p.set_frame_callback([&](const uint8_t*, int, int, double t) { log.add(t); });
        check("start reopened session", p.start());
        waitFor([&] { return log.size() > 0; }, 3000);
        p.stop();
        const auto frames = log.snapshot();
        checkNear("reopen drops pending seek: first frame near zero", frames.empty() ? -1.0 : frames.front(), 0.0, 0.12);
    }

    // ---- 3. 同一会话只消费最新目标，不重复补容器起点 ----
    {
        core::VideoPlayer p;
        std::string err;
        if (!p.open(path, &err)) {
            check("open .ts (seek case)", false, err);
            return 1;
        }
        FrameLog log;
        p.set_yuv_callback([&](const uint8_t* const*, const int*, int, int, double t) {
            log.add(t);
        });
        p.set_frame_callback([&](const uint8_t*, int, int, double t) { log.add(t); });
        p.set_playback_speed(4.0f);
        // 先投递 seek 再启动：小文件会被 demux 瞬间读到底（150 包 < 队列 256），
        // 若等播放几帧再 seek，demux 线程已退出，请求无人消费——那是"EOF 后 seek
        // 由桥接层重开文件"的另一个契约，不在本条用例里
        check("queue earlier seek", p.seek(1.0));
        check("queue latest seek", p.seek(4.0));
        check("reject NaN without replacing seek", !p.seek(std::numeric_limits<double>::quiet_NaN()));
        check("reject infinity without replacing seek", !p.seek(std::numeric_limits<double>::infinity()));
        p.start();
        waitFor([&] {
            return firstAtOrAfter(log.snapshot(), 3.5) >= 0;
        }, 3000);
        p.stop();

        const auto frames = log.snapshot();
        // 只看首个 >=3.5s 的帧会放过从头顺播；同时约束第一帧，排除早先的 1s 请求。
        check("latest seek skips early frames", !frames.empty() && frames.front() >= 2.5 && frames.front() <= 4.6,
              frames.empty() ? "no frames" : std::to_string(frames.front()));
        const double landed = firstAtOrAfter(frames, 3.5);
        // 关键帧定位：允许落在目标之前一个 GOP（实测 4.0 → 3.52）。
        // 与上面的首帧检查配合，要求解码能推进到目标附近。
        check("seek(4.0) lands within one GOP", landed >= 3.3 && landed <= 4.6,
              "got=" + std::to_string(landed));
    }

    // 短片可在界面下次获得调度前全部读完。即便等到读包结束才检查，首帧也必须反映起播目标。
    {
        FrameLog log;
        core::VideoPlayer p;
        std::string err;
        if (!p.open(path, &err)) return 1;
        p.set_yuv_callback([&](const uint8_t* const*, const int*, int, int, double t) { log.add(t); });
        p.set_frame_callback([&](const uint8_t*, int, int, double t) { log.add(t); });
        check("invalid start leaves session ready", !p.startAt(std::numeric_limits<double>::quiet_NaN()));
        check("start short clip at requested position", p.startAt(4.0));
        check("short clip fits demux queue", waitFor([&] { return p.finished(); }, 3000));
        waitFor([&] { return log.size() > 0; }, 3000);
        p.stop();
        const auto frames = log.snapshot();
        check("initial seek precedes first decoded frame", !frames.empty() && frames.front() >= 2.5 && frames.front() <= 4.6,
              frames.empty() ? "no frames" : std::to_string(frames.front()));
    }

    if (g_fail)
        std::printf("\nFAILED %d/%d\n", g_fail, g_checks);
    else
        std::printf("\nALL PASSED (%d checks)\n", g_checks);
    return g_fail ? 1 : 0;
}