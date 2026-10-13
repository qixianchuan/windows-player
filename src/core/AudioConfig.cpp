#include "AudioConfig.h"

#include <algorithm>
#include <cmath>
#include <cstdio> // snprintf：DeviceSpecCheck 的错误信息

namespace core {

Resampler parseResampler(const std::string& s)
{
    // 大小写不敏感：settings.json 是手写文件，用户可能写 "Soxr"/"SOXR"
    std::string low;
    low.reserve(s.size());
    for (char c : s)
        low.push_back((char)std::tolower((unsigned char)c));
    if (low == "soxr")
        return Resampler::Soxr;
    return Resampler::Swr;
}

const char* resamplerName(Resampler r)
{
    return r == Resampler::Soxr ? "soxr" : "swr";
}

double clampPrecision(double p)
{
    // NaN 与任何比较都为 false，必须先挡掉，否则会一路穿到 av_opt_set_double
    if (!std::isfinite(p))
        return kDefaultPrecision;
    if (p < kMinPrecision)
        return kMinPrecision;
    if (p > kMaxPrecision)
        return kMaxPrecision;
    return p;
}

int resolveOutRate(int srcRate, int configured)
{
    // 0 或负数 = 跟随源；超界视为无效配置，同样跟随源（而非夹到边界）
    if (configured <= 0)
        return srcRate;
    if (configured < kMinOutRate || configured > kMaxOutRate)
        return srcRate;
    return configured;
}

bool needsResample(int srcRate, int outRate)
{
    // 只有采样率不同才需要。libswresample 在采样率相同且声道布局相同时
    // 走直通分支，resampler/precision 选项被静默忽略（实测见 PITFALLS §8）
    return srcRate != outRate && srcRate > 0 && outRate > 0;
}

bool wantsDefaultDevice(const std::string& want)
{
    return want.empty();
}

int findDeviceIndex(const std::vector<std::string>& devices, const std::string& want)
{
    if (want.empty())
        return -1;
    for (size_t i = 0; i < devices.size(); ++i)
        if (devices[i] == want)
            return (int)i;
    return -1;
}

DeviceSpecCheck checkDeviceSpec(int wantChannels, int haveRate, int haveChannels)
{
    DeviceSpecCheck r;
    // 非正规格直接拒：bps 会是 0 或负数，后续 clock()/write() 全线算错
    if (haveRate <= 0 || haveChannels <= 0) {
        r.err = "设备规格无效（采样率/声道数非正）";
        return r;
    }
    if (haveChannels != wantChannels) {
        char buf[128];
        snprintf(buf, sizeof(buf), "设备声道数不匹配（请求 %d，驱动给 %d）", wantChannels,
                 haveChannels);
        r.err = buf;
        return r;
    }
    r.ok = true;
    r.rate = haveRate;
    r.channels = haveChannels;
    r.bps = haveRate * haveChannels * 2; // S16 交错
    return r;
}

} // namespace core
