// VideoPlayer.h — 播放内核（M1）：解封装 + 视频软解 + sws 转 RGB + 解码线程
// 纯 C++/FFmpeg，不含任何 Qt 头；UI 层通过回调拿 RGB 帧
// M1 边界：无声、无同步（按帧率定时上屏），线程模型在 M3 重构
#pragma once

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "AudioOutput.h"

namespace core {

class VideoPlayer {
public:
    // rgb: RGB24 连续缓冲（stride = width*3），pts 单位秒。回调在解码线程触发
    using FrameCallback = std::function<void(const uint8_t* rgb, int width, int height, double pts)>;
    // 播放到文件末尾
    using EofCallback = std::function<void()>;

    VideoPlayer() = default;
    ~VideoPlayer() { stop(); }

    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    // 打开文件并初始化视频解码器。失败时返回 false，err 带可读原因
    bool open(const std::string& path, std::string* err = nullptr);
    bool start();
    void setPaused(bool paused);
    void stop();  // 停止播放并释放解码资源（对象可复用，可重新 open）

    bool is_open() const { return is_open_; }
    bool is_paused() const { return paused_; }
    double duration() const { return duration_sec_; }
    double position() const { return position_sec_.load(); }
    int width() const { return width_; }
    int height() const { return height_; }
    double fps() const { return fps_; }
    // M2 诊断：音频供料统计
    uint64_t audio_bytes_written() const { return audio_.bytes_written(); }
    uint64_t audio_underruns() const { return audio_.underruns(); }
    int audio_sample_rate() const { return audio_rate_; }
    int audio_channels() const { return audio_channels_; }

    void set_frame_callback(FrameCallback cb) { frame_cb_ = std::move(cb); }
    void set_eof_callback(EofCallback cb) { eof_cb_ = std::move(cb); }

private:
    void decode_loop();
    void handle_audio_packet(AVPacket* pkt, bool flush);
    void close();

    AVFormatContext* fmt_ = nullptr;
    AVCodecContext* codec_ = nullptr;
    SwsContext* sws_ = nullptr;
    int video_stream_ = -1;
    int width_ = 0, height_ = 0;
    double fps_ = 25.0;
    double duration_sec_ = 0.0;
    AVFrame* frame_ = nullptr;      // 解码输出帧（YUV）
    AVFrame* rgb_frame_ = nullptr;  // sws 目标帧（指向 rgb_buf_）
    uint8_t* rgb_buf_ = nullptr;    // RGB24 连续缓冲，回调直接用

    // --- 音频（M2）---
    AVCodecContext* acodec_ = nullptr;
    SwrContext* swr_ = nullptr;
    AVFrame* aframe_ = nullptr;
    int audio_stream_ = -1;
    int audio_rate_ = 0;        // 输出采样率（=源采样率）
    int audio_channels_ = 0;    // 输出声道数
    uint8_t* conv_buf_ = nullptr;      // swr 输出缓冲（S16 交错）
    int conv_buf_bytes_ = 0;
    AudioOutput audio_;

    FrameCallback frame_cb_;
    EofCallback eof_cb_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::atomic<double> position_sec_{0.0};
    std::mutex pause_mu_;
    std::condition_variable pause_cv_;
    bool is_open_ = false;
};

} // namespace core
