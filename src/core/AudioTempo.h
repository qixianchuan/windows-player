// AudioTempo.h — atempo 变速滤镜封装（M4：变速不变调，mpv 同款方案）
// 滤镜图：abuffer(源格式) → atempo 链 → aformat(转 S16 交错) → abuffersink
// atempo 单级范围 [0.5, 2.0]，越界用多级串联；输出采样率不变 → 音调不变
#pragma once

extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersrc.h>
#include <libavfilter/buffersink.h>
}

#include <string>

namespace core {

class AudioTempo {
public:
    AudioTempo() = default;
    ~AudioTempo() { destroy(); }
    AudioTempo(const AudioTempo&) = delete;
    AudioTempo& operator=(const AudioTempo&) = delete;

    // 以解码器输出格式建图。in_fmt 为源采样格式（如 fltp），输出固定 S16 交错
    bool init(int in_rate, const AVChannelLayout& ch_layout,
              AVSampleFormat in_fmt, float tempo, std::string* err = nullptr);
    void destroy();

    bool valid() const { return graph_ != nullptr; }

    // 送入解码帧（滤镜图接管其引用计数）；in=nullptr 表示 EOF，冲刷内部缓冲
    bool push(const AVFrame* in);
    // 拉取一个输出帧（S16 交错、采样率与源相同）；false = 暂无数据
    bool pull(AVFrame* out);

private:
    AVFilterGraph* graph_ = nullptr;
    AVFilterContext* src_ = nullptr;
    AVFilterContext* sink_ = nullptr;
    float tempo_ = 1.0f;
};

} // namespace core
