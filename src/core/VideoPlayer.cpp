#include "VideoPlayer.h"

#include <chrono>
#include <cstdio>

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

    // ---- 视频流（必需）----
    video_stream_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_stream_ < 0)
        return fail("文件里没有视频流");

    const AVStream* vst = fmt_->streams[video_stream_];
    const AVCodec* vcodec = avcodec_find_decoder(vst->codecpar->codec_id);
    if (!vcodec)
        return fail("找不到解码器: " + std::string(avcodec_get_name(vst->codecpar->codec_id)));

    vcodec_ = avcodec_alloc_context3(vcodec);
    if (!vcodec_)
        return fail("avcodec_alloc_context3 失败");
    if ((ret = avcodec_parameters_to_context(vcodec_, vst->codecpar)) < 0)
        return fail("avcodec_parameters_to_context: " + err_str(ret));
    vcodec_->thread_count = 0; // 0 = 自动多线程软解
    if ((ret = avcodec_open2(vcodec_, vcodec, nullptr)) < 0)
        return fail("avcodec_open2(video): " + err_str(ret));

    width_ = vcodec_->width;
    height_ = vcodec_->height;
    double fr = av_q2d(vst->avg_frame_rate);
    if (fr <= 0) fr = av_q2d(vst->r_frame_rate);
    fps_ = fr > 0 ? fr : 25.0;
    duration_sec_ = fmt_->duration > 0 ? fmt_->duration / (double)AV_TIME_BASE : 0.0;

    sws_ = sws_getContext(width_, height_, vcodec_->pix_fmt,
                          width_, height_, AV_PIX_FMT_RGB24,
                          SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_)
        return fail("sws_getContext 失败（不支持的像素格式？）");

    vframe_ = av_frame_alloc();
    rgb_frame_ = av_frame_alloc();
    rgb_buf_ = (uint8_t*)av_malloc((size_t)width_ * height_ * 3);
    av_image_fill_arrays(rgb_frame_->data, rgb_frame_->linesize, rgb_buf_,
                         AV_PIX_FMT_RGB24, width_, height_, 1);

    // ---- 音频流（可选：没有也能无声播）----
    audio_stream_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audio_stream_ >= 0) {
        const AVStream* ast = fmt_->streams[audio_stream_];
        const AVCodec* acodec = avcodec_find_decoder(ast->codecpar->codec_id);
        if (acodec) {
            acodec_ = avcodec_alloc_context3(acodec);
            if (acodec_
                && avcodec_parameters_to_context(acodec_, ast->codecpar) >= 0
                && avcodec_open2(acodec_, acodec, nullptr) >= 0) {
                audio_rate_ = acodec_->sample_rate;
                audio_channels_ = acodec_->ch_layout.nb_channels;
                swr_ = swr_alloc();
                av_opt_set_chlayout(swr_, "in_chlayout", &acodec_->ch_layout, 0);
                av_opt_set_chlayout(swr_, "out_chlayout", &acodec_->ch_layout, 0);
                av_opt_set_int(swr_, "in_sample_rate", audio_rate_, 0);
                av_opt_set_int(swr_, "out_sample_rate", audio_rate_, 0);
                av_opt_set_sample_fmt(swr_, "in_sample_fmt", acodec_->sample_fmt, 0);
                av_opt_set_sample_fmt(swr_, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);
                if (swr_init(swr_) < 0) {
                    swr_free(&swr_);
                    avcodec_free_context(&acodec_);
                    audio_stream_ = -1; // 重采样失败退回无声
                } else {
                    aframe_ = av_frame_alloc();
                    conv_buf_ = (uint8_t*)av_malloc(1 << 16);
                    conv_buf_bytes_ = 1 << 16;
                    if (!audio_.open(audio_rate_, audio_channels_, err))
                        return fail("SDL 音频设备打开失败: " + (err ? *err : ""));
                }
            } else if (acodec_) {
                avcodec_free_context(&acodec_);
                audio_stream_ = -1;
            }
        } else {
            audio_stream_ = -1;
        }
    }

    vq_.reset();
    aq_.reset();
    eof_fired_.store(false); // 换片复用同一实例：EOF 通知必须对新文件重新武装
    is_open_ = true;
    // open 前请求的倍速（如 WP_SPEED 启动钩子）现在才能真正应用
    if (pending_speed_ != 1.0f && audio_stream_ >= 0)
        apply_tempo(pending_speed_);
    return true;
}

