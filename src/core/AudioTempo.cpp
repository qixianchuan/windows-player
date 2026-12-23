#include "AudioTempo.h"

#include <libavutil/error.h>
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

bool describeChannelLayout(const AVChannelLayout& ch_layout, std::string* out,
                           std::string* err)
{
    if (!out) {
        if (err) *err = "describeChannelLayout: out 为空";
        return false;
    }
    char small[64];
    const int need = av_channel_layout_describe(&ch_layout, small, sizeof(small));
    if (need < 0) {
        if (err) *err = "通道布局描述失败: " + ferr(need);
        return false;
    }
    // 返回值是容纳输出串所需字节数（含结尾 '\0'）；> buf_size 说明被截断
    if ((size_t)need <= sizeof(small)) {
        out->assign(small);
        return true;
    }
    std::string big((size_t)need, '\0');
    const int got = av_channel_layout_describe(&ch_layout, big.data(), big.size());
    if (got < 0 || (size_t)got > big.size()) {
        if (err) *err = "通道布局描述失败: " + ferr(got < 0 ? got : AVERROR(EINVAL));
        return false;
    }
    out->assign(big.c_str()); // 去掉尾随 '\0'
    return true;
}

bool AudioTempo::init(int in_rate, int out_rate, const AVChannelLayout& ch_layout,
                      AVSampleFormat in_fmt, float tempo, Resampler resampler, double precision,
                      std::string* err, const std::string& preFilters)
{
    destroy();
    auto fail = [&](const std::string& msg) {
        if (err) *err = msg;
        destroy();
        return false;
    };

    if (tempo <= 0.0f)
        return fail("tempo 必须 > 0"); // 第六轮 review：tempo=0 会让 tempo_chain 的 while(s<0.5) 死循环
    tempo_ = tempo;
    if (out_rate <= 0)
        out_rate = in_rate;
    graph_ = avfilter_graph_alloc();
    if (!graph_)
        return fail("avfilter_graph_alloc 失败");

    // R95（O-11）：布局描述按需扩容（不再 64 字节截断）；后面 abuffer/aformat 两处参数
    // 也改成不限长的 std::string，避免第二个定长缓冲（原 256/128 字节）再截一次
    std::string layout_desc;
    std::string desc_err;
    if (!describeChannelLayout(ch_layout, &layout_desc, &desc_err))
        return fail(desc_err);
    const char* fmt_name = av_get_sample_fmt_name(in_fmt);
    if (!fmt_name)
        return fail("未知采样格式");
    const std::string args =
        "time_base=1/" + std::to_string(in_rate)
        + ":sample_rate=" + std::to_string(in_rate)
        + ":sample_fmt=" + fmt_name
        + ":channel_layout=" + layout_desc;

    const AVFilter* fabuffer = avfilter_get_by_name("abuffer");
    const AVFilter* fabuffersink = avfilter_get_by_name("abuffersink");
    if (!fabuffer || !fabuffersink)
        return fail("找不到 abuffer/abuffersink 滤镜");

    int ret = avfilter_graph_create_filter(&src_, fabuffer, "src", args.c_str(), nullptr, graph_);
    if (ret < 0)
        return fail("abuffer 创建失败: " + ferr(ret));
    ret = avfilter_graph_create_filter(&sink_, fabuffersink, "sink", nullptr, nullptr, graph_);
    if (ret < 0)
        return fail("abuffersink 创建失败: " + ferr(ret));

    // atempo 链（可能多级）
    const std::string chain = tempo_chain(tempo);
    AVFilterContext* prev = src_;

    // R46：前置滤镜链（loudnorm 等）——插在 atempo 之前：loudnorm 的响度统计
    // 要按原始时间轴算，变速后再统计会失真；前置也不影响 atempo 的时间压缩语义
    if (!preFilters.empty()) {
        // 多个滤镜用逗号分隔逐个建（每个独立命名，便于日志定位）
        size_t start = 0;
        int pidx = 0;
        while (start <= preFilters.size()) {
            const size_t comma = preFilters.find(',', start);
            const std::string one = preFilters.substr(start, comma == std::string::npos
                                                             ? std::string::npos
                                                             : comma - start);
            if (!one.empty()) {
                // 滤镜名 = 描述串首段（"loudnorm=I=-16:..." → "loudnorm"）
                const size_t eq = one.find('=');
                const std::string fname = one.substr(0, eq == std::string::npos ? one.size() : eq);
                AVFilterContext* f = nullptr;
                const int pr = avfilter_graph_create_filter(
                    &f, avfilter_get_by_name(fname.c_str()),
                    ("pre" + std::to_string(pidx++)).c_str(),
                    one.c_str(), nullptr, graph_);
                if (pr < 0 || !f)
                    return fail("前置滤镜创建失败(" + one + "): " + ferr(pr));
                if (avfilter_link(prev, 0, f, 0) < 0)
                    return fail("前置滤镜链接失败");
                prev = f;
            }
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }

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

    // R27：输出率与源不同时插一级 aresample。
    // 位置在 atempo **之后**：atempo 已按 tempo 压缩/拉伸过样本数，
    // 放到后面重采样处理的样本量更少（如 2x 变速时减半），CPU 更省。
    // 重采样器沿用用户设置，避免"变速时悄悄换回 swr"的口径不一致
    if (needsResample(in_rate, out_rate)) {
        std::string aargs = std::to_string(out_rate);
        if (resampler == Resampler::Soxr)
            aargs += ":resampler=soxr:precision=" + std::to_string((int)clampPrecision(precision));
        const AVFilter* faresample = avfilter_get_by_name("aresample");
        if (!faresample)
            return fail("找不到 aresample 滤镜");
        AVFilterContext* rs_f = nullptr;
        ret = avfilter_graph_create_filter(&rs_f, faresample, "resample", aargs.c_str(), nullptr,
                                           graph_);
        if (ret < 0)
            return fail("aresample 创建失败(" + aargs + "): " + ferr(ret));
        if (avfilter_link(prev, 0, rs_f, 0) < 0)
            return fail("aresample 链接失败");
        prev = rs_f;
    }

    // 输出统一为 S16 交错；采样率为 out_rate（== in_rate 时即"不改采样率 → 音调不变"）
    const AVFilter* faformat = avfilter_get_by_name("aformat");
    const std::string s16args = "sample_fmts=s16:sample_rates=" + std::to_string(out_rate)
        + ":channel_layouts=" + layout_desc;
    AVFilterContext* fmt_f = nullptr;
    ret = avfilter_graph_create_filter(&fmt_f, faformat, "fmt", s16args.c_str(), nullptr, graph_);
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
