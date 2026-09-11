// probe.cpp — M0 交付物：打印媒体文件的容器与流信息
// 学习目标：avformat 解封装入门；理解 AVFormatContext / AVStream / time_base(pts 的刻度)
//
// 用法: probe <媒体文件路径>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <libavutil/samplefmt.h>
}

#include <cstdio>
#include <string>

static std::string ts_str(int64_t ts, AVRational time_base)
{
    if (ts == AV_NOPTS_VALUE) return "N/A";
    // ts * time_base = 秒；1 个 tick 对应多少秒由该流的 time_base 决定
    double sec = av_q2d(time_base) * static_cast<double>(ts);
    char buf[32];
    snprintf(buf, sizeof(buf), "%.3fs", sec);
    return buf;
}

int main(int argc, char** argv)
{
    if (argc < 2) {
        fprintf(stderr, "用法: %s <媒体文件路径>\n", argv[0]);
        return 1;
    }
    const char* path = argv[1];

    // 1. 打开容器，得到 AVFormatContext（解封装的入口句柄）
    AVFormatContext* fmt = nullptr;
    int ret = avformat_open_input(&fmt, path, nullptr, nullptr);
    if (ret < 0) {
        char err[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, err, sizeof(err));
        fprintf(stderr, "打开失败: %s (%d)\n", err, ret);
        return 1;
    }

    // 2. 探测流信息（实际读一批 packet，补全 codecpar 里的编码参数）
    if ((ret = avformat_find_stream_info(fmt, nullptr)) < 0) {
        char err[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, err, sizeof(err));
        fprintf(stderr, "探测流信息失败: %s (%d)\n", err, ret);
        avformat_close_input(&fmt);
        return 1;
    }

    AVRational global_tb{1, AV_TIME_BASE};
    printf("文件        : %s\n", path);
    printf("容器格式    : %s (%s)\n", fmt->iformat->name, fmt->iformat->long_name);
    printf("总时长      : %s\n", ts_str(fmt->duration, global_tb).c_str());
    printf("总码率      : %lld kbps\n", fmt->bit_rate / 1000);
    printf("流数量      : %u\n\n", fmt->nb_streams);

    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        const AVStream* st = fmt->streams[i];
        const AVCodecParameters* par = st->codecpar;

        // long_name 要从 codec 对象拿（FFmpeg 7+ 已移除 st->codec 直通）
        const AVCodec* codec = avcodec_find_decoder(par->codec_id);
        printf("--- 流 #%u [%s] codec=%s (%s)\n", i,
               av_get_media_type_string(par->codec_type),
               avcodec_get_name(par->codec_id),
               codec && codec->long_name ? codec->long_name : "-");
        printf("    time_base      : %d/%d（这个流的 1 个 tick = 多少秒）\n",
               st->time_base.num, st->time_base.den);
        printf("    start_time     : %s\n", ts_str(st->start_time, st->time_base).c_str());
        printf("    duration       : %s\n", ts_str(st->duration, st->time_base).c_str());
        printf("    帧数 metadata  : %lld（mkv 常为 0，不可依赖）\n", (long long)st->nb_frames);

        if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
            AVRational fr = st->avg_frame_rate;
            printf("    分辨率         : %dx%d  像素格式: %s\n",
                   par->width, par->height, av_get_pix_fmt_name((AVPixelFormat)par->format));
            printf("    帧率           : %d/%d = %.3f fps\n", fr.num, fr.den, av_q2d(fr));
            printf("    码率           : %lld kbps\n", par->bit_rate / 1000);
        } else if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
            printf("    采样率         : %d Hz  声道数: %d\n",
                   par->sample_rate, par->ch_layout.nb_channels);
            printf("    采样格式       : %s\n", av_get_sample_fmt_name((AVSampleFormat)par->format));
        }

        const AVDictionaryEntry* title = av_dict_get(st->metadata, "title", nullptr, 0);
        if (title) printf("    标题           : %s\n", title->value);
        printf("\n");
    }

    // 3. FFmpeg 官方视角的 dump，与上面自制的输出对照
    printf("=== av_dump_format 对照 ===\n");
    av_dump_format(fmt, 0, path, 0);

    avformat_close_input(&fmt);
    return 0;
}
