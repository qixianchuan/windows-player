// tests/test_audio_clock.cpp - M4 playback-speed clock contract regression test
//
// Covers the pts bookkeeping in AudioOutput::write()/clock() that the atempo
// speed path depends on:
//   * a chunk carrying a real pts (pts_start >= 0) re-bases the buffer end pts
//   * a continuation chunk (pts_start < 0) must keep advancing the end pts,
//     otherwise clock() slides backwards by that chunk's duration
//   * at speed != 1 the buffered device seconds map to content seconds x speed
//
// Needs an audio device handle only; run with the SDL dummy driver so it works
// on machines without a sound card:
//     set SDL_AUDIODRIVER=dummy && wp-core-tests.exe
// No FFmpeg / no Qt dependency.

#include "core/AudioOutput.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
int g_checks = 0;

void check(const char* what, double got, double want)
{
    const double tol = 1e-6;
    const bool ok = (got > want - tol && got < want + tol);
    if (!ok) ++g_fail;
    ++g_checks;
    std::printf("  [%s] %-44s got=%.6f want=%.6f\n", ok ? "PASS" : "FAIL", what, got, want);
}

} // namespace

int main()
{
    core::AudioOutput out;
    std::string err;
    if (!out.open(44100, 2, &err)) {
        std::printf("cannot open audio device (set SDL_AUDIODRIVER=dummy): %s\n", err.c_str());
        return 2;
    }
    // Freeze consumption so used_ only grows: this makes clock() a pure function
    // of the write() calls under test (independent of wall-clock timing).
    out.setPaused(true);

    const int bytes_per_sec = 44100 * 2 * 2;                 // S16 interleaved
    std::vector<uint8_t> blk((size_t)bytes_per_sec, 0);      // exactly 1.0 device second

    std::printf("== speed = 1.0 (swr direct path) ==\n");
    out.setSpeed(1.0f);
    out.write(blk.data(), (int)blk.size(), 1.0);
    check("first chunk: clock == pts_start", out.clock(), 1.0);

    // atempo may hand out several blocks per input frame; only the first one
    // carries a real pts. The clock must not regress (= 0.0 when unaccumulated).
    out.write(blk.data(), (int)blk.size(), -1.0);
    check("continuation chunk: clock does not regress", out.clock(), 1.0);

    std::printf("== speed = 2.0 (atempo path) ==\n");
    out.clear(0.0);
    out.setSpeed(2.0f);
    // 1.0 device second at tempo 2.0 spans 2.0 seconds of content
    out.write(blk.data(), (int)blk.size(), 10.0);
    check("2x first chunk: clock == pts_start", out.clock(), 10.0);

    out.write(blk.data(), (int)blk.size(), -1.0);
    check("2x continuation: accumulated in content seconds", out.clock(), 10.0);

    // ---- R90: a failed switch must not mutate observable state (REVIEW-R5 P2-2) ----
    // 原实现先提交 device_name_ 再校验规格，一旦校验失败就留下"名字指向新设备、
    // 句柄仍指向旧设备"的矛盾状态：currentAudioDevice() 说谎、重试同一设备会被
    // "同名即已在该设备"判成成功（静默空操作）、热插拔判定按错名字查列表。
    // 这里用"不存在的设备名"覆盖可复现的失败路径（SDL 按名字查列表，查不到即失败）
    std::printf("== failed switch must not mutate observable state ==\n");
    {
        core::AudioOutput out2;
        std::string e2;
        if (!out2.open(44100, 2, &e2)) {
            std::printf("  [SKIP] 无法打开音频设备: %s\n", e2.c_str());
        } else {
            const std::string name_before = out2.deviceName();
            const int rate_before = out2.deviceRate();
            const int ch_before = out2.deviceChannels();
            std::string sw_err;
            const bool r1 = out2.switchDevice("no-such-audio-device-r90", &sw_err);
            check("switch to unknown device reports failure", r1 ? 1.0 : 0.0, 0.0);
            check("device name unchanged after failure",
                  out2.deviceName() == name_before ? 1.0 : 0.0, 1.0);
            check("device rate unchanged after failure",
                  out2.deviceRate() == rate_before ? 1.0 : 0.0, 1.0);
            check("device channels unchanged after failure",
                  out2.deviceChannels() == ch_before ? 1.0 : 0.0, 1.0);
            // 关键：重试必须真的再失败一次，而不是被"同名即已在该设备"骗成成功
            std::string sw_err2;
            const bool r2 = out2.switchDevice("no-such-audio-device-r90", &sw_err2);
            check("retry of the same failed device also fails", r2 ? 1.0 : 0.0, 0.0);

            // 旧设备从未被碰过：失败后仍可正常写入（播放不中断）
            out2.clear(0.0);
            out2.setPaused(false);
            const uint64_t w0 = out2.bytes_written();
            std::vector<uint8_t> small(4096, 0);
            out2.write(small.data(), (int)small.size(), 0.0);
            check("device still usable after failed switch",
                  out2.bytes_written() > w0 ? 1.0 : 0.0, 1.0);
            out2.setPaused(true);
            out2.close();
        }
    }

    out.close();
    if (g_fail)
        std::printf("\nFAILED %d/%d\n", g_fail, g_checks);
    else
        std::printf("\nALL PASSED (%d checks)\n", g_checks);
    return g_fail ? 1 : 0;
}
