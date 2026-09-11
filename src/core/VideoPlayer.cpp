#include "VideoPlayer.h"

#include <libavutil/imgutils.h>

#include <chrono>

namespace core {

namespace {

std::string err_str(int code)
{
    char buf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(code, buf, sizeof(buf));
    return buf;
}

} // namespace

bool VideoPlayer::open(const std::string& path, std::string* err)
{
    stop(); // 可复用：先清掉上一次的解码资源

    auto fail = [&](const std::string& msg) {
        if (err) *err = msg;
        close();
        return false;
    };

    int ret = avformat_open_input(&fmt_, path.c_str(), nullptr, nullptr);
    if (ret < 0)
        return fail("avformat_open_input: " + err_str(ret));

    if ((ret = avformat_find_stream_info(fmt_, nullptr)) < 0)
        return fail("avformat_find_stream_info: " + err_str(ret));

    video_stream_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_stream_ < 0)
        return fail("文件里没有视频流");

    const AVStream* st = fmt_->streams[video_stream_];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec)
        return fail("找不到解码器: " + std::string(avcodec_get_name(st->codecpar->codec_id)));

    codec_ = avcodec_alloc_context3(codec);
    if (!codec_)
        return fail("avcodec_alloc_context3 失败");
    if ((ret = avcodec_parameters_to_context(codec_, st->codecpar)) < 0)
        return fail("avcodec_parameters_to_context: " + err_str(ret));
    codec_->thread_count = 0; // 0 = 自动多线程软解
    if ((ret = avcodec_open2(codec_, codec, nullptr)) < 0)
        return fail("avcodec_open2: " + err_str(ret));

    width_ = codec_->width;
    height_ = codec_->height;
    // 帧率：优先 avg_frame_rate（流级平均），无效再看 r_frame_rate
    double fr = av_q2d(st->avg_frame_rate);
    if (fr <= 0) fr = av_q2d(st->r_frame_rate);
    fps_ = fr > 0 ? fr : 25.0;
    duration_sec_ = fmt_->duration > 0 ? fmt_->duration / (double)AV_TIME_BASE : 0.0;

    sws_ = sws_getContext(width_, height_, codec_->pix_fmt,
                          width_, height_, AV_PIX_FMT_RGB24,
                          SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_)
        return fail("sws_getContext 失败（不支持的像素格式？）");

    frame_ = av_frame_alloc();
    rgb_frame_ = av_frame_alloc();
    rgb_buf_ = (uint8_t*)av_malloc((size_t)width_ * height_ * 3);
    // 连续排布的 RGB24：linesize = w*3，data[0] 指向整块缓冲
    av_image_fill_arrays(rgb_frame_->data, rgb_frame_->linesize, rgb_buf_,
                         AV_PIX_FMT_RGB24, width_, height_, 1);

    is_open_ = true;
    return true;
}

bool VideoPlayer::start()
{
    if (!is_open_ || running_)
        return false;
    running_ = true;
    paused_ = false;
    thread_ = std::thread(&VideoPlayer::decode_loop, this);
    return true;
}

void VideoPlayer::setPaused(bool paused)
{
    if (paused_.exchange(paused) != paused)
        pause_cv_.notify_all();
}

void VideoPlayer::stop()
{
    running_ = false;
    paused_ = false;
    pause_cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
    close();
}

void VideoPlayer::decode_loop()
{
    AVPacket* pkt = av_packet_alloc();
    const double frame_dur = 1.0 / fps_;
    bool eof = false;

    while (running_) {
        // 暂停：挂在条件变量上，恢复/停止时被唤醒
        {
            std::unique_lock<std::mutex> lk(pause_mu_);
            pause_cv_.wait(lk, [&] { return !paused_.load() || !running_.load(); });
        }
        if (!running_) break;

        int ret = av_read_frame(fmt_, pkt);
        if (ret < 0) { // M1：读到末尾/出错即结束，不区分错误类型
            eof = true;
            break;
        }
        if (pkt->stream_index != video_stream_) { // M1 不处理音频/字幕包
            av_packet_unref(pkt);
            continue;
        }

        avcodec_send_packet(codec_, pkt);
        av_packet_unref(pkt);

        while (true) {
            ret = avcodec_receive_frame(codec_, frame_);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
                break;
            if (ret < 0)
                goto done; // 解码错误，终止本轮播放

            sws_scale(sws_, frame_->data, frame_->linesize,
                      0, frame_->height, rgb_frame_->data, rgb_frame_->linesize);

            const double pts = frame_->pts == AV_NOPTS_VALUE
                ? position_sec_.load()
                : av_q2d(fmt_->streams[video_stream_]->time_base) * frame_->pts;
            position_sec_.store(pts);

            if (frame_cb_)
                frame_cb_(rgb_buf_, width_, height_, pts);

            // M1 无同步：按平均帧率定时上屏
            std::this_thread::sleep_for(std::chrono::duration<double>(frame_dur));
        }
    }

done:
    av_packet_free(&pkt);
    if (eof && eof_cb_)
        eof_cb_();
}

void VideoPlayer::close()
{
    if (sws_) { sws_freeContext(sws_); sws_ = nullptr; }
    if (frame_) { av_frame_free(&frame_); }
    if (rgb_frame_) { av_frame_free(&rgb_frame_); }
    if (rgb_buf_) { av_free(rgb_buf_); rgb_buf_ = nullptr; }
    if (codec_) { avcodec_free_context(&codec_); }
    if (fmt_) { avformat_close_input(&fmt_); }
    video_stream_ = -1;
    width_ = height_ = 0;
    duration_sec_ = 0.0;
    position_sec_.store(0.0);
    is_open_ = false;
}

} // namespace core
