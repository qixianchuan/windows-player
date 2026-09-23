// swr_bench.cpp — R27 交付物：libswresample 重采样器行为探针与 CPU 基准
//
// 它回答两个直接影响实现方向的问题（不靠记忆，靠实测）：
//   1) 当 in_rate == out_rate 且声道布局相同时，resampler=soxr 是否真的参与？
//      若 swr 走"直通"分支，soxr 上下文根本不会被创建 → 配了 soxr 也没有任何效果。
//   2) 真正发生重采样时，swr 与 soxr 的输出是否不同？CPU 差多少？
//
// 用法: swr-bench [每次迭代的样本数=4096] [迭代次数=2000]

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
}

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Result {
    bool ok = false;
    std::string err;
    double ms = 0.0;
    long long out_bytes = 0;
    uint64_t hash = 0;
};

// FNV-1a：只用来判断两次输出"是否逐字节相同"，不用于任何安全用途
uint64_t fnv1a(const uint8_t* p, size_t n, uint64_t h = 1469598103934665603ull)
{
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

double nowMs()
{
    return (double)av_gettime_relative() / 1000.0;
}

// 造一帧 fltp 正弦波（440Hz），内容与采样率无关，便于跨率对比
AVFrame* makeFrame(int rate, int ch, int samples)
{
    AVFrame* f = av_frame_alloc();
    if (!f)
        return nullptr;
    f->format = AV_SAMPLE_FMT_FLTP;
    f->sample_rate = rate;
    av_channel_layout_default(&f->ch_layout, ch);
    f->nb_samples = samples;
    if (av_frame_get_buffer(f, 0) < 0) {
        av_frame_free(&f);
        return nullptr;
    }
    for (int c = 0; c < ch; ++c) {
        float* p = reinterpret_cast<float*>(f->extended_data[c]);
        for (int i = 0; i < samples; ++i)
            p[i] = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * (float)i / (float)rate);
    }
    return f;
}

// resampler 传 nullptr 表示不设置（用 libswresample 默认）；precision<=0 表示不设置
Result runCase(int in_rate, int out_rate, const char* resampler, double precision,
               int ch, int samples, int iters)
{
    Result r;
    AVChannelLayout in_l{}, out_l{};
    av_channel_layout_default(&in_l, ch);
    av_channel_layout_default(&out_l, ch);

    SwrContext* swr = swr_alloc();
    if (!swr) {
        r.err = "swr_alloc 失败";
        return r;
    }
    av_opt_set_chlayout(swr, "in_chlayout", &in_l, 0);
    av_opt_set_chlayout(swr, "out_chlayout", &out_l, 0);
    av_opt_set_int(swr, "in_sample_rate", in_rate, 0);
    av_opt_set_int(swr, "out_sample_rate", out_rate, 0);
    av_opt_set_sample_fmt(swr, "in_sample_fmt", AV_SAMPLE_FMT_FLTP, 0);
    av_opt_set_sample_fmt(swr, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);
    if (resampler) {
        // 选项不存在（FFmpeg 未编 libsoxr）时这里会失败 —— 这正是我们要暴露的
        int rc = av_opt_set(swr, "resampler", resampler, 0);
        if (rc < 0) {
            r.err = std::string("av_opt_set(resampler=") + resampler + ") 失败（未编入？）";
            swr_free(&swr);
            return r;
        }
    }
    if (precision > 0.0) {
        int rc = av_opt_set_double(swr, "precision", precision, 0);
        if (rc < 0) {
            r.err = "av_opt_set(precision) 失败";
            swr_free(&swr);
            return r;
        }
    }
    if (swr_init(swr) < 0) {
        r.err = "swr_init 失败";
        swr_free(&swr);
        return r;
    }

    AVFrame* in = makeFrame(in_rate, ch, samples);
    if (!in) {
        r.err = "造帧失败";
        swr_free(&swr);
        return r;
    }

    // soxr 在 swr_init 时会按最长可能输出分配；每次 convert 前重新取上界，
    // 避免"引子帧"（首次调用输出比 nb_samples 多）撑爆缓冲
    int cap = swr_get_out_samples(swr, samples);
    if (cap <= 0)
        cap = samples * 4;
    std::vector<uint8_t> out((size_t)cap * (size_t)ch * 2u);

    const double t0 = nowMs();
    uint64_t h = 1469598103934665603ull;
    long long total = 0;
    for (int it = 0; it < iters; ++it) {
        uint8_t* out_ptr[1] = {out.data()};
        int got = swr_convert(swr, out_ptr, cap,
                              (const uint8_t**)in->extended_data, samples);
        if (got <= 0) {
            r.err = "swr_convert 返回 0（样本被内部延迟吞掉？）";
            av_frame_free(&in);
            swr_free(&swr);
            return r;
        }
        const size_t bytes = (size_t)got * (size_t)ch * 2u;
        h = fnv1a(out.data(), bytes, h);
        total += (long long)bytes;
    }
    r.ms = nowMs() - t0;
    r.hash = h;
    r.out_bytes = total;
    r.ok = true;

    av_frame_free(&in);
    swr_free(&swr);
    return r;
}

