// AudioConfig.h — R27：音频输出的纯逻辑（零 FFmpeg/SDL 依赖，便于单测与变异验证）
//
// 为什么要把这几行判断单独抽出来：
//   R27 的核心事实是「libswresample 在 in_rate==out_rate 且声道布局相同时走直通分支」，
//   于是 resampler=soxr 会被**静默忽略**——不报错、不警告、输出逐字节相同。
//   实测数据见 docs/PITFALLS.md §8。既然"配了但没生效"是本轮最大的坑，
//   就把"到底要不要重采样"变成一个可单测的显式判据，而不是散在调用点里靠注释提醒。
#pragma once

#include <string>
#include <vector>

namespace core {

// libswresample 的 resampler 选项
enum class Resampler {
    Swr = 0,  // 内置重采样器，CPU 低
    Soxr = 1, // libsoxr，质量高但慢（实测 44.1k→48k 慢约 2 倍，见 PITFALLS §8）
};

// 采样率可接受区间。低于 8k 无实际意义，高于 192k 超出常见声卡能力，
// 超界一律回退"跟随源"而不是夹取——夹到边界会静默改变用户没要求的音质
constexpr int kMinOutRate = 8000;
constexpr int kMaxOutRate = 192000;

// libswresample 的 precision 选项（soxr 专用）范围与默认值
constexpr double kMinPrecision = 15.0;
constexpr double kMaxPrecision = 33.0;
constexpr double kDefaultPrecision = 20.0;

// 持久化字符串 -> 枚举。未知值回退 Swr：手改 settings.json 写错时宁可保守，
// 也不要静默启用一个更慢的重采样器
Resampler parseResampler(const std::string& s);
const char* resamplerName(Resampler r);

// 夹取 soxr 精度；非有限值（NaN/Inf）回退默认值
double clampPrecision(double p);

// "输出采样率"设置（configured）解析为实际输出率：
//   configured <= 0 或超界 -> 跟随源采样率 srcRate
int resolveOutRate(int srcRate, int configured);

// 是否真的需要重采样。
// == false 时 libswresample 走直通，重采样器/精度设置**不参与**，
// 调用方应跳过设置并（在日志里）说明原因，避免用户以为配置失效是 bug。
bool needsResample(int srcRate, int outRate);

// want 为空表示"系统默认设备"（SD_SDL 层传 nullptr 给 SDL）
bool wantsDefaultDevice(const std::string& want);

// 在设备名列表里精确匹配 want 的下标；未命中返回 -1。
// 刻意不做模糊/前缀匹配：\"扬声器\" 与 \"扬声器 (USB)\" 是两个不同设备，
// 猜错会静默把声音送到错误的输出端，比"回退默认"糟得多
int findDeviceIndex(const std::vector<std::string>& devices, const std::string& want);

// 音频输出配置（R27）：UI 层填入，VideoPlayer 在 open() 前取用。
// 放在这里是为了让"配置语义"与"判定逻辑"同处一个可单测的文件
struct AudioConfig {
    std::string device;                   // 空 = 系统默认设备
    int out_rate = 0;                     // 0 = 跟随源采样率
    Resampler resampler = Resampler::Swr; // 仅当真的需要重采样时才有意义
    double precision = kDefaultPrecision; // soxr 专用
};

} // namespace core
