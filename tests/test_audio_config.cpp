// test_audio_config.cpp — R27：音频输出纯逻辑单测（零 SDL/FFmpeg/Qt 依赖）
//
// 重点覆盖"配了但没生效"这一类缺陷的判据：是否需要重采样。
// libswresample 在 in_rate==out_rate 时走直通、静默忽略 resampler=soxr，
// 所以"该不该重采样"必须是显式且可测的，而不是散在调用点靠注释提醒。
#include "core/AudioConfig.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace core;

static int fails = 0;

#define CHECK(cond, msg) do { \
    if (cond) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s\n", msg); ++fails; } \
} while (0)

int main()
{
    printf("== 输出采样率解析（0/超界回退跟随源）==\n");
    CHECK(resolveOutRate(44100, 0) == 44100, "0 = 跟随源");
    CHECK(resolveOutRate(44100, -1) == 44100, "负数 = 跟随源");
    CHECK(resolveOutRate(44100, 48000) == 48000, "显式 48000 生效");
    CHECK(resolveOutRate(48000, 44100) == 44100, "下采样到 44100 生效");
    CHECK(resolveOutRate(44100, kMinOutRate) == kMinOutRate, "下限本身合法");
    CHECK(resolveOutRate(44100, kMaxOutRate) == kMaxOutRate, "上限本身合法");
    CHECK(resolveOutRate(44100, kMinOutRate - 1) == 44100, "低于下限回退跟随源（不夹到边界）");
    CHECK(resolveOutRate(44100, kMaxOutRate + 1) == 44100, "高于上限回退跟随源");

    printf("== 是否需要重采样（本轮核心判据）==\n");
    CHECK(!needsResample(44100, 44100), "同率：不需要（此时 soxr 会被静默忽略）");
    CHECK(!needsResample(48000, 48000), "同率另一档：不需要");
    CHECK(needsResample(44100, 48000), "44.1k→48k：需要");
    CHECK(needsResample(48000, 44100), "48k→44.1k：需要");
    CHECK(needsResample(22050, 48000), "22.05k→48k：需要");
    CHECK(needsResample(96000, 48000), "96k→48k：需要");
    CHECK(!needsResample(0, 48000), "源率未知：不需要");
    CHECK(!needsResample(44100, 0), "输出率未知：不需要");

    printf("== 重采样器解析（未知值保守回退 swr）==\n");
    CHECK(parseResampler("soxr") == Resampler::Soxr, "soxr");
    CHECK(parseResampler("SOXR") == Resampler::Soxr, "大写 SOXR");
    CHECK(parseResampler("Soxr") == Resampler::Soxr, "混合大小写");
    CHECK(parseResampler("swr") == Resampler::Swr, "swr");
    CHECK(parseResampler("") == Resampler::Swr, "空串回退 swr");
    CHECK(parseResampler("libsoxr") == Resampler::Swr, "未知值回退 swr（宁保守不启慢的）");
    CHECK(std::string(resamplerName(Resampler::Soxr)) == "soxr", "名字往返 soxr");
    CHECK(std::string(resamplerName(Resampler::Swr)) == "swr", "名字往返 swr");

    printf("== soxr 精度夹取 ==\n");
    CHECK(clampPrecision(28.0) == 28.0, "范围内保持");
    CHECK(clampPrecision(kMinPrecision) == kMinPrecision, "下限本身合法");
    CHECK(clampPrecision(kMaxPrecision) == kMaxPrecision, "上限本身合法");
    CHECK(clampPrecision(0.0) == kMinPrecision, "过低夹到下限");
    CHECK(clampPrecision(1e9) == kMaxPrecision, "过高夹到上限");
    CHECK(clampPrecision(std::nan("")) == kDefaultPrecision, "NaN 回退默认（NaN 比较恒 false）");
    CHECK(clampPrecision(INFINITY) == kDefaultPrecision, "Inf 回退默认");

    printf("== 设备名匹配（只做精确匹配，不猜）==\n");
    const std::vector<std::string> devs{"扬声器 (Realtek)", "数字输出 (S/PDIF)", "耳机"};
    CHECK(wantsDefaultDevice(""), "空串 = 系统默认");
    CHECK(!wantsDefaultDevice("耳机"), "非空 = 指定设备");
    CHECK(findDeviceIndex(devs, "耳机") == 2, "精确匹配命中末项");
    CHECK(findDeviceIndex(devs, "扬声器 (Realtek)") == 0, "含空格与括号的名字");
    CHECK(findDeviceIndex(devs, "数字输出 (S/PDIF)") == 1, "含斜杠的名字");
    CHECK(findDeviceIndex(devs, "耳机 ") == -1, "不做 trim（带空格视为另一个名字）");
    CHECK(findDeviceIndex(devs, "数字输出") == -1, "不做前缀匹配");
    CHECK(findDeviceIndex(devs, "未知设备") == -1, "未命中返回 -1");
    CHECK(findDeviceIndex(devs, "") == -1, "空串返回 -1（默认语义由上层处理）");
    CHECK(findDeviceIndex({}, "耳机") == -1, "空列表不崩");

    printf("== 设备规格校验（R90 从 AudioOutput 抽出）==\n");
    {
        // 声道一致、采样率一致：直接通过，bps = rate*ch*2
        const DeviceSpecCheck a = checkDeviceSpec(2, 44100, 2);
        CHECK(a.ok, "2ch 请求 / 2ch 驱动：通过");
        CHECK(a.rate == 44100 && a.channels == 2, "以驱动规格为准");
        CHECK(a.bps == 44100 * 2 * 2, "bps = 44100*2ch*2 = 176400");
        CHECK(a.err.empty(), "通过时无错误信息");
    }
    {
        // 声道不一致：必须拒。缓冲里的字节按声道数解释，错一位是数据错位而非音质问题
        const DeviceSpecCheck b = checkDeviceSpec(2, 44100, 6);
        CHECK(!b.ok, "请求 2ch / 驱动给 6ch：拒绝");
        CHECK(!b.err.empty(), "拒绝时带原因");
        CHECK(b.bps == 0, "拒绝时不算 bps（不带半成品字段出去）");
        CHECK(b.err.find("声道数不匹配") != std::string::npos, "错误信息说明是声道不匹配");
    }
    {
        // 采样率不一致是允许的：以驱动为准，调用方据此建重采样
        const DeviceSpecCheck c = checkDeviceSpec(2, 48000, 2);
        CHECK(c.ok, "采样率与请求不同也允许");
        CHECK(c.rate == 48000, "以驱动采样率为准");
        CHECK(c.bps == 48000 * 2 * 2, "bps 按驱动率算");
    }
    {
        // 非正规格：bps 会是 0/负，后续 clock()/write() 全线算错
        CHECK(!checkDeviceSpec(2, 0, 2).ok, "驱动给 0Hz：拒绝");
        CHECK(!checkDeviceSpec(2, 44100, 0).ok, "驱动给 0ch：拒绝");
        CHECK(!checkDeviceSpec(2, -1, 2).ok, "驱动给负采样率：拒绝");
    }
    {
        // 单声道与 5.1 都要能算对 bps（时钟与缓冲语义都建立在它上面）
        CHECK(checkDeviceSpec(1, 22050, 1).bps == 22050 * 2, "单声道 bps = rate*2");
        CHECK(checkDeviceSpec(6, 48000, 6).bps == 48000 * 6 * 2, "5.1 bps = rate*12");
    }

    printf("\n%s（%d 条失败）\n", fails == 0 ? "全部通过" : "存在失败", fails);
    return fails == 0 ? 0 : 1;
}