bool VideoPlayer::start()
{
    if (!is_open_ || running_)
        return false;
    running_ = true;
    paused_ = false;
    video_dropped_.store(0);
    demux_th_ = std::thread(&VideoPlayer::demux_loop, this);
    video_th_ = std::thread(&VideoPlayer::video_loop, this);
    if (acodec_)
        audio_th_ = std::thread(&VideoPlayer::audio_loop, this);
    return true;
}

void VideoPlayer::setPaused(bool paused)
{
    if (paused_.exchange(paused) != paused) {
        audio_.setPaused(paused);
        pause_cv_.notify_all();
    }
}

void VideoPlayer::stop()
{
    running_ = false;
    paused_ = false;
    pause_cv_.notify_all();
    vq_.close();
    aq_.close();
    if (demux_th_.joinable()) demux_th_.join();
    if (video_th_.joinable()) video_th_.join();
    if (audio_th_.joinable()) audio_th_.join();
    close();
}

// ---- 读包线程：按 stream_index 分发到两个有界队列（队列满自然背压）----
void VideoPlayer::demux_loop()
{
    AVPacket* pkt = av_packet_alloc();
    while (running_) {
        // seek 请求（UI 线程投递）：在读包间隙于本线程执行，避开 FormatContext 竞争
        const double req = seek_req_.exchange(-1.0);
        if (req >= 0.0)
            do_seek(req);

        if (av_read_frame(fmt_, pkt) < 0)
            break; // EOF 或错误：放 EOF 哨兵后收工
        if (pkt->stream_index == video_stream_) {
            vq_.push(pkt);
            pkt = av_packet_alloc(); // 队列接管了所有权，换新包继续读
        } else if (pkt->stream_index == audio_stream_ && acodec_) {
            aq_.push(pkt);
            pkt = av_packet_alloc();
        } else {
            av_packet_unref(pkt);
        }
    }
    av_packet_free(&pkt);
    vq_.push(nullptr); // EOF 哨兵
    aq_.push(nullptr);
}

