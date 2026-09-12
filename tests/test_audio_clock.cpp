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

    out.close();
    if (g_fail)
        std::printf("\nFAILED %d/%d\n", g_fail, g_checks);
    else
        std::printf("\nALL PASSED (%d checks)\n", g_checks);
    return g_fail ? 1 : 0;
}
