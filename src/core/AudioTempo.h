// AudioTempo.h — atempo 变速滤镜封装（M4：变速不变调，mpv 同款方案）
// 滤镜图：abuffer(源格式) → atempo 链 → aresample(可选) → aformat(S16 交错) → abuffersink
// atempo 单级范围 [0.5, 2.0]，越界用多级串联；输出采样率不变 → 音调不变
// R27：输出采样率可不同于源（跟随设备），图内用 aresample 完成并沿用用户选的
//      重采样器，保证"变速路径"与"1x 路径"的重采样口径一致
#pragma once

extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersrc.h>
#include <libavfilter/buffersink.h>
}

#include <string>

#include "AudioConfig.h"

namespace core {

// R95（O-11）：把声道布局格式化成 FFmpeg 滤镜参数用的描述串。
// 旧实现用 64 字节定长缓冲且不查 av_channel_layout_describe 返回值，超长布局被静默截断
// （随后 abuffer/aformat 拿到残缺的 channel_layout 参数）。这里两段式取所需长度并按需扩容。
// 返回 false 时 *err（非空）给出原因。
bool describeChannelLayout(const AVChannelLayout& ch_layout, std::string* out,
                           std::string* err = nullptr);

class AudioTempo {
public:
    AudioTempo() = default;
    ~AudioTempo() { destroy(); }
    AudioTempo(const AudioTempo&) = delete;
    AudioTempo& operator=(const AudioTempo&) = delete;

    // 以解码器输出格式建图。in_fmt 为源采样格式（如 fltp），输出固定 S16 交错。
    // out_rate：输出采样率（R27 起由调用方按设备实际率给出；== in_rate 时不插重采样）
    // preFilters：R46——loudnorm 等前置滤镜描述串（空 = 不插；插在 atempo 之前，
    // 变速先于归一不冲突，且 loudnorm 需要原始响度统计，放在变速后统计量会失真）
    bool init(int in_rate, int out_rate, const AVChannelLayout& ch_layout, AVSampleFormat in_fmt,
              float tempo, Resampler resampler, double precision, std::string* err = nullptr,
              const std::string& preFilters = std::string());
    void destroy();

    bool valid() const { return graph_ != nullptr; }

    // 送入解码帧（滤镜图接管其引用计数）；in=nullptr 表示 EOF，冲刷内部缓冲
    bool push(const AVFrame* in);
    // 拉取一个输出帧（S16 交错、采样率 = init 的 out_rate）；false = 暂无数据
    bool pull(AVFrame* out);

private:
    AVFilterGraph* graph_ = nullptr;
    AVFilterContext* src_ = nullptr;
    AVFilterContext* sink_ = nullptr;
    float tempo_ = 1.0f;
};

} // namespace core
