#include "ClipExporter.h"

#include <cstdio>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

namespace core {

ClipResult exportClipStreamCopy(const std::string& inPath,
                                double startSec, double endSec,
                                const std::string& outPath)
{
    ClipResult r;
    if (endSec <= startSec) {
        r.err = "片段区间无效（终点需大于起点）";
        return r;
    }

    AVFormatContext* in = nullptr;
    int ret = avformat_open_input(&in, inPath.c_str(), nullptr, nullptr);
    if (ret < 0) {
        r.err = "打开输入失败: " + std::to_string(ret);
        return r;
    }
    if ((ret = avformat_find_stream_info(in, nullptr)) < 0) {
        avformat_close_input(&in);
        r.err = "探测流信息失败: " + std::to_string(ret);
        return r;
    }
    if (in->nb_streams == 0) { // 合法但空容器：find_stream_info 返 0 不等于有流
        avformat_close_input(&in);
        r.err = "输入文件没有可导出的流";
        return r;
    }
    // R95（O-10）：入点越界/为负在 seek 前直接拒绝。实测对超界 start 调 avformat_seek_file
    // 可能返回成功（clamp 到尾部），随后从尾段乱拷几包却提示"已导出"——产物不是用户要的片段
    if (startSec < 0) {
        avformat_close_input(&in);
        r.err = "入点不能为负";
        return r;
    }
    if (in->duration != AV_NOPTS_VALUE && in->duration > 0) {
        const double dur = in->duration / (double)AV_TIME_BASE;
        if (startSec >= dur) {
            avformat_close_input(&in);
            r.err = "入点超出视频时长（" + std::to_string((int)dur) + "s）";
            return r;
        }
    }

    AVFormatContext* out = nullptr;
    if ((ret = avformat_alloc_output_context2(&out, nullptr, nullptr, outPath.c_str())) < 0) {
        avformat_close_input(&in);
        r.err = "创建输出上下文失败（扩展名不识别？）";
        return r;
    }

    // 为每个要导出的流建输出流（copy 编码参数，不建解码器/编码器）
    for (unsigned i = 0; i < in->nb_streams; ++i) {
        AVStream* os = avformat_new_stream(out, nullptr);
        if (!os) {
            avformat_close_input(&in);
            if (out) avformat_free_context(out);
            r.err = "新建输出流失败";
            return r;
        }
        if ((ret = avcodec_parameters_copy(os->codecpar, in->streams[i]->codecpar)) < 0) {
            avformat_close_input(&in);
            avformat_free_context(out);
            r.err = "拷贝编码参数失败";
            return r;
        }
        os->codecpar->codec_tag = 0; // 让 muxer 自选兼容 tag
    }

    if (!(out->oformat->flags & AVFMT_NOFILE)) {
        if ((ret = avio_open(&out->pb, outPath.c_str(), AVIO_FLAG_WRITE)) < 0) {
            avformat_close_input(&in);
            avformat_free_context(out);
            r.err = "打不开输出文件（被占用？）";
            return r;
        }
    }
    if ((ret = avformat_write_header(out, nullptr)) < 0) {
        if (!(out->oformat->flags & AVFMT_NOFILE)) avio_closep(&out->pb);
        avformat_free_context(out);
        avformat_close_input(&in);
        r.err = "写文件头失败";
        return r;
    }

    // 入点 seek：目标时间戳（输入时基），avformat_seek_file 会落到目标前最近关键帧
    const int64_t startTs = (int64_t)(startSec * AV_TIME_BASE);
    if (startSec > 0 &&
        avformat_seek_file(in, -1, INT64_MIN, startTs, startTs, 0) < 0) {
        // R95（O-10）：旧实现只打日志、继续从文件头拷到出点——产物内容不对却提示"已导出"。
        // 现在如实报错，并关掉/删掉刚建的空输出文件，不留 0 字节垃圾。
        fprintf(stderr, "[clip] seek 到入点失败，放弃导出\n");
        if (!(out->oformat->flags & AVFMT_NOFILE)) avio_closep(&out->pb);
        avformat_free_context(out);
        avformat_close_input(&in);
        std::remove(outPath.c_str());
        r.err = "跳转到入点失败（文件损坏或格式不支持 seek）";
        return r;
    }

    // 包级拷贝循环：终点时间戳（按流各自时基换算）后停
    AVPacket* pkt = av_packet_alloc();
    int64_t copied = 0;
    int write_failed = 0;
    while (av_read_frame(in, pkt) >= 0) {
        // 输出流按输入顺序逐个新建（上面的循环保证 1:1 对应），但仍要防御：
        // 容器若新增/合并流，索引就可能越界，越界会直接读野指针
        if (pkt->stream_index < 0 || (unsigned)pkt->stream_index >= out->nb_streams) {
            av_packet_unref(pkt);
            continue;
        }
        AVStream* is = in->streams[pkt->stream_index];
        AVStream* os = out->streams[pkt->stream_index];
        // 终点判断：用该流自己的时基
        const double t = pkt->pts == AV_NOPTS_VALUE ? 0.0
            : pkt->pts * av_q2d(is->time_base);
        if (t >= endSec) {
            av_packet_unref(pkt);
            break;
        }
        // 时间戳从输入时基换算到输出时基，再平移到片段起点（从 0 开始播）。
        // 平移量必须按**本输出流**的时基换算：streams[0] 的时基对音频流
        // 往往不同（MP4 视频 1/90000 vs 音频 1/48000），共用会把音频 PTS 减成负值
        const int64_t outStart = av_rescale_q(startTs, { 1, AV_TIME_BASE }, os->time_base);
        if (pkt->pts != AV_NOPTS_VALUE)
            pkt->pts = av_rescale_q(pkt->pts, is->time_base, os->time_base) - outStart;
        if (pkt->dts != AV_NOPTS_VALUE)
            pkt->dts = av_rescale_q(pkt->dts, is->time_base, os->time_base) - outStart;
        if (pkt->duration > 0)
            pkt->duration = av_rescale_q(pkt->duration, is->time_base, os->time_base);
        pkt->pos = -1;
        pkt->stream_index = os->index;

        ret = av_interleaved_write_frame(out, pkt); // pkt 所有权转给 muxer（内部 unref）
        if (ret < 0) {
            // 连续写失败说明输出端已不可写（磁盘满/文件被占用），继续写只是浪费 CPU，
            // 且最终产物必然损坏——中止并如实报错
            fprintf(stderr, "[clip] 写包失败 %d\n", ret);
            if (++write_failed >= 8) {
                fprintf(stderr, "[clip] 连续 8 次写失败，中止导出\n");
                break;
            }
        } else {
            ++copied;
        }
    }
    av_packet_free(&pkt);

    // 写尾失败（索引/时长写不进去）产出的是结构损坏的文件，必须让调用方知道，
    // 否则用户会拿到一个"导出成功"但多数播放器打不开的 mp4
    ret = av_write_trailer(out);
    if (ret < 0)
        fprintf(stderr, "[clip] 写尾失败 %d（文件可能不完整）\n", ret);
    if (!(out->oformat->flags & AVFMT_NOFILE)) avio_closep(&out->pb);
    avformat_free_context(out);
    avformat_close_input(&in);

    if (copied == 0) {
        std::remove(outPath.c_str()); // R95：失败不留残缺产物
        r.err = "没有写出任何包（入点越界？）";
        return r;
    }
    if (ret < 0) {
        std::remove(outPath.c_str());
        r.err = "写尾失败，导出文件可能不完整";
        return r;
    }
    if (write_failed) {
        std::remove(outPath.c_str());
        r.err = "部分数据块写入失败，导出文件可能不完整";
        return r;
    }
    r.ok = true;
    fprintf(stderr, "[clip] 导出完成：%lld 包 → %s\n", (long long)copied, outPath.c_str());
    return r;
}

}