// ---- 音频解码线程：解码 → swr → AudioOutput（音频即主时钟）----
void VideoPlayer::audio_loop()
{
    bool eof = false;
    while (running_) {
        {
            std::unique_lock<std::mutex> lk(pause_mu_);
            pause_cv_.wait(lk, [&] { return !paused_.load() || !running_.load(); });
        }
        if (!running_) break;

        AVPacket* pkt = aq_.pop();
        if (!pkt) { eof = true; break; } // EOF 哨兵
        if (avcodec_send_packet(acodec_, pkt) < 0) {
            av_packet_free(&pkt);
            continue;
        }
        av_packet_free(&pkt);

        while (avcodec_receive_frame(acodec_, aframe_) == 0) {
            const AVStream* st = fmt_->streams[audio_stream_];
            double pts = aframe_->pts == AV_NOPTS_VALUE
                ? -1.0
                : av_q2d(st->time_base) * aframe_->pts;
            handle_audio_frame(aframe_);
        }
    }
    // 冲刷解码器尾部缓存
    if (running_ && eof) {
        avcodec_send_packet(acodec_, nullptr);
        while (avcodec_receive_frame(acodec_, aframe_) == 0)
            handle_audio_frame(aframe_);
    }
    // EOF 且有音频轨：等环形缓冲播空后通知（EOF 连播，M5）。
    // eof_fired_ 防重；stop()（用户主动换片/关闭）不算 EOF，不触发
    if (running_ && eof && audio_stream_ >= 0 && !eof_fired_.exchange(true)) {
        while (running_ && audio_.buffered() > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (running_ && eof_cb_)
            eof_cb_();
    }
}

void VideoPlayer::handle_audio_frame(AVFrame* aframe)
{
    // swr_/tempo_ 可能被 UI 线程的 set_playback_speed 并发重建，必须持锁
    std::lock_guard<std::mutex> lk(speed_mu_);

    const double pts = aframe->pts == AV_NOPTS_VALUE
        ? -1.0
        : av_q2d(fmt_->streams[audio_stream_]->time_base) * aframe->pts;

    // speed≠1：走 atempo 滤镜链（变速不变调），图内输出 S16 交错、采样率不变
    if (tempo_.valid()) {
        if (!tempo_.push(aframe)) // 图接管帧引用（unref 后 aframe_ 可复用）
            return;
        AVFrame* of = av_frame_alloc();
        // 首个输出块用输入帧的内容 pts 定位；后续块由 write() 按字节数×speed
        // 自行累计内容时间（滤镜输出 pts 经变速映射，直接用会漂移）
        double chunk_pts = pts;
        while (tempo_.pull(of)) {
            const int bytes = of->nb_samples * audio_channels_ * 2;
            if (bytes > 0)
                audio_.write(of->data[0], bytes, chunk_pts);
            chunk_pts = -1.0; // 后续块靠累计
            av_frame_unref(of); // 复用帧前必须清引用，否则滤镜缓冲持续泄漏
        }
        av_frame_free(&of);
        return;
    }

    // 1x：swr 直通格式转换（fltp→S16 交错）
    int out_samples = swr_get_out_samples(swr_, aframe->nb_samples);
    if (out_samples <= 0) return;
    if (out_samples * audio_channels_ * 2 > conv_buf_bytes_) {
        fprintf(stderr, "[audio] conv_buf 太小，丢一帧\n");
        return;
    }
    uint8_t* out_ptr[1] = {conv_buf_};
    // 输入必须用 extended_data：fltp 等平面格式每声道一个平面，
    // 自建单元素数组会让 swr 读越界的 in_ptr[1]（栈垃圾指针 → segfault）
    int got = swr_convert(swr_, out_ptr, out_samples,
                          (const uint8_t**)aframe->extended_data, aframe->nb_samples);
    if (got <= 0) return;

    // 阻塞式写满环形缓冲：这是全片的节拍器——缓冲满说明音频领先，
    // audio_loop 停在这里等 SDL 消费，读包线程也被有界队列自然限速
    audio_.write(conv_buf_, got * audio_channels_ * 2, pts);
    position_sec_.store(audio_.clock() > 0 ? audio_.clock() : position_sec_.load());
}

// ---- 视频解码线程：解码 → sws → 按音频时钟决定播/追/丢 ----
void VideoPlayer::video_loop()
{
    const double frame_dur = 1.0 / fps_;
    // 同步阈值（ffplay 同款思路）：落后超 1 帧时长且超过 0.04s 丢帧；超前则等待
    constexpr double kDropThreshold = 0.10; // 落后超过 100ms 才丢，容忍轻微抖动

    while (running_) {
        {
            std::unique_lock<std::mutex> lk(pause_mu_);
            pause_cv_.wait(lk, [&] { return !paused_.load() || !running_.load(); });
        }
        if (!running_) break;

        AVPacket* pkt = vq_.pop();
        if (!pkt) break; // EOF
        if (avcodec_send_packet(vcodec_, pkt) < 0) {
            av_packet_free(&pkt);
            continue;
        }
        av_packet_free(&pkt);

        while (running_) {
            int ret = avcodec_receive_frame(vcodec_, vframe_);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
                break;
            if (ret < 0)
                goto done;

            const AVStream* st = fmt_->streams[video_stream_];
            const double pts = vframe_->pts == AV_NOPTS_VALUE
                ? position_sec_.load()
                : av_q2d(st->time_base) * vframe_->pts;
            position_sec_.store(pts);

            // 音频主时钟同步：视频帧 pts 对齐 audio clock
            if (audio_stream_ >= 0) {
                double ac = audio_.clock();
                if (ac >= 0) {
                    const double diff = pts - ac; // >0 视频超前（该等），<0 落后（该追/丢）
                    if (diff < -kDropThreshold) {
                        video_dropped_.fetch_add(1); // 落后太多：直接跳过不上屏
                        continue;
                    }
                    if (diff > 0)
                        std::this_thread::sleep_for(
                            std::chrono::duration<double>(diff));
                } else {
                    // 音频时钟暂不可用（启动瞬间）：退化为按帧率定时
                    std::this_thread::sleep_for(std::chrono::duration<double>(frame_dur));
                }
            } else {
                // 无音轨文件：M1 行为，按帧率
                std::this_thread::sleep_for(std::chrono::duration<double>(frame_dur));
            }

            sws_scale(sws_, vframe_->data, vframe_->linesize,
                      0, vframe_->height, rgb_frame_->data, rgb_frame_->linesize);
            if (frame_cb_)
                frame_cb_(rgb_buf_, width_, height_, pts);
        }
    }

done:;
}

// 倍速切换（M4）：speed≠1 时建/重建 atempo 滤镜链（变速不变调），
// speed==1 时销毁滤镜图回到 swr 直通。swr_ 只负责 1x 的格式转换，不再变速
bool VideoPlayer::apply_tempo(float speed)
{
    std::lock_guard<std::mutex> lk(speed_mu_);
    if (speed == 1.0f) {
        tempo_.destroy();
        audio_.setSpeed(1.0f);
        fprintf(stderr, "[speed] 回到 1x 直通\n");
        return true;
    }
    std::string err;
    if (!tempo_.init(audio_rate_, acodec_->ch_layout, acodec_->sample_fmt, speed, &err)) {
        fprintf(stderr, "[speed] atempo 建图失败: %s\n", err.c_str());
        return false;
    }
    audio_.setSpeed(speed); // AudioOutput 时钟换算：缓冲设备秒 × speed = 内容秒
    fprintf(stderr, "[speed] atempo 就绪: %.2fx（音调不变）\n", speed);
    return true;
}

// ---- 倍速（M4）：切到/离开 atempo 变速链路 ----
// 0.25~4.0；越界由 AudioTempo 拆成多级 atempo 串联，音频采样率不变 → 音调不变。
// 视频不需要单独处理——音频主时钟按 speed 换算后，视频自动追帧/丢帧跟随
// （无音轨文件没有主时钟，倍速不生效，见 docs/PLAN.md M4 备注）
bool VideoPlayer::set_playback_speed(float speed)
{
    if (speed <= 0.f)
        return false;
    speed = speed < 0.25f ? 0.25f : (speed > 4.f ? 4.f : speed);
    if (!is_open_ || audio_stream_ < 0) {
        // open 前请求（如 WP_SPEED 启动钩子）：先记住，open 成功后再应用
        pending_speed_ = speed;
        return true;
    }
    pending_speed_ = speed;
    return apply_tempo(speed);
}

// ---- seek：UI/任意线程只投递请求，真正执行在 demux 线程 ----
// avformat_seek_file / av_read_frame 共用同一个 FormatContext，
// 绝不允许跨线程并发调用（这正是旧实现在跳转后位置不对的根因）
bool VideoPlayer::seek(double sec)
{
    if (!is_open_)
        return false;
    if (sec < 0) sec = 0;
    if (duration_sec_ > 0 && sec > duration_sec_)
        sec = duration_sec_;
    seek_req_.store(sec);
    return true;
}

// demux 线程内执行：此刻没有别的线程在读包
void VideoPlayer::do_seek(double sec)
{
    // 1) 停止音频出料，清掉所有在途数据（队列里的旧 packet + 音频缓冲旧样本）
    audio_.setPaused(true);
    vq_.flush();
    aq_.flush();
    audio_.clear(sec);
    // 2) 容器定位：目标时刻之前最近的关键帧（seek 前必须先清队列，
    //    否则旧 packet 会先于新位置的数据到达解码线程）
    //    max_ts 必须给 target（0 会把允许范围锁死在 ts<=0，seek 必然失败）
    const int64_t target = (int64_t)(sec * AV_TIME_BASE);
    if (avformat_seek_file(fmt_, -1, INT64_MIN, target, target, 0) < 0) {
        fprintf(stderr, "[seek] avformat_seek_file 失败 -> %.1fs\n", sec);
        audio_.setPaused(paused_.load());
        return;
    }
    // 3) 解码器冲刷：丢掉内部参考帧/尾帧，否则 seek 后花屏
    avcodec_flush_buffers(vcodec_);
    if (acodec_)
        avcodec_flush_buffers(acodec_);
    position_sec_.store(sec);
    audio_.setPaused(paused_.load());
    fprintf(stderr, "[seek] -> %.1fs 完成\n", sec);
}

void VideoPlayer::close()
{
    if (sws_) { sws_freeContext(sws_); sws_ = nullptr; }
    if (vframe_) { av_frame_free(&vframe_); }
    if (rgb_frame_) { av_frame_free(&rgb_frame_); }
    if (rgb_buf_) { av_free(rgb_buf_); rgb_buf_ = nullptr; }
    if (vcodec_) { avcodec_free_context(&vcodec_); }
    if (acodec_) { avcodec_free_context(&acodec_); }
    if (aframe_) { av_frame_free(&aframe_); }
    if (swr_) { swr_free(&swr_); }
    tempo_.destroy();
    if (conv_buf_) { av_free(conv_buf_); conv_buf_ = nullptr; }
    audio_.close();
    vq_.reset();
    aq_.reset();
    if (fmt_) { avformat_close_input(&fmt_); }
    video_stream_ = audio_stream_ = -1;
    width_ = height_ = 0;
    duration_sec_ = 0.0;
    position_sec_.store(0.0);
    is_open_ = false;
}

} // namespace core
