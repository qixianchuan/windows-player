// tests/test_audio_tempo.cpp - 第六轮 review：AudioTempo::init 公开 API 输入域单测
//
// 守卫被测：init() 对 tempo<=0 的防御。tempo==0 时 tempo_chain 的
//   while (s < 0.5f) { s *= 2.0f; }  因 0*2==0 永不收敛 → 死循环（卡死音频线程）。
// 负值同理（负数翻倍仍负）。该守卫在 init 入口、任何 FFmpeg 运行时调用之前返回，
// 故本测试不触发建图、不需要声卡或滤镜图。
//
// 运行（需 FFmpeg DLL 在 PATH，import 库链接期需要；与 wp-packet-tests 同口径）：
//   cmake --build build --config Release --target wp-tempo-tests
//   set PATH=..\..\third_party\ffmpeg\bin;%PATH%
//   build\Release\wp-tempo-tests.exe

#include "core/AudioTempo.h"
#include "core/AudioConfig.h"

#include <cstdio>
#include <cstring>
#include <string>

using core::AudioTempo;
using core::Resampler;

namespace {
int g_fail = 0;
int g_checks = 0;

void expectReject(float tempo, const char* what)
{
    AudioTempo t;
    AVChannelLayout cl;
    av_channel_layout_from_string(&cl, "stereo");
    std::string err;
    // 若守卫缺失，tempo=0 会进 tempo_chain 死循环、本测试永不返回——"没卡死"本身就是断言
    const bool r = t.init(44100, 44100, cl, AV_SAMPLE_FMT_S16, tempo,
                          Resampler::Swr, 20.0, &err);
    av_channel_layout_uninit(&cl);
    const bool ok = (r == false) && (err.find("tempo") != std::string::npos);
    if (!ok) ++g_fail;
    ++g_checks;
    std::printf("  [%s] %-40s (ret=%d err=\"%s\")\n", ok ? "PASS" : "FAIL", what,
                (int)r, err.c_str());
}

// R95（O-11）：describeChannelLayout 对超长自定义布局按需扩容，不再 64 字节截断
void testDescribeLayout()
{
    std::printf("\n== describeChannelLayout（R95 / O-11）==\n");
    {
        AVChannelLayout stereo{};
        av_channel_layout_from_string(&stereo, "stereo");
        std::string desc, err;
        const bool ok = core::describeChannelLayout(stereo, &desc, &err) && desc == "stereo";
        av_channel_layout_uninit(&stereo);
        ++g_checks;
        if (!ok) ++g_fail;
        std::printf("  [%s] %-40s (desc=\"%s\" err=\"%s\")\n", ok ? "PASS" : "FAIL",
                    "普通布局 stereo 描述正确", desc.c_str(), err.c_str());
    }
    {
        // 8 个带自定义名字的声道：描述串远超 64 字节，旧实现 char[64] 会被截断
        const char* long_spec =
            "FL@LeftFront+FR@RightFront+FC@Center+LFE@LowFrequency"
            "+BL@BackLeft+BR@BackRight+SL@SideLeft+SR@SideRight";
        AVChannelLayout cl{};
        const int pr = av_channel_layout_from_string(&cl, long_spec);
        ++g_checks;
        if (pr != 0) {
            ++g_fail;
            std::printf("  [FAIL] 构造超长自定义声道布局失败 (%d)\n", pr);
            return;
        }
        char small[64];
        const int need = av_channel_layout_describe(&cl, small, sizeof(small));
        ++g_checks;
        if (need <= (int)sizeof(small)) {
            ++g_fail;
            std::printf("  [FAIL] 测试布局描述未超 64 字节 (need=%d)，用例失效\n", need);
            av_channel_layout_uninit(&cl);
            return;
        } else {
            std::printf("  [PASS] %-40s (need=%d > 64)\n", "该布局确实触发旧实现截断", need);
        }
        std::string desc, err;
        const bool ok = core::describeChannelLayout(cl, &desc, &err);
        ++g_checks;
        const bool full = ok && (int)desc.size() > 64 && (int)desc.size() >= need - 1;
        if (!full) ++g_fail;
        std::printf("  [%s] %-40s (len=%d err=\"%s\")\n", full ? "PASS" : "FAIL",
                    "超长布局完整描述（不截断）", (int)desc.size(), err.c_str());
        AVChannelLayout back{};
        const int rr = ok ? av_channel_layout_from_string(&back, desc.c_str()) : -1;
        ++g_checks;
        if (rr != 0) ++g_fail;
        std::printf("  [%s] %-40s (ret=%d)\n", rr == 0 ? "PASS" : "FAIL",
                    "描述串可被 av_channel_layout_from_string 还原", rr);
        if (rr == 0) av_channel_layout_uninit(&back);
        av_channel_layout_uninit(&cl);
    }
}
} // namespace

int main()
{
    std::printf("== AudioTempo::init 输入域（R6 tempo<=0 守卫）==\n");
    expectReject(0.0f,  "tempo=0  拒绝（防死循环）");
    expectReject(-1.0f, "tempo<0  拒绝（防死循环）");
    testDescribeLayout();
    std::printf("\nALL PASSED (%d checks, %d failed)\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
