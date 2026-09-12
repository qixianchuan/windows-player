#include "AudioTempo.h"

#include <libavutil/opt.h>

#include <cstdio>
#include <vector>

namespace core {

namespace {

std::string ferr(int code)
{
    char buf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(code, buf, sizeof(buf));
    return buf;
}

// atempo 单级只支持 [0.5, 2.0]，越界拆成多级串联
// （如 4.0 → [2.0, 2.0]，0.25 → [0.5, 0.5]）
// 注意：每级 args 只传滤镜参数 "tempo=X"——avfilter_graph_create_filter
// 已单独接收滤镜名，args 里再带 "atempo=" 前缀会报 Option not found
std::string tempo_chain(float tempo)
{
    std::vector<float> factors;
    float s = tempo;
    while (s > 2.0f) { factors.push_back(2.0f); s /= 2.0f; }
    while (s < 0.5f) { factors.push_back(0.5f); s *= 2.0f; }
    factors.push_back(s);
    std::string desc;
    for (float f : factors) {
        if (!desc.empty()) desc += ",";
        desc += "tempo=" + std::to_string(f);
    }
    return desc;
}

} // namespace

bool AudioTempo::init(int in_rate, const AVChannelLayout& ch_layout,
                      AVSampleFormat in_fmt, float tempo, std::string* err)
{
    destroy();
    auto fail = [&](const std::string& msg) {
        if (err) *err = msg;
        destroy();
        return false;
    };

    tempo_ = tempo;
    graph_ = avfilter_graph_alloc();
    if (!graph_)
        return fail("avfilter_graph_alloc 失败");

    char layout_desc[64];
    av_channel_layout_describe(&ch_layout, layout_desc, sizeof(layout_desc));
    char args[256];
    snprintf(args, sizeof(args),
             "time_base=1/%d:sample_rate=%d:sample_fmt=%s:channel_layout=%s",
             in_rate, in_rate, av_get_sample_fmt_name(in_fmt), layout_desc);

    const AVFilter* fabuffer = avfilter_get_by_name("abuffer");
    const AVFilter* fabuffersink = avfilter_get_by_name("abuffersink");
    if (!fabuffer || !fabuffersink)
        return fail("找不到 abuffer/abuffersink 滤镜");

    int ret = avfilter_graph_create_filter(&src_, fabuffer, "src", args, nullptr, graph_);
    if (ret < 0)
        return fail("abuffer 创建失败: " + ferr(ret));
    ret = avfilter_graph_create_filter(&sink_, fabuffersink, "sink", nullptr, nullptr, graph_);
    if (ret < 0)
        return fail("abuffersink 创建失败: " + ferr(ret));

    // atempo 链（可能多级）
    const std::string chain = tempo_chain(tempo);
    AVFilterContext* prev = src_;
    size_t start = 0;
    int idx = 0;
    while (start <= chain.size()) {
        const size_t comma = chain.find(',', start);
        const std::string one = chain.substr(start, comma == std::string::npos
                                                   ? std::string::npos
                                                   : comma - start);
        AVFilterContext* f = nullptr;
        ret = avfilter_graph_create_filter(&f, avfilter_get_by_name("atempo"),
                                           ("atempo" + std::to_string(idx++)).c_str(),
                                           one.c_str(), nullptr, graph_);
        if (ret < 0)
            return fail("atempo 创建失败(" + one + "): " + ferr(ret));
        if (avfilter_link(prev, 0, f, 0) < 0)
            return fail("atempo 链接失败");
        prev = f;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }

    // 输出统一为 S16 交错，采样率/声道布局保持源样（atempo 不改采样率 → 音调不变）
    const AVFilter* faformat = avfilter_get_by_name("aformat");
    char s16args[128];
    snprintf(s16args, sizeof(s16args), "sample_fmts=s16:sample_rates=%d:channel_layouts=%s",
             in_rate, layout_desc);
    AVFilterContext* fmt_f = nullptr;
    ret = avfilter_graph_create_filter(&fmt_f, faformat, "fmt", s16args, nullptr, graph_);
    if (ret < 0)
        return fail("aformat 创建失败: " + ferr(ret));
    if (avfilter_link(prev, 0, fmt_f, 0) < 0 || avfilter_link(fmt_f, 0, sink_, 0) < 0)
        return fail("aformat 链接失败");

    if ((ret = avfilter_graph_config(graph_, nullptr)) < 0)
        return fail("滤镜图配置失败: " + ferr(ret));
    return true;
}

void AudioTempo::destroy()
{
    if (graph_) avfilter_graph_free(&graph_);
    src_ = sink_ = nullptr;
}

bool AudioTempo::push(const AVFrame* in)
{
    if (!graph_) return false;
    // 图接管帧引用；EOF 用 nullptr 冲刷
    return av_buffersrc_add_frame(src_, const_cast<AVFrame*>(in)) >= 0;
}

bool AudioTempo::pull(AVFrame* out)
{
    if (!graph_) return false;
    return av_buffersink_get_frame(sink_, out) >= 0; // AVERROR(EAGAIN) = 暂无
}

} // namespace core