void printRow(const char* label, const Result& r, const Result* ref)
{
    if (!r.ok) {
        printf("  %-34s 失败: %s\n", label, r.err.c_str());
        return;
    }
    char same[24] = "";
    if (ref && ref->ok)
        snprintf(same, sizeof(same), "  %s",
                 r.hash == ref->hash ? "输出与 swr 逐字节相同" : "输出与 swr 不同");
    printf("  %-34s %8.1f ms  %10lld B  0x%016llX%s\n",
           label, r.ms, r.out_bytes, (unsigned long long)r.hash, same);
}

} // namespace

int main(int argc, char** argv)
{
    const int samples = argc > 1 ? atoi(argv[1]) : 4096;
    const int iters = argc > 2 ? atoi(argv[2]) : 2000;
    const int ch = 2;

    printf("== libswresample 重采样器行为探针（R27）==\n");
    printf("每次 convert 输入 %d 样本 x %dch fltp，迭代 %d 次\n\n", samples, ch, iters);

    struct Case {
        int in_rate, out_rate;
    };
    const Case cases[] = {
        {44100, 44100}, // 同率：现状链路（swr 只做 fltp->s16 格式转换）
        {48000, 48000}, // 同率另一档
        {44100, 48000}, // 真重采样：常见上采样
        {22050, 48000}, // 真重采样：大比例上采样
        {96000, 48000}, // 真重采样：下采样
    };

    for (const Case& c : cases) {
        char header[96];
        snprintf(header, sizeof(header), "%d Hz -> %d Hz", c.in_rate, c.out_rate);
        printf("%s\n", header);
        const Result a = runCase(c.in_rate, c.out_rate, nullptr, 0.0, ch, samples, iters);
        const Result b = runCase(c.in_rate, c.out_rate, "swr", 0.0, ch, samples, iters);
        const Result so = runCase(c.in_rate, c.out_rate, "soxr", 28.0, ch, samples, iters);
        const Result so20 = runCase(c.in_rate, c.out_rate, "soxr", 20.0, ch, samples, iters);
        printRow("默认（未设 resampler）", a, nullptr);
        printRow("resampler=swr", b, &a);
        printRow("resampler=soxr precision=20", so20, &a);
        printRow("resampler=soxr precision=28", so, &a);
        printf("\n");
    }

    printf("判读要点：\n");
    printf("  - 同率两行里，soxr 与 swr 若「逐字节相同」且耗时接近，说明 swr 走直通分支、\n");
    printf("    soxr 上下文根本没被创建 —— 此时配 soxr 是无效果的（配了但没生效）。\n");
    printf("  - 变率行若输出不同且 soxr 明显更慢，说明 soxr 只在真正重采样时参与。\n");
    return 0;
}
