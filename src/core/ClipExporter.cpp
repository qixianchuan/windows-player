#include "ClipExporter.h"

#include <cstdio>
#include <cmath>
#include <filesystem>
#include <atomic>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

namespace core {
namespace {
// 只清理本次独占创建的临时文件。最终同目录改名不允许覆盖，防止并发抢写。
class PendingClip {
public:
    PendingClip() = default;
    PendingClip(const PendingClip&) = delete;
    PendingClip& operator=(const PendingClip&) = delete;
    ~PendingClip() { if (owned_) DeleteFileW(path_.c_str()); }

    bool create(const std::filesystem::path& target) {
        static std::atomic<unsigned long long> next{0};
        for (int i = 0; i < 32; ++i) {
            path_ = target.parent_path() / (L".wp-clip-" + std::to_wstring(GetCurrentProcessId())
                + L"-" + std::to_wstring(next++) + L".tmp");
            const HANDLE h = CreateFileW(path_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                         FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
                owned_ = true;
                return true;
            }
            if (GetLastError() != ERROR_FILE_EXISTS) break;
        }
        return false;
    }
    std::string utf8() const {
        const auto s = path_.u8string();
        return {reinterpret_cast<const char*>(s.data()), s.size()};
    }
    bool publish(const std::filesystem::path& target) {
        if (!MoveFileExW(path_.c_str(), target.c_str(), 0)) return false;
        owned_ = false;
        return true;
    }
private:
    std::filesystem::path path_;
    bool owned_ = false;
};
} // namespace

ClipResult exportClipStreamCopy(const std::string& inPath,
                                double startSec, double endSec,
                                const std::string& outPath)
{
    ClipResult r;
    if (!std::isfinite(startSec) || !std::isfinite(endSec) || startSec < 0 ||
        endSec <= startSec || endSec >= static_cast<double>(INT64_MAX) / AV_TIME_BASE) {
        r.err = "片段区间无效（起点须非负，终点需大于起点）";
        return r;
    }
    const auto target = std::filesystem::u8path(outPath);
    std::error_code ec;
    if (std::filesystem::exists(target, ec) || ec) {
        r.err = "目标文件已存在或无法访问，请更换文件名或移走已有片段";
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
    PendingClip pending;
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

    if ((out->oformat->flags & AVFMT_NOFILE) || !pending.create(target) ||
        avio_open(&out->pb, pending.utf8().c_str(), AVIO_FLAG_WRITE) < 0) {
        avformat_close_input(&in);
        avformat_free_context(out);
        r.err = "无法在目标目录创建片段临时文件";
        return r;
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
        r.err = "跳转到入点失败（文件损坏或格式不支持 seek）";
        return r;
    }

    // 包级拷贝循环：终点时间戳（按流各自时基换算）后停
    AVPacket* pkt = av_packet_alloc();
    int64_t copied = 0;
    int write_failed = 0;
    int readResult = pkt ? 0 : AVERROR(ENOMEM);
    while (pkt && (readResult = av_read_frame(in, pkt)) >= 0) {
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
            // 任一包失败都不能发布，立即结束，避免磁盘已满时继续读取长片。
            fprintf(stderr, "[clip] 写包失败 %d\n", ret);
            write_failed = ret;
            break;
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
    const int closeResult = avio_closep(&out->pb);
    const int inputError = in->pb ? in->pb->error : 0;
    avformat_free_context(out);
    avformat_close_input(&in);

    if ((readResult < 0 && readResult != AVERROR_EOF) || (inputError < 0 && inputError != AVERROR_EOF)) {
        r.err = "读取片段失败，未生成导出文件";
        return r;
    }
    if (closeResult < 0) {
        r.err = "片段写入未完成，请检查磁盘空间";
        return r;
    }
    if (copied == 0) {
        r.err = "没有写出任何包（入点越界？）";
        return r;
    }
    if (ret < 0) {
        r.err = "写尾失败，导出文件可能不完整";
        return r;
    }
    if (write_failed) {
        r.err = "部分数据块写入失败，导出文件可能不完整";
        return r;
    }
    if (!pending.publish(target)) {
        r.err = "无法完成导出，请检查目标是否重名或被占用";
        return r;
    }
    r.ok = true;
    fprintf(stderr, "[clip] 导出完成：%lld 包 → %s\n", (long long)copied, outPath.c_str());
    return r;
}

}
