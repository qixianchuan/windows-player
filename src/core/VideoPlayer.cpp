#include "VideoPlayer.h"

#include <chrono>
#include <cstdio>
#include <libavutil/mastering_display_metadata.h> // R54：MaxCLL/mastering 白点

namespace core {

namespace {

std::string err_str(int code)
{
    char buf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(code, buf, sizeof(buf));
    return buf;
}

// ASS 事件串（rect->ass）形如 "ReadOrder,Layer,Style,Name,ML,MR,MV,Effect,Text"，
// 前面 8 个字段 8 个逗号，Text 是第 9 个字段（自身可含逗号，只能从左数）
std::string assEventText(const std::string& s)
{
    int commas = 0;
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == ',' && ++commas == 8)
            return s.substr(i + 1);
    return s;
}

// 剥 {...} 覆盖指令，并把 ASS 换行 \N 转成真实换行
std::string cleanupAssText(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    bool in_brace = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '{') { in_brace = true; continue; }
        if (s[i] == '}') { in_brace = false; continue; }
        if (in_brace) continue;
        if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == 'N' || s[i + 1] == 'n')) {
            out += '\n';
            ++i;
            continue;
        }
        out += s[i];
    }
    return out;
}

} // namespace

bool VideoPlayer::open(const std::string& path, std::string* err,
                       int audioPref, int subPref)
{
    stop(); // 可复用：先清掉上一次的解码资源
    // R92：世代号在 stop() 之后自增——stop 期间旧解码线程可能已经排了一条 EOF
    // 通知，它带的是旧号；本次 open 完成后桥接层比对即可丢弃（第七轮 review 挂账竞态）
    generation_.fetch_add(1);
    io_abort_.store(false); // 复位停机中断标志，允许本次 open/读包阻塞推进
    io_wake_.store(false);  // 复位上一次 seek 可能遗留的打断标志

    auto fail = [&](const std::string& msg) {
        if (err) *err = msg;
        close();
        return false;
    };

    // H3：预分配 AVFormatContext 以安装中断回调（avformat_open_input 允许传入已分配 ctx），
    // 配合 rw_timeout：网络/慢盘断流时 stop() 能打断阻塞中的 open/read，不再冻住 GUI
    if (!fmt_)
        fmt_ = avformat_alloc_context();
    if (!fmt_)
        return fail("avformat_alloc_context 失败");
    fmt_->interrupt_callback.callback = &VideoPlayer::io_interrupt;
    fmt_->interrupt_callback.opaque = this;
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "rw_timeout", "15000000", 0); // 15s，网络流兜底（微秒）
    int ret = avformat_open_input(&fmt_, path.c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (ret < 0)
        return fail("avformat_open_input: " + err_str(ret));

    // R10B：网络流（http/m3u8）需要更激进的探测（moov 在尾部/慢启动时
    // 默认 probesize 拿不全流参数，width/height 为 0 会让后续渲染断言崩溃）
    const bool isNetwork = path.rfind("http", 0) == 0; // http/https 前缀
    if (isNetwork) {
        fmt_->probesize = 50 * 1024 * 1024ULL;
        fmt_->max_analyze_duration = 10 * AV_TIME_BASE;
    }

    if ((ret = avformat_find_stream_info(fmt_, nullptr)) < 0)
        return fail("avformat_find_stream_info: " + err_str(ret));

    // 探测期间读掉的包（默认 max_analyze_duration≈5s）在 seekable 输入下不回放，
    // 从头重读补回，否则文件开头几秒的字幕/数据流包会永久丢失。
    // R92 实测：av_seek_frame/avformat_seek_file 在 stream_index=-1 时用的是
    // **0 基**时间轴（内部自己加 start_time）。这里传 start_time 会多跳一个偏移
    // （t_ts_offset.ts 传 1.44 直接吞掉开头 1s），所以回卷与 seek 都必须传 0 基。
    if (av_seek_frame(fmt_, -1, 0, AVSEEK_FLAG_BACKWARD) < 0)
        avio_seek(fmt_->pb, 0, SEEK_SET);
    const int64_t start_ts = fmt_->start_time != AV_NOPTS_VALUE ? fmt_->start_time : 0;
    start_time_sec_.store((double)start_ts / (double)AV_TIME_BASE);
    if (start_ts != 0)
        fprintf(stderr, "[timeline] 容器起点 %.3fs（后续 PTS/进度/seek 均归零到文件内时间）\n",
                (double)start_ts / (double)AV_TIME_BASE);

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

    // ---- R7/R18：尝试 D3D11VA 硬解（设置页可关；失败自动回退软解）----
    if (hw_decode_) {
        const AVCodecHWConfig* cfg = nullptr;
        for (int i = 0; (cfg = avcodec_get_hw_config(vcodec, i)); ++i) {
            if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
                cfg->device_type == AV_HWDEVICE_TYPE_D3D11VA) {
                hw_pix_fmt_ = cfg->pix_fmt;
                break;
            }
        }
        if (hw_pix_fmt_ != AV_PIX_FMT_NONE &&
            av_hwdevice_ctx_create(&hw_device_ctx_, AV_HWDEVICE_TYPE_D3D11VA,
                                   nullptr, nullptr, 0) >= 0) {
            vcodec_->opaque = this;
            vcodec_->hw_device_ctx = av_buffer_ref(hw_device_ctx_);
            vcodec_->get_format = &VideoPlayer::get_hw_format;
            hw_sw_frame_ = av_frame_alloc();
            fprintf(stderr, "[hw] D3D11VA 就绪 (%s)\n", av_get_pix_fmt_name(hw_pix_fmt_));
        } else {
            hw_pix_fmt_ = AV_PIX_FMT_NONE;
            fprintf(stderr, "[hw] D3D11VA 不可用，软解\n");
        }
    }

    if ((ret = avcodec_open2(vcodec_, vcodec, nullptr)) < 0)
        return fail("avcodec_open2(video): " + err_str(ret));

    width_ = vcodec_->width;
    height_ = vcodec_->height;
    if (width_ <= 0 || height_ <= 0)
        return fail("流参数不完整（网络流探测不足或文件损坏）");
    double fr = av_q2d(vst->avg_frame_rate);
    if (fr <= 0) fr = av_q2d(vst->r_frame_rate);
    fps_ = fr > 0 ? fr : 25.0;
    duration_sec_ = fmt_->duration > 0 ? fmt_->duration / (double)AV_TIME_BASE : 0.0;

    // R28：HDR 传递函数识别（PQ=smpte2084 / HLG=arib-std-b67），供 shader 做色调映射。
    // 帧级 color_trc 优先，缺失时退回流级（部分封装只在 stream 侧标注）
    hdr_mode_ = 0;
    const int trcFrame = (int)vst->codecpar->color_trc;
    const int trcStream = (int)fmt_->streams[video_stream_]->codecpar->color_trc;
    const int trc = trcFrame != AVCOL_TRC_UNSPECIFIED ? trcFrame : trcStream;
    if (trc == AVCOL_TRC_SMPTE2084) {
        hdr_mode_ = 1;
        fprintf(stderr, "[video] HDR: PQ (HDR10) → SDR 色调映射启用\n");
    } else if (trc == AVCOL_TRC_ARIB_STD_B67) {
        hdr_mode_ = 2;
        fprintf(stderr, "[video] HDR: HLG → SDR 色调映射启用\n");
    }

    // R54：流侧 HDR 亮度元数据——tonemap 白点（替换 R28 的固定 ×2 余量）。
    // MaxCLL 单位就是 nits；mastering display 的 max_luminance rational 分母 10000，
    // av_q2d 直接得 nits。CLL 优先（内容实测峰值），mastering 兜底（母版显示器能力）
    max_lum_ = 0;
    for (int i = 0; i < vst->codecpar->nb_coded_side_data && max_lum_ <= 0; ++i) {
        const AVPacketSideData& sd = vst->codecpar->coded_side_data[i];
        if (sd.type == AV_PKT_DATA_CONTENT_LIGHT_LEVEL &&
            sd.size >= (int)sizeof(AVContentLightMetadata))
            max_lum_ = (int)((const AVContentLightMetadata*)sd.data)->MaxCLL;
    }
    for (int i = 0; i < vst->codecpar->nb_coded_side_data && max_lum_ <= 0; ++i) {
        const AVPacketSideData& sd = vst->codecpar->coded_side_data[i];
        if (sd.type == AV_PKT_DATA_MASTERING_DISPLAY_METADATA &&
            sd.size >= (int)sizeof(AVMasteringDisplayMetadata) &&
            ((const AVMasteringDisplayMetadata*)sd.data)->max_luminance.num > 0)
            max_lum_ = (int)av_q2d(((const AVMasteringDisplayMetadata*)sd.data)->max_luminance);
    }
    if (hdr_mode_ > 0)
        fprintf(stderr, "[video] HDR 白点：%s nits\n",
                max_lum_ > 0 ? std::to_string(max_lum_).c_str() : "未知（按 1000 兜底）");

    // ---- 色彩矩阵（YUV→RGB 用哪个）与色域范围 ----------------------------
    // 此前 VideoRhiItem 一律按帧高猜：>=720p 当 BT.709，否则 BT.601。
    // 那个猜测在两类真实内容上会错：
    //   · >=720p 的 BT.601 内容（老 DVD、模拟信号录制、早期监控录屏）
    //   · <720p 的 BT.709 内容（网络小视频、竖屏短视频、手机拍摄后压的片子）
    // 错的后果是**颜色偏但不崩溃**——饱和色偏差最大实测约 39/255(15%)，
    // 中性色不受影响，所以肉眼第一眼未必察觉，看久了会觉得"发闷/发艳"。
    // 这类缺陷没有任何告警，是最难被发现的一类。
    //
    // 优先读流元数据（codecpar->color_space）；未标注时退回按分辨率猜，
    // 保持与此前一致的行为，不引入新回归。
    matrix_ = 0; // 0=未确定
    {
        const int spFrame = (int)vst->codecpar->color_space;
        const int spStream = (int)fmt_->streams[video_stream_]->codecpar->color_space;
        const int sp = spFrame != AVCOL_SPC_UNSPECIFIED ? spFrame : spStream;
        if (sp == AVCOL_SPC_BT709) {
            matrix_ = 709;
        } else if (sp == AVCOL_SPC_BT470BG || sp == AVCOL_SPC_SMPTE170M) {
            matrix_ = 601;
        } else if (sp == AVCOL_SPC_BT2020_NCL || sp == AVCOL_SPC_BT2020_CL) {
            // BT.2020 是 HDR 的母版空间：hdr 路径里已由 bt2020To709() 收敛，
            // 但 SDR 矩阵变换仍需要一组合适的基。709 是最接近的下限近似。
            matrix_ = 709;
            fprintf(stderr, "[video] 色彩空间 BT.2020 → 按 BT.709 矩阵渲染（HDR 路径另有色域收敛）\n");
        } else {
            matrix_ = 0; // 未标注：交给渲染层按分辨率兜底
        }
        if (matrix_ > 0)
            fprintf(stderr, "[video] 色彩矩阵：BT.%d（来自流元数据）\n", matrix_);
    }

    // ---- 色域范围（limited/full）---------------------------------------
    // shader 一直按 limited range 展开（16-235 / 16-240），这是 8bit 消费内容的
    // 事实标准，绝大多数片子不标注也确实是 limited。但 full range（PC 录屏、
    // 部分剪辑软件导出）会整体偏暗且对比不足。这里读元数据，缺失仍按 limited。
    full_range_ = false;
    {
        const int rgFrame = (int)vst->codecpar->color_range;
        const int rgStream = (int)fmt_->streams[video_stream_]->codecpar->color_range;
        const int rg = rgFrame != AVCOL_RANGE_UNSPECIFIED ? rgFrame : rgStream;
        full_range_ = (rg == AVCOL_RANGE_JPEG); // JPEG = full range
        if (rg != AVCOL_RANGE_UNSPECIFIED)
            fprintf(stderr, "[video] 色域范围：%s\n", full_range_ ? "full" : "limited");
    }

    // R34：直播流判定——无时长且输入不可 seek（HLS live/直播推流）。
    // 点播网络流有 duration>0，不误伤；本地文件恒可 seek，也不误伤。
    is_live_ = fmt_->duration <= 0 &&
               (!fmt_->pb || !(fmt_->pb->seekable & AVIO_SEEKABLE_NORMAL));
    if (is_live_)
        fprintf(stderr, "[video] 直播流：拖动禁用，EOF 不触发连播\n");

    sws_ = sws_getContext(width_, height_, vcodec_->pix_fmt,
                          width_, height_, AV_PIX_FMT_RGB24,
                          SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_)
        return fail("sws_getContext 失败（不支持的像素格式？）");

    vframe_ = av_frame_alloc();
    rgb_frame_ = av_frame_alloc();
    if (!vframe_ || !rgb_frame_)
        return fail("视频帧分配失败（内存不足？）");
    // 尺寸乘法用 size_t：4K(3840×2160×3) 已在 int 边界附近，再乘高会溢出成负数
    rgb_buf_ = (uint8_t*)av_malloc((size_t)width_.load() * (size_t)height_.load() * 3u);
    if (!rgb_buf_)
        return fail("RGB 缓冲分配失败（内存不足？）");
    if (av_image_fill_arrays(rgb_frame_->data, rgb_frame_->linesize, rgb_buf_,
                             AV_PIX_FMT_RGB24, width_, height_, 1) < 0)
        return fail("RGB 缓冲绑定失败");

    // ---- 音频流（可选：没有也能无声播）；audioPref 指定流号用于换轨 ----
    audio_stream_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_AUDIO, audioPref, -1, nullptr, 0);
    // 第七轮 review：失败时 av_find_best_stream 返回的是 AVERROR（如 -1381258232），不是 -1。
    // 全仓判据都用 >= 0 所以不影响分支，但 audioStream() 会把这个错误码暴露给 UI
    if (audio_stream_ < 0)
        audio_stream_ = -1;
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
                // ---- R27：先开设备拿到驱动实际给的采样率，再据此建重采样器 ----
                // 顺序是关键：若按"用户请求率"建 swr 而驱动实际跑另一个率，
                // 重采样就会悄悄由 SDL 内部完成，用户配的 soxr/precision 等于白配
                const int want_rate = resolveOutRate(audio_rate_, audio_cfg_.out_rate);
                if (!audio_.open(want_rate, audio_channels_, err, audio_cfg_.device)) {
                    // 无输出端点（远程桌面禁音频/音频服务停止）→ 降级无声播放，
                    // 不让整个文件打不开（与下方 build_swr 失败同款范式）
                    fprintf(stderr, "[audio] 设备打开失败，无声播放: %s\n",
                            err ? err->c_str() : "?");
                    avcodec_free_context(&acodec_);
                    audio_stream_ = -1;
                }
                const int dev_rate = audio_.deviceRate() > 0 ? audio_.deviceRate() : want_rate;
                std::string swr_err;
                if (!build_swr(dev_rate, &swr_err)) {
                    audio_.close();
                    avcodec_free_context(&acodec_);
                    audio_stream_ = -1; // 重采样失败退回无声
                } else {
                    aframe_ = av_frame_alloc();
                    if (aframe_) {
                        conv_buf_ = (uint8_t*)av_malloc(1 << 16);
                        if (!conv_buf_) {
                            av_frame_free(&aframe_);
                            fprintf(stderr, "[audio] conv_buf 分配失败，退回无声\n");
                            audio_.close();
                            avcodec_free_context(&acodec_);
                            audio_stream_ = -1;
                        } else {
                            conv_buf_bytes_ = 1 << 16;
                        }
                    } else {
                        fprintf(stderr, "[audio] 音频帧分配失败，退回无声\n");
                        audio_.close();
                        avcodec_free_context(&acodec_);
                        audio_stream_ = -1;
                    }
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
    io_error_.store(false); // 换片重置读错误态
    eof_fired_.store(false); // 换片复用同一实例：EOF 通知必须对新文件重新武装
    demux_done_.store(false); // R8：管线状态标记随之复位（否则 seek 会误判 EOF 重启线程）
    is_open_ = true;

    // ---- 内挂字幕流（可选，R4）：demux 线程直接解码，不占 packet 队列 ----
    // 第八轮 review：subPref == kSubtitleOff 时**不做**自动选择。原实现把"关闭"也译成 -1 传进来，
    // 而 -1 在 av_find_best_stream 里正是"自动挑最佳"→ 点"关闭"重开后字幕依旧挂着，
    // 且 QML 的 `currentSubtitleTrack === -1` 判断永远不亮（实测 t3sub.mkv 始终 sub=2）。
    sub_stream_ = (subPref == kSubtitleOff)
        ? -1
        : av_find_best_stream(fmt_, AVMEDIA_TYPE_SUBTITLE, subPref, -1, nullptr, 0);
    // 第七轮 review：同 audio_stream_——失败返回 AVERROR，而 QML 用 `currentSubtitleTrack === -1`
    // 判断"关闭"项是否勾选，错误码会让该判断永远为假
    if (sub_stream_ < 0)
        sub_stream_ = -1;
    if (sub_stream_ >= 0) {
        const AVStream* sst = fmt_->streams[sub_stream_];
        const AVCodec* scodec = avcodec_find_decoder(sst->codecpar->codec_id);
        if (scodec) {
            subcodec_ = avcodec_alloc_context3(scodec);
            // 第七轮 review：必须把 codecpar 搬进解码器上下文（与视频 107 行、音频 261 行同口径）。
            // 漏了这一步，dvdsub 的调色板（extradata）等参数全丢 → 字幕颜色错/解码器 init 失败
            if (!subcodec_ || avcodec_parameters_to_context(subcodec_, sst->codecpar) < 0
                || avcodec_open2(subcodec_, scodec, nullptr) < 0) {
                avcodec_free_context(&subcodec_);
                sub_stream_ = -1;
            }
        } else {
            sub_stream_ = -1;
        }
    }
    fprintf(stderr, "[subtitle] 内挂字幕流: %d (%s) discard_before=%d\n", sub_stream_,
            sub_stream_ >= 0 ? avcodec_get_name(fmt_->streams[sub_stream_]->codecpar->codec_id) : "无",
            sub_stream_ >= 0 ? (int)fmt_->streams[sub_stream_]->discard : -1);
    if (sub_stream_ >= 0)
        fmt_->streams[sub_stream_]->discard = AVDISCARD_DEFAULT; // 确保 demuxer 输出该流
    // open 前请求的倍速（如 WP_SPEED 启动钩子）现在才能真正应用。
    // 第六轮 review：loudnorm / 均衡器是持久化成员、跨片不重置——若在 1x 开新片，旧判据
    // (pending_speed_ != 1.0f) 不成立就跳过建图，本片的 loudnorm/EQ 会静默失效
    //（前一片的 ln_req_/eq_req_ 一次性标志已被音频线程消费）。故只要任一音频滤镜开着
    // 就建图（apply_tempo 对 1x+滤镜 会建 atempo=1.0 占位图，见 R46）
    if (audio_stream_ >= 0 &&
        (pending_speed_ != 1.0f || loudnorm_.load() || eqPreset_.load() != 0))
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
    {
        // 改谓词与 notify 分离会丢唤醒：持 pause_mu_ 改状态，确保等待端要么已排队要么能看到新值
        std::lock_guard<std::mutex> lk(pause_mu_);
        if (paused_.load() == paused)
            return;
        paused_.store(paused);
    }
    audio_.setPaused(paused);
    pause_cv_.notify_all();
}

// R6：暂停态前进一步——唤醒 video_loop 消费一帧后重新挂起
bool VideoPlayer::stepForward()
{
    if (!is_open_ || !paused_.load())
        return false;
    {
        std::lock_guard<std::mutex> lk(pause_mu_);
        step_req_.store(true);
    }
    pause_cv_.notify_all();
    return true;
}

void VideoPlayer::stop()
{
    io_abort_.store(true); // H3：先立中断标志，打断可能阻塞在 av_read_frame 的 demux 线程（网络/慢盘）
    {
        // 与等待端同一把锁改谓词，杜绝 stop 丢唤醒→ join 卡死
        std::lock_guard<std::mutex> lk(pause_mu_);
        running_ = false;
        paused_ = false;
    }
    // 关键：暂停中音频线程可能冻结在 audio_.write() 的背压等待上，
    // 必须在 join 前唤醒它，否则 audio_th_.join() 永久卡死（close() 在 join 之后够不到）
    audio_.requestAbort();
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
    int pkt_n = 0, pkt_v = 0, pkt_a = 0, pkt_s = 0, pkt_o = 0;
    AVPacket* pkt = av_packet_alloc();
    int read_retry = 0; // 非 EOF 错误的连续重试计数（成功读包即清零）
    while (running_) {
        // seek 请求（UI 线程投递）：在读包间隙于本线程执行，避开 FormatContext 竞争
        const double req = seek_req_.exchange(-1.0);
        if (req >= 0.0)
            do_seek(req);

        const int rret = av_read_frame(fmt_, pkt);
        if (rret < 0) {
            // R92：seek 打断——io_wake_ 是"自己人"标记，不能当断流记 io_error_，
            // 回循环头消费 seek_req_ 才是正确出口（AVERROR_EXIT 也可能是 stop 所致，
            // 那种情况 running_ 已为 false，落到下面的通用错误分支后随循环退出）
            if (rret == AVERROR_EXIT && running_ && io_wake_.exchange(false)) {
                fprintf(stderr, "[demux] seek 打断阻塞读包，转去执行定位\n");
                continue;
            }
            if (rret == AVERROR_EOF)
                break; // 真播完：放 EOF 哨兵后收工
            // 可重试的瞬时错误（网络抖动/超时）：短睡后退避重试，
            // 重试耗尽才当断流——此前任何错误都被误当 EOF 触发连播跳集
            if (running_ && ++read_retry <= 8 &&
                (rret == AVERROR(EAGAIN) || rret == AVERROR(ETIMEDOUT))) {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                continue;
            }
            fprintf(stderr, "[demux] 读流错误（非 EOF）: %s\n", err_str(rret).c_str());
            io_error_.store(true);
            break;
        }
        read_retry = 0;
        // R4 诊断：包分布统计（每 1000 包一行）。计数器在 demux_loop 开头声明
        // （旧版声明在块内，n 恒为 1，日志一次都不会打印）
        ++pkt_n;
        if (pkt->stream_index == video_stream_) ++pkt_v;
        else if (pkt->stream_index == audio_stream_) ++pkt_a;
        else if (pkt->stream_index == sub_stream_) ++pkt_s;
        else ++pkt_o;
        if (pkt_n % 1000 == 0)
            fprintf(stderr, "[demux] %d pkts: v=%d a=%d sub=%d other=%d\n",
                    pkt_n, pkt_v, pkt_a, pkt_s, pkt_o);
        if (pkt->stream_index == video_stream_) {
            vq_.push(pkt);
            pkt = av_packet_alloc(); // 队列接管了所有权，换新包继续读
        } else if (pkt->stream_index == audio_stream_ && acodec_) {
            aq_.push(pkt);
            pkt = av_packet_alloc();
        } else if (pkt->stream_index == sub_stream_ && subcodec_) {
            // R4：字幕包稀疏且解码轻，直接在本线程处理，不进队列
            decodeSubtitle(pkt);
        } else {
            if (pkt->stream_index == sub_stream_)
                fprintf(stderr, "[subtitle] 包到了但 subcodec_ 为空！\n");
            av_packet_unref(pkt);
        }
    }
    av_packet_free(&pkt);
    vq_.push(nullptr); // EOF 哨兵
    aq_.push(nullptr);
    demux_done_.store(true); // R8：管线已结束（seek 时需要重启）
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

        // 第七轮 review：设备率变更（热切换换了台默认采样率不同的设备）→ 按新率重建 swr/滤镜图。
        // 与倍速请求同样在循环头消费：重建要持 speed_mu_，此处必然不在 write() 背压里
        if (const int newRate = swr_rate_req_.exchange(0); newRate > 0)
            rebuild_audio_for_rate(newRate);

        // H2：在循环头（此处必然不在 write() 内，拿 speed_mu_ 安全）消费异步倍速请求
        if (const float s = speed_req_.exchange(0.f); s > 0.f)
            apply_tempo(s);
        // R46：loudnorm/均衡器 开关或参数变更 → 按当前速度重建滤镜图（同在此线程，无锁竞争）
        if (ln_req_.exchange(false) || eq_req_.exchange(false))
            apply_tempo(audio_.speed());

        if (aflush_req_.exchange(false))
            avcodec_flush_buffers(acodec_); // R11：本线程内 flush

        AVPacket* pkt = aq_.pop();
        if (!pkt) { eof = true; break; } // EOF 哨兵
        if (avcodec_send_packet(acodec_, pkt) < 0) {
            av_packet_free(&pkt);
            continue;
        }
        av_packet_free(&pkt);

        while (avcodec_receive_frame(acodec_, aframe_) == 0) {
            // pts 的换算在 handle_audio_frame 内部做（同一算式，别在这里重复算）
            handle_audio_frame(aframe_);
        }
    }
    // 冲刷解码器尾部缓存
    fprintf(stderr, "[audio] audio_loop 退出循环 eof=%d running=%d\n", (int)eof, (int)running_.load());
    if (running_ && eof) {
        avcodec_send_packet(acodec_, nullptr);
        while (avcodec_receive_frame(acodec_, aframe_) == 0)
            handle_audio_frame(aframe_);
        // R12：atempo 图内还有尾帧样本（约数百 ms），drain 干净再结束
        if (tempo_.valid()) {
            std::lock_guard<std::mutex> lk(speed_mu_);
            const uint64_t before = audio_.bytes_written();
            drain_tempo_locked();
            fprintf(stderr, "[speed] EOF drain: %llu bytes 尾部样本\n",
                    (unsigned long long)(audio_.bytes_written() - before));
        } else if (swr_) {
            // R27：重采样时 libswresample 内部按滤波器长度缓存了若干样本，
            // 不在 EOF 冲刷出来就会丢掉结尾一小段、时钟也少算这一段
            std::lock_guard<std::mutex> lk(speed_mu_);
            const uint64_t before = audio_.bytes_written();
            flush_swr_tail_locked();
            const uint64_t tail = audio_.bytes_written() - before;
            if (tail > 0)
                fprintf(stderr, "[audio] EOF swr flush: %llu bytes 尾部样本\n",
                        (unsigned long long)tail);
        }
    }
    // EOF 且有音频轨：等环形缓冲播空后通知（EOF 连播，M5）。
    // eof_fired_ 防重（与无音轨路径共用同一个出口）；stop()（用户主动换片/关闭）不算 EOF
    if (running_ && eof && audio_stream_ >= 0 && !eof_fired_.load()) {
        fprintf(stderr, "[audio] EOF 等缓冲播空，buffered=%.2fs\n", audio_.buffered());
        while (running_ && audio_.buffered() > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        notifyEofOnce("audio");
    }
}

// 第七轮 review：EOF 通知的唯一出口。抽出来的原因：原实现只在 audio_loop 尾部发通知，
// 而无音轨文件（以及"音频设备打不开 → 降级无声"）时 audio_loop **根本不会启动**
// → 自动连播 / 列表循环 / 看完关机全部静默失效（实测 v_only.avi 播到结尾无任何 EOF 日志）。
// "等缓冲播空"的语义留在 audio_loop 里，本函数只负责防重与派发
void VideoPlayer::notifyEofOnce(const char* why)
{
    if (!running_ || eof_fired_.exchange(true))
        return;
    fprintf(stderr, "[eof] EOF 触发（%s）\n", why);
    if (eof_cb_)
        eof_cb_();
}

void VideoPlayer::handle_audio_frame(AVFrame* aframe)
{
    // swr_/tempo_ 可能被 UI 线程的 set_playback_speed 并发重建，必须持锁
    std::lock_guard<std::mutex> lk(speed_mu_);

    const double pts = aframe->pts == AV_NOPTS_VALUE
        ? -1.0
        : av_q2d(fmt_->streams[audio_stream_]->time_base) * aframe->pts
              - start_time_sec_.load();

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

    // 1x：swr 做格式转换 +（R27 起）必要时真正重采样到设备输出率
    int out_samples = swr_get_out_samples(swr_, aframe->nb_samples);
    if (out_samples <= 0) return;
    const int need_bytes = out_samples * audio_channels_ * 2;
    if (need_bytes > conv_buf_bytes_) {
        // 重采样后单帧输出样本数会大于输入（44.1k→48k ≈ ×1.088，22.05k→48k ≈ ×2.18），
        // 固定 64KB 在大帧上会不够。丢一帧会造成爆音 + 时钟跳变，所以扩容而不是丢弃
        uint8_t* bigger = (uint8_t*)av_realloc(conv_buf_, (size_t)need_bytes);
        if (!bigger) {
            fprintf(stderr, "[audio] conv_buf 扩容失败（需要 %d 字节），丢一帧\n", need_bytes);
            return;
        }
        conv_buf_ = bigger;
        conv_buf_bytes_ = need_bytes;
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
    // R37：A-B 循环门卫——音频时钟越过 B 回跳 A（音频即主时钟，回跳后全管线跟随）
    maybeLoopBack();
}

// 第七轮 review：A-B 回跳门卫。原实现内联在 handle_audio_frame 里，而无音轨文件根本不走那条路径
//（video_loop 按帧时长自行定速）→ A-B 循环在无音轨素材上完全失效，UI 却照常显示"循环中"
void VideoPlayer::maybeLoopBack()
{
    // R92：区间由 GUI 线程写、两个解码线程读，先各取一次快照再比较——
    // 逐字段读原子量会让 a/b 来自两个不同世代（改区间瞬间可能误触发）
    const double a = loop_a_.load();
    const double b = loop_b_.load();
    if (b > a && a >= 0 && running_) {
        if (position_sec_.load() >= b)
            seek(a); // 复用内核 seek（清队列+刷解码器），PTS 落回区间内
    }
}

// R12：需持 speed_mu_。push(nullptr) 后图进入 EOF 态，调用方随后必须 destroy
void VideoPlayer::drain_tempo_locked()
{
    if (!tempo_.valid())
        return;
    if (!tempo_.push(nullptr))
        return;
    AVFrame* of = av_frame_alloc();
    double chunk_pts = -1.0; // 首块内容 pts 接在已写样本之后，靠 AudioOutput 续块累计
    while (tempo_.pull(of)) {
        const int bytes = of->nb_samples * audio_channels_ * 2;
        if (bytes > 0)
            audio_.write(of->data[0], bytes, chunk_pts);
        chunk_pts = -1.0;
        av_frame_unref(of);
    }
    av_frame_free(&of);
}

// ---- 视频解码线程：解码 → sws → 按音频时钟决定播/追/丢 ----
// R7：解码器格式协商——优先 D3D11VA 帧格式，失败返回首个软件格式
enum AVPixelFormat VideoPlayer::get_hw_format(AVCodecContext* ctx, const enum AVPixelFormat* fmts)
{
    auto* self = static_cast<VideoPlayer*>(ctx->opaque);
    for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == self->hw_pix_fmt_)
            return *p;
    fprintf(stderr, "[hw] 硬解格式协商失败，回退软解\n");
    return fmts[0];
}

// H3：AVIO 中断回调——返回非 0 使阻塞中的 avio/avformat 调用立即返回 AVERROR_EXIT。
// stop() 期间 io_abort_=true；seek() 期间 io_wake_=true（读包线程据此区分拖动与断流）
int VideoPlayer::io_interrupt(void* opaque)
{
    auto* self = static_cast<VideoPlayer*>(opaque);
    return (self->io_abort_.load() || self->io_wake_.load()) ? 1 : 0;
}

// 帧尺寸变化（转码不规整文件/流内分辨率切换）时重建 RGB 缓冲与两条惰性 sws 链。
// open 时按容器探测尺寸建好，中途变化不重建就会 sws 越界写/旧尺寸缓冲上屏花屏
void VideoPlayer::rebuild_video_buffers()
{
    fprintf(stderr, "[video] 帧尺寸变化 → %dx%d，重建缓冲/缩放链\n", width_.load(), height_.load());
    if (rgb_buf_) { av_free(rgb_buf_); rgb_buf_ = nullptr; }
    rgb_buf_ = (uint8_t*)av_malloc((size_t)width_.load() * (size_t)height_.load() * 3u);
    if (!rgb_buf_) {
        fprintf(stderr, "[video] %dx%d RGB 缓冲分配失败，本次重建放弃\n", width_.load(), height_.load());
        // 第七轮 review：必须让 rgb_frame_ 的 data 失效。原实现只跳过"重新绑定"，rgb_frame_->data
        // 仍指向刚 free 的旧缓冲 → 下方若重建了 sws_，下一帧 sws_scale 会把新尺寸画面
        // 写进已释放内存（堆破坏 0xC0000374），frame_cb_ 还会收到 nullptr
        if (rgb_frame_)
            av_frame_unref(rgb_frame_);
    }
    if (rgb_frame_ && rgb_buf_) {
        av_frame_unref(rgb_frame_);
        av_image_fill_arrays(rgb_frame_->data, rgb_frame_->linesize, rgb_buf_,
                             AV_PIX_FMT_RGB24, width_, height_, 1);
    }
    // sws_ 必须与新尺寸一起重建：RGB 回退路径（下方 sws_scale(sws_,…)）在尺寸变化后
    // 仍会走，若只释放不重建就是空指针解引用。源格式沿用 open() 的口径（vcodec_->pix_fmt）
    // 第七轮 review：rgb_buf_ 分配失败时不建链——否则 RGB 分支会拿空 rgb_frame_->data 去写
    if (sws_) { sws_freeContext(sws_); sws_ = nullptr; }
    if (vcodec_ && rgb_buf_)
        sws_ = sws_getContext(width_, height_, vcodec_->pix_fmt,
                              width_, height_, AV_PIX_FMT_RGB24,
                              SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_)
        fprintf(stderr, "[video] %dx%d 重建 sws 失败，本片后续走 YUV 路径\n", width_.load(), height_.load());
    if (hw_sws_) { sws_freeContext(hw_sws_); hw_sws_ = nullptr; }
    if (hw_yuv_frame_) av_frame_free(&hw_yuv_frame_);
    if (yuv_sws_ && yuv_sws_ != (SwsContext*)-1) sws_freeContext(yuv_sws_);
    yuv_sws_ = nullptr; // 含哨兵一并重置，新尺寸下重新探测归一化路径
    if (yuv_norm_frame_) av_frame_free(&yuv_norm_frame_);
}

void VideoPlayer::video_loop()
{
    const double frame_dur = 1.0 / fps_.load();
    // 同步阈值（ffplay 同款思路）：落后超过 kDropThreshold 才丢帧，超前则等待
    constexpr double kDropThreshold = 0.10; // 100ms ≈ 25fps 下 2.5 帧，容忍轻微抖动
    // R92：EOF 冲刷态。队列出现 EOF 哨兵后不再退出线程，而是 send_packet(nullptr)
    // 让解码器吐出多线程/重排缓存里的尾帧；这些帧跳过时钟等待与"落后就丢"，
    // 否则音频时钟已经走到片尾，尾帧会被整批丢掉（等于没 drain）
    bool draining = false;

    while (running_) {
        {
            std::unique_lock<std::mutex> lk(pause_mu_);
            // R6：单步请求也会唤醒（消费一帧后重新挂起）
            pause_cv_.wait(lk, [&] {
                return !paused_.load() || !running_.load() || step_req_.load();
            });
        }
        if (!running_) break;
        const bool stepping = step_req_.exchange(false); // 单步时跳过时钟等待
        if (vflush_req_.exchange(false))
            avcodec_flush_buffers(vcodec_); // R11：本线程内 flush（契约串行）

        AVPacket* pkt = nullptr;
        if (!draining) {
            pkt = vq_.pop();
            if (!pkt) {
                // R92：EOF 不再直接 break。每个文件结尾丢 thread_count 帧的根因是
                // 解码器（尤其多线程软解）还缓存着未吐出的帧，必须 send nullptr 冲刷。
                avcodec_send_packet(vcodec_, nullptr);
                draining = true;
                fprintf(stderr, "[video] EOF drain：冲刷解码器尾帧\n");
            }
        }
        if (!draining) {
            if (avcodec_send_packet(vcodec_, pkt) < 0) {
                av_packet_free(&pkt);
                continue;
            }
            av_packet_free(&pkt);
        }

        while (running_) {
            int ret = avcodec_receive_frame(vcodec_, vframe_);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                if (draining) {
                    // 第七轮 review：无音频轨时 EOF 通知没有别的出口（audio_loop 不会启动）——
                    // 有音轨时必须由 audio_loop 在缓冲播空后通知，这里不能抢先
                    if (audio_stream_ < 0)
                        notifyEofOnce("video-only");
                    return; // 尾帧已全部上屏
                }
                break;
            }
            if (ret < 0) {
                // 瞬时解码错误（损坏流常见）：丢帧续播而非杀线程——
                // 旧实现 goto done 后 demux 会永久阻塞在满队列上，整条管线假死
                video_dropped_.fetch_add(1);
                if (draining)
                    break; // 冲刷态不再重试，交给循环尾统一收口
                continue;
            }

            // 帧尺寸与建好的一致才是安全前提；变化时先重建缓冲/缩放链（防下方 sws 越界写）
            if (vframe_->width > 0 && vframe_->height > 0 &&
                (vframe_->width != width_ || vframe_->height != height_)) {
                width_ = vframe_->width;
                height_ = vframe_->height;
                rebuild_video_buffers();
            }

            const AVStream* st = fmt_->streams[video_stream_];
            // R92：减去容器起点——.ts 的 PTS 从 1.44s 起，不归零会让进度条从 1.44 开始、
            // 首帧被误判"已播 1.4s"而在 seek/续播时整体偏
            const double pts = vframe_->pts == AV_NOPTS_VALUE
                ? position_sec_.load()
                : av_q2d(st->time_base) * vframe_->pts - start_time_sec_.load();
            // 有音轨时 position 由音频主时钟推进；drain 尾帧不能把进度条提前拽到片尾
            if (audio_stream_ < 0 || !draining)
                position_sec_.store(pts);
            // 第七轮 review：无音轨时没有音频时钟推进点，A-B 回跳必须在这里判（有音轨时由
            // handle_audio_frame 统一判，避免两处重复触发 seek）
            if (!draining && audio_stream_ < 0)
                maybeLoopBack();

            // 音频主时钟同步：视频帧 pts 对齐 audio clock（单步时直接上屏不等时钟）。
            // R58：audio_delay 只作用于这一处比较——画面相对音频平移（正=画面提前等音频），
            // position/进度条不受影响（clock() 本身不改，改了会连累 seek/进度显示）
            if (!draining && audio_stream_ >= 0 && !stepping) {
                double ac = audio_.clock() - audio_delay_.load();
                if (ac >= 0) {
                    const double diff = pts - ac; // >0 视频超前（该等），<0 落后（该追/丢）
                    if (diff < -kDropThreshold) {
                        video_dropped_.fetch_add(1); // 落后太多：直接跳过不上屏
                        continue;
                    }
                    if (diff > 0) {
                        // 分片等待：每片 ≤20ms 并重读时钟——seek/切速造成的秒级
                        // diff 不再一次睡满（旧实现是它们冻结画面的公共放大器）
                        double remain = diff;
                        while (remain > 0 && running_ && !paused_.load()) {
                            const double slice = remain > 0.020 ? 0.020 : remain;
                            std::this_thread::sleep_for(
                                std::chrono::duration<double>(slice));
                            const double ac2 = audio_.clock();
                            if (ac2 > 0)
                                remain = pts - ac2; // 时钟被 seek/切速改写时立即收敛
                            else
                                remain -= slice;
                        }
                    }
                } else {
                    // 音频时钟暂不可用（启动瞬间）：退化为按帧率定时
                    std::this_thread::sleep_for(std::chrono::duration<double>(frame_dur));
                }
            } else if (!draining && !stepping) {
                // 无音轨文件：M1 行为按帧率，倍速因子参与（R6）
                std::this_thread::sleep_for(
                    std::chrono::duration<double>(frame_dur / video_speed_.load()));
            }

            const auto t0 = std::chrono::steady_clock::now();
            if (yuv_cb_ && vframe_->format == AV_PIX_FMT_YUV420P) {
                // R5：YUV420P 直出三平面（渲染端 GPU 上色），省掉 swscale CPU 拷贝
                const uint8_t* planes[3] = { vframe_->data[0], vframe_->data[1], vframe_->data[2] };
                const int strides[3] = { vframe_->linesize[0], vframe_->linesize[1], vframe_->linesize[2] };
                yuv_cb_(planes, strides, width_, height_, pts);
            } else if (yuv_cb_ && vframe_->format != hw_pix_fmt_) {
                // R28：高位深/422/444 软解帧（10bit 等）——sws 归一化到 YUV420P 8bit
                // 进同一条 GPU 渲染路径，不再掉进 RGB24 CPU 回退（画质与性能双输）。
                // 色调映射（PQ/HLG→SDR）在 shader 端做（见 yuv.frag），此处只做格式归一。
                if (!yuv_sws_ || !yuv_norm_frame_ ||
                    yuv_norm_frame_->width != vframe_->width ||
                    yuv_norm_frame_->height != vframe_->height) {
                    const AVPixelFormat srcFmt = (AVPixelFormat)vframe_->format;
                    if (yuv_sws_ && yuv_sws_ != (SwsContext*)-1) sws_freeContext(yuv_sws_);
                    yuv_sws_ = sws_getContext(width_, height_, srcFmt,
                                              width_, height_, AV_PIX_FMT_YUV420P,
                                              SWS_BILINEAR, nullptr, nullptr, nullptr);
                    if (!yuv_sws_) {
                        fprintf(stderr, "[hw] 像素格式 %s 无 sws 归一化路径，回退 RGB\n",
                                av_get_pix_fmt_name(srcFmt));
                        yuv_sws_ = (SwsContext*)-1; // 哨兵：本片不再重试
                    } else {
                        fprintf(stderr, "[video] %s → YUV420P 归一化路径（R28）\n",
                                av_get_pix_fmt_name(srcFmt));
                    }
                }
                if (yuv_sws_ != (SwsContext*)-1) {
                    if (!yuv_norm_frame_) {
                        yuv_norm_frame_ = av_frame_alloc();
                        if (!yuv_norm_frame_) { fprintf(stderr, "[video] 归一化帧分配失败，丢一帧\n"); continue; }
                        yuv_norm_frame_->format = AV_PIX_FMT_YUV420P;
                        yuv_norm_frame_->width = width_;
                        yuv_norm_frame_->height = height_;
                        if (av_frame_get_buffer(yuv_norm_frame_, 1) < 0) {
                            av_frame_free(&yuv_norm_frame_);
                            fprintf(stderr, "[video] 归一化帧缓冲分配失败，丢一帧\n");
                            continue;
                        }
                    }
                    sws_scale(yuv_sws_, vframe_->data, vframe_->linesize,
                              0, height_, yuv_norm_frame_->data, yuv_norm_frame_->linesize);
                    const uint8_t* planes[3] = { yuv_norm_frame_->data[0], yuv_norm_frame_->data[1], yuv_norm_frame_->data[2] };
                    const int strides[3] = { yuv_norm_frame_->linesize[0], yuv_norm_frame_->linesize[1], yuv_norm_frame_->linesize[2] };
                    yuv_cb_(planes, strides, width_, height_, pts);
                } else if (sws_) {
                    sws_scale(sws_, vframe_->data, vframe_->linesize,
                              0, vframe_->height, rgb_frame_->data, rgb_frame_->linesize);
                    if (frame_cb_)
                        frame_cb_(rgb_buf_, width_, height_, pts);
                }
            } else if (yuv_cb_ && vframe_->format == hw_pix_fmt_ && hw_pix_fmt_ != AV_PIX_FMT_NONE) {
                // R7：D3D11VA 帧 → 下载到系统内存 → sws 归一化 YUV420P → 同一 GPU 渲染路径
                // 第六轮 review：hw_sw_frame_ 是下载目标——av_hwframe_transfer_data 契约要求 dst 已按
                // 格式/尺寸分配且与 src 相等（见 hwcontext.h），open() 只 alloc 了结构体
                // 第七轮 review：格式**不能写死 NV12**。D3D11VA 的软件格式随位深变化（8bit=NV12、
                // 10bit=P010/P016），而 transfer 要求 dst.format 在可传输格式列表里：
                // 写死 NV12 会让 10bit 硬解每帧传输失败（画面黑、声音正常），且 P010 按
                // NV12 尺寸分配只有一半大小，某些 FFmpeg 版本会越界写
                AVPixelFormat sw_fmt = AV_PIX_FMT_NV12;
                if (vframe_->hw_frames_ctx) {
                    const auto* fc = reinterpret_cast<const AVHWFramesContext*>(
                        vframe_->hw_frames_ctx->data);
                    if (fc && fc->sw_format != AV_PIX_FMT_NONE)
                        sw_fmt = fc->sw_format;
                }
                if (!hw_sw_frame_ || hw_sw_frame_->width != vframe_->width ||
                    hw_sw_frame_->height != vframe_->height || hw_sw_fmt_ != sw_fmt) {
                    if (hw_sw_frame_) av_frame_unref(hw_sw_frame_);
                    if (!hw_sw_frame_) { hw_sw_frame_ = av_frame_alloc(); if (!hw_sw_frame_) continue; }
                    hw_sw_frame_->format = sw_fmt;
                    hw_sw_frame_->width = vframe_->width;
                    hw_sw_frame_->height = vframe_->height;
                    if (av_frame_get_buffer(hw_sw_frame_, 0) < 0) {
                        av_frame_free(&hw_sw_frame_);
                        hw_sw_fmt_ = AV_PIX_FMT_NONE;
                        fprintf(stderr, "[hw] 下载帧缓冲分配失败（%s），丢一帧\n",
                                av_get_pix_fmt_name(sw_fmt));
                        continue;
                    }
                    hw_sw_fmt_ = sw_fmt;
                    // 格式或尺寸变了：解交错链必须一起重建（否则 sws 仍按旧源格式读）
                    if (hw_sws_) { sws_freeContext(hw_sws_); hw_sws_ = nullptr; }
                    if (hw_yuv_frame_) { av_frame_free(&hw_yuv_frame_); hw_yuv_frame_ = nullptr; }
                }
                if (av_hwframe_transfer_data(hw_sw_frame_, vframe_, 0) < 0) {
                    fprintf(stderr, "[hw] 帧下载失败（源格式 %s），丢一帧\n",
                            av_get_pix_fmt_name(hw_sw_fmt_));
                    continue;
                }
                if (!hw_sws_ || !hw_yuv_frame_ ||
                    hw_yuv_frame_->width != vframe_->width ||
                    hw_yuv_frame_->height != vframe_->height) {
                    if (hw_sws_) { sws_freeContext(hw_sws_); hw_sws_ = nullptr; }
                    if (hw_yuv_frame_) { av_frame_free(&hw_yuv_frame_); hw_yuv_frame_ = nullptr; }
                    hw_sws_ = sws_getContext(width_, height_, hw_sw_fmt_,
                                             width_, height_, AV_PIX_FMT_YUV420P,
                                             SWS_BILINEAR, nullptr, nullptr, nullptr);
                    if (!hw_sws_) {
                        fprintf(stderr, "[hw] %s 解交错链创建失败，丢一帧\n",
                                av_get_pix_fmt_name(hw_sw_fmt_));
                        continue;
                    }
                    hw_yuv_frame_ = av_frame_alloc();
                    if (!hw_yuv_frame_) { fprintf(stderr, "[hw] 解交错帧分配失败，丢一帧\n"); continue; }
                    hw_yuv_frame_->format = AV_PIX_FMT_YUV420P;
                    hw_yuv_frame_->width = width_;
                    hw_yuv_frame_->height = height_;
                    if (av_frame_get_buffer(hw_yuv_frame_, 1) < 0) {
                        av_frame_free(&hw_yuv_frame_);
                        fprintf(stderr, "[hw] 解交错帧缓冲分配失败，丢一帧\n");
                        continue;
                    }
                }
                sws_scale(hw_sws_, hw_sw_frame_->data, hw_sw_frame_->linesize,
                          0, height_, hw_yuv_frame_->data, hw_yuv_frame_->linesize);
                const uint8_t* planes[3] = { hw_yuv_frame_->data[0], hw_yuv_frame_->data[1], hw_yuv_frame_->data[2] };
                const int strides[3] = { hw_yuv_frame_->linesize[0], hw_yuv_frame_->linesize[1], hw_yuv_frame_->linesize[2] };
                yuv_cb_(planes, strides, width_, height_, pts);
            } else if (sws_ && rgb_frame_) {
                sws_scale(sws_, vframe_->data, vframe_->linesize,
                          0, vframe_->height, rgb_frame_->data, rgb_frame_->linesize);
                if (frame_cb_)
                    frame_cb_(rgb_buf_, width_, height_, pts);
            }
            { // R20：解码+转换耗时（指数平滑）与实测帧率
                const double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
                const double prev = decode_ms_.load();
                decode_ms_.store(prev == 0 ? ms : prev * 0.9 + ms * 0.1);
                static thread_local auto last = std::chrono::steady_clock::now();
                const auto now = std::chrono::steady_clock::now();
                const double dt = std::chrono::duration<double>(now - last).count();
                if (dt > 0.001) {
                    const double inst = 1.0 / dt;
                    fps_real_.store(fps_real_.load() == 0 ? inst
                                     : fps_real_.load() * 0.9 + inst * 0.1);
                }
                last = now;
            }
        }

        // R92：drain 态从 receive 循环出来（解码器报错或线程被停）时收口
        if (draining) {
            if (running_ && audio_stream_ < 0)
                notifyEofOnce("video-only");
            return;
        }
    }

done:;
}

// 倍速切换（M4）：speed≠1 时建/重建 atempo 滤镜链（变速不变调），
// speed==1 时销毁滤镜图回到 swr 直通。swr_ 只负责 1x 的格式转换，不再变速
// ---- R46：均衡器预置曲线 ----
// 10 段：31/62/125/250/500/1k/2k/4k/8k/16k Hz，增益 dB。
// 定义在 apply_tempo 之前——滤镜描述生成处要引用 kEqFreqs
namespace {
const int kEqFreqs[10] = { 31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 };

// 人声：抬 200~2k（对白频段），压低频轰头与高频齿音
const int kEqVocal[10] = { -3, -2, 1, 3, 3, 2, 1, 0, -1, -2 };
// 音乐：V 形曲线（低高频各抬，中频让位）
const int kEqMusic[10] = { 4, 3, 1, 0, -1, 0, 1, 2, 3, 4 };
// 电影：低频震撼 + 对白清晰
const int kEqMovie[10] = { 5, 4, 1, 2, 1, 0, 0, 1, 2, 2 };
}

bool VideoPlayer::apply_tempo(float speed)
{
    std::lock_guard<std::mutex> lk(speed_mu_);
    return apply_tempo_locked(speed);
}

// 第七轮 review：不取锁版本——设备率变更时 rebuild_audio_for_rate 已持 speed_mu_，
// 直接调它（再取一次就是 std::mutex 自锁）
bool VideoPlayer::apply_tempo_locked(float speed)
{
    // R46：loudnorm / 均衡器开启时 1x 不能走 swr 直通——滤镜图会被销毁，
    // 两者的参数都在图里。此时仍建图，atempo=1.0 是无代价占位，滤镜才能持续生效。
    // 判据必须同时看 eqPreset_：漏判会让用户在 1x 下开 EQ 却毫无声音变化（静默失效）
    if (speed == 1.0f && !loudnorm_.load() && eqPreset_.load() == 0) {
        tempo_.destroy();
        audio_.setSpeed(1.0f);
        fprintf(stderr, "[speed] 回到 1x 直通\n");
        return true;
    }
    if (!acodec_) // M6：无有效音频解码器时不能解引用 acodec_
        return false;
    std::string err;
    const int out_rate = audio_.deviceRate() > 0 ? audio_.deviceRate() : audio_rate_;
    // R27：变速路径的输出采样率必须与设备的（=1x 路径 swr 的目标率）一致，
    // 否则切速瞬间设备率变了、时钟换算与缓冲语义全部对不上（爆音 + 进度跳变）
    // R46：loudnorm 开启时生成前置滤镜描述（插在 atempo 前——响度统计须按原始时间轴）
    std::string pre;
    if (loudnorm_.load())
        pre = "loudnorm=I=" + std::to_string(loudnormI_.load()) +
              ":TP=-1.5:LRA=11"; // TP 真峰值 -1.5dBTP 防 DAC 削波；LRA 响度范围 11LU 常规值
    // R46：均衡器——非 0 档时按 eqGains_ 生成 10 段 equalizer（peaking 滤镜，Q=1.4）。
    // 增益全 0 时跳过（省 CPU）；追加在 loudnorm 之后、atempo 之前
    if (eqPreset_.load() != 0) {
        for (int i = 0; i < 10; ++i) {
            const int g = eqGains_[i].load();
            if (g == 0) continue; // 全 0 的段不进图，省一个滤镜节点
            if (!pre.empty()) pre += ",";
            pre += "equalizer=f=" + std::to_string(kEqFreqs[i]) +
                   ":t=q:w=1.4:g=" + std::to_string(g);
        }
    }
    if (!tempo_.init(audio_rate_, out_rate, acodec_->ch_layout, acodec_->sample_fmt, speed,
                     audio_cfg_.resampler, clampPrecision(audio_cfg_.precision), &err, pre)) {
        fprintf(stderr, "[speed] atempo 建图失败: %s\n", err.c_str());
        return false;
    }
    audio_.setSpeed(speed); // AudioOutput 时钟换算：缓冲设备秒 × speed = 内容秒
    fprintf(stderr, "[speed] atempo 就绪: %.2fx（音调不变，输出 %d Hz）\n", speed, out_rate);
    return true;
}

// 第七轮 review：设备实际输出率变了（热切换换了台默认采样率不同的设备）→ swr 与 atempo 图必须按新率重建。
// 否则 swr 仍按旧率产出样本、设备按新率播放：音调与速度整体偏移（44.1k→48k 快 8.8%），
// clock() 每设备秒少算同样比例 → 视频持续落后并周期性丢帧。
// 必须在 audio_loop 里执行（重建要持 speed_mu_，GUI 线程抢锁会与 write 背压互等，见 H2）
void VideoPlayer::rebuild_audio_for_rate(int rate)
{
    std::lock_guard<std::mutex> lk(speed_mu_);
    std::string err;
    if (!build_swr(rate, &err)) {
        fprintf(stderr, "[audio] 设备率变更后重建 swr 失败: %s\n", err.c_str());
        return;
    }
    // 变速 / EQ / loudnorm 路径的图输出率也必须跟随新设备率
    if (tempo_.valid())
        apply_tempo_locked(audio_.speed());
    fprintf(stderr, "[audio] 设备率变更 → 已按 %d Hz 重建重采样器%s\n", rate,
            tempo_.valid() ? "与滤镜图" : "");
}

// R27：建重采样器。目标率取设备实际率（AudioOutput 回传），保证"重采样由我们做"，
// 用户配的 soxr/precision 才真正参与
bool VideoPlayer::build_swr(int out_rate, std::string* err)
{
    if (swr_) {
        swr_free(&swr_);
    }
    if (!acodec_ || audio_stream_ < 0)
        return false;
    if (out_rate <= 0)
        out_rate = audio_rate_;

    SwrContext* s = swr_alloc();
    if (!s) {
        if (err) *err = "swr_alloc 失败";
        return false;
    }
    av_opt_set_chlayout(s, "in_chlayout", &acodec_->ch_layout, 0);
    av_opt_set_chlayout(s, "out_chlayout", &acodec_->ch_layout, 0);
    av_opt_set_int(s, "in_sample_rate", audio_rate_, 0);
    av_opt_set_int(s, "out_sample_rate", out_rate, 0);
    av_opt_set_sample_fmt(s, "in_sample_fmt", acodec_->sample_fmt, 0);
    av_opt_set_sample_fmt(s, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);

    // 只在真的需要重采样时设 resampler/precision：同率时 libswresample 走直通分支，
    // 这两个选项**不参与运算**（实测输出与耗时完全一致，见 PITFALLS §8）。
    // 跳过而不是"设了也无害"——免得日志与设置页给人"soxr 已生效"的错觉
    const bool resample = needsResample(audio_rate_, out_rate);
    const Resampler rs = audio_cfg_.resampler;
    bool soxr_on = false;
    if (resample && rs == Resampler::Soxr) {
        if (av_opt_set(s, "resampler", "soxr", 0) < 0) {
            // FFmpeg 未编入 libsoxr 时明确报出来并退回 swr，而不是静默用默认
            fprintf(stderr, "[audio] soxr 不可用（本 FFmpeg 未编入 libsoxr），改用 swr\n");
        } else {
            const double p = clampPrecision(audio_cfg_.precision);
            av_opt_set_double(s, "precision", p, 0);
            soxr_on = true;
        }
    }
    if (swr_init(s) < 0) {
        swr_free(&s);
        if (err) *err = "swr_init 失败";
        return false;
    }
    swr_ = s;
    if (resample) {
        if (soxr_on)
            fprintf(stderr, "[audio] 重采样 %d -> %d Hz，重采样器 soxr(precision=%d)\n",
                    audio_rate_, out_rate, (int)clampPrecision(audio_cfg_.precision));
        else
            fprintf(stderr, "[audio] 重采样 %d -> %d Hz，重采样器 swr\n", audio_rate_, out_rate);
    } else {
        fprintf(stderr,
                "[audio] 同率直通 %d Hz（重采样器设置不参与：libswresample 直通分支会静默忽略）\n",
                out_rate);
    }
    return true;
}

// R27：EOF 取尾部。重采样时 libswresample 内部按滤波器长度缓存若干样本，
// 不调 swr_convert(…, nullptr, 0) 冲刷就会丢掉结尾一小段，时钟也会少算这一段
void VideoPlayer::flush_swr_tail_locked()
{
    if (!swr_ || audio_channels_ <= 0)
        return;
    const int cap = 4096;
    const int need = cap * audio_channels_ * 2;
    if (need > conv_buf_bytes_) {
        uint8_t* bigger = (uint8_t*)av_realloc(conv_buf_, (size_t)need);
        if (!bigger)
            return;
        conv_buf_ = bigger;
        conv_buf_bytes_ = need;
    }
    // guard 防"实现异常时死循环"；正常情况下第一次返回 0 就退出
    for (int guard = 0; guard < 64; ++guard) {
        uint8_t* p[1] = {conv_buf_};
        const int got = swr_convert(swr_, p, cap, nullptr, 0);
        if (got <= 0)
            break;
        audio_.write(conv_buf_, got * audio_channels_ * 2, -1.0);
    }
    const double c = audio_.clock();
    if (c > 0)
        position_sec_.store(c);
}

// R27：切换输出设备（不断播由 AudioOutput 保证：格式一致时保留环形缓冲）
bool VideoPlayer::switch_audio_device(const std::string& name, std::string* err)
{
    const int before = audio_.deviceRate();
    if (!audio_.switchDevice(name, err))
        return false;
    const int after = audio_.deviceRate();
    // 第七轮 review：设备实际率变了（如 44.1k 内置声卡 → 48k HDMI）→ swr/atempo 图仍是旧率。
    // AudioOutput 只清了缓冲（存量字节按新 bps 解释的问题解决了），但**增量样本**
    // 仍按旧率产出 → 音调/速度整体偏移且 clock() 同步漂移。重建请求投给 audio_loop
    if (after > 0 && after != before && swr_)
        swr_rate_req_.store(after);
    return true;
}

// ---- 倍速（M4）：切到/离开 atempo 变速链路 ----
// 0.25~4.0；越界由 AudioTempo 拆成多级 atempo 串联，音频采样率不变 → 音调不变。
// 视频不需要单独处理——音频主时钟按 speed 换算后，视频自动追帧/丢帧跟随
// 无音轨文件没有主时钟，倍速改由 video_speed_ 直接参与视频线程定时（R6）
bool VideoPlayer::set_playback_speed(float speed)
{
    if (speed <= 0.f)
        return false;
    speed = speed < 0.25f ? 0.25f : (speed > 4.f ? 4.f : speed);
    video_speed_.store(speed); // R6：无音轨文件的视频线程定时也跟随
    if (!is_open_ || audio_stream_ < 0) {
        // open 前请求（如 WP_SPEED 启动钩子）：先记住，open 成功后再应用
        pending_speed_ = speed;
        return true;
    }
    pending_speed_ = speed;
    // H2：不直接调 apply_tempo——那会从 UI 线程抢 speed_mu_，而暂停时该锁被
    // 阻塞在 audio_.write() 背压上的音频线程长期持有 → GUI 死锁。改为投递请求，
    // 由 audio_loop 循环头消费（暂停时自然延到恢复播放后生效，符合直觉）
    speed_req_.store(speed);
    return true;
}

// ---- R46：loudnorm 开关/目标响度 ----
// 只改 atomics + 投递重建请求；audio_loop 循环头消费（同 set_speed 的防死锁模式）。
// 未播放时请求挂到下次 apply_tempo/open——开关状态本身即时生效
void VideoPlayer::setLoudnorm(bool on)
{
    if (loudnorm_.exchange(on) == on)
        return;
    ln_req_.store(true);
}

void VideoPlayer::setLoudnormI(int i)
{
    i = std::clamp(i, -30, 0);
    if (loudnormI_.exchange(i) == i)
        return;
    if (loudnorm_.load()) // 关着时只记值，开的时候自然用新目标
        ln_req_.store(true);
}

// ---- R46：均衡器 setter ----
void VideoPlayer::setEqPreset(int p)
{
    p = std::clamp(p, 0, 4);
    if (eqPreset_.exchange(p) == p)
        return;
    // 预置切换：把曲线写入 eqGains_（自定义档不动用户数据）
    const int* src = p == 1 ? kEqVocal : p == 2 ? kEqMusic : p == 3 ? kEqMovie : nullptr;
    if (src)
        for (int i = 0; i < 10; ++i)
            eqGains_[i].store(src[i]);
    eq_req_.store(true);
}

void VideoPlayer::setEqBand(int i, int db)
{
    if (i < 0 || i >= 10)
        return;
    if (eqGains_[i].exchange(std::clamp(db, -12, 12)) == db)
        return;
    eqPreset_.store(4); // 手动改某段 → 进入自定义档
    eq_req_.store(true);
}

int VideoPlayer::eqBand(int i) const
{
    return (i >= 0 && i < 10) ? eqGains_[i].load() : 0;
}

// ---- seek：UI/任意线程只投递请求，真正执行在 demux 线程 ----
// avformat_seek_file / av_read_frame 共用同一个 FormatContext，
// 绝不允许跨线程并发调用（这正是旧实现在跳转后位置不对的根因）
bool VideoPlayer::seek(double sec)
{
    if (!is_open_)
        return false;
    if (sec < 0) sec = 0;
    const double dur = duration_sec_.load();
    if (dur > 0 && sec > dur)
        sec = dur;
    // R8 注：EOF 后三线程已退出、demux_done_ 置位，此后 seek 请求无人消费。
    // 管线重启由上层（PlayerController::seek）用"重开文件"方案处理——
    // 复用经过验证的 open 管线，避免线程对象重启的 join/竞态深水区
    // H1：暂停时两个解码线程挂在 pause_cv_ 不再 pop，demux 会把队列填满并永久阻塞在 push。
    // 主动 flush 会 bump 世代号唤醒生产者丢弃旧包、回到循环头消费 seek_req_，否则 seek 静默失效
    vq_.flush();
    aq_.flush();
    // R92：先登记目标再立中断标志——读包线程被 AVERROR_EXIT 唤醒后会先回循环头
    // 消费 seek_req_；顺序反了会有一个"标志已清、请求还没到"的窗口，白等下一轮
    seek_req_.store(sec);
    // 第七轮 review 挂账：原来 io_interrupt 只看 io_abort_，网络卡顿/慢盘时 av_read_frame
    // 最长阻塞 rw_timeout（15s），拖动在此期间完全无响应。这里置 io_wake_ 让阻塞
    // 立即返回 AVERROR_EXIT；读包循环识别为"自己人要 seek"而不是断流
    io_wake_.store(true);
    return true;
}

// demux 线程内执行：此刻没有别的线程在读包
void VideoPlayer::do_seek(double sec)
{
    io_wake_.store(false); // 本次请求已被消费；清掉打断标志，避免下一轮读包立刻误退
    // 1) 停止音频出料，清掉所有在途数据（队列里的旧 packet + 音频缓冲旧样本）
    const double prev_pos = position_sec_.load(); // 失败回跳前的位置，seek 失败时恢复
    audio_.setPaused(true);
    vq_.flush();
    aq_.flush();
    audio_.clear(sec);
    // 2) 容器定位：目标时刻之前最近的关键帧（seek 前必须先清队列，
    //    否则旧 packet 会先于新位置的数据到达解码线程）
    //    max_ts 必须给 target（0 会把允许范围锁死在 ts<=0，seek 必然失败）
    // R92：avformat_seek_file 的 -1 通道是 0 基时间轴（内部加容器起点）。
    // 对外 API 已经归零到文件内时间，这里**不能**再补 start_time_——
    // 实测补了会把 4.0s 的拖动送到容器 6.88s（越过 6s 片尾，seek 直接失败）
    const int64_t target = (int64_t)(sec * AV_TIME_BASE);
    if (avformat_seek_file(fmt_, -1, INT64_MIN, target, target, 0) < 0) {
        fprintf(stderr, "[seek] avformat_seek_file 失败 -> %.1fs，回跳原位置\n", sec);
        // 队列/时钟已被清空：容器回跳到旧位置附近，否则从未知处继续读包，
        // 画面与 UI 显示的 position 分叉；再失败则退回时钟恢复，不留负料
        if (avformat_seek_file(fmt_, -1, INT64_MIN,
                               (int64_t)(prev_pos * AV_TIME_BASE),
                               (int64_t)(prev_pos * AV_TIME_BASE), 0) >= 0)
            position_sec_.store(prev_pos);
        else
            position_sec_.store(audio_.clock() > 0 ? audio_.clock() : prev_pos);
        vflush_req_.store(true); // 解码器已喂过旧包，参考帧链必须重置
        if (acodec_)
            aflush_req_.store(true);
        audio_.setPaused(paused_.load());
        return;
    }
    // 3) 解码器冲刷：请求标志由各自解码线程执行——
    //    flush 跨线程直接调会与该线程的 send/receive 并发（R11 断言根因）
    vflush_req_.store(true);
    if (acodec_)
        aflush_req_.store(true);
    if (subcodec_)
        avcodec_flush_buffers(subcodec_);
    // H5r5：二次 clear——首次 clear 会唤醒背压中的旧音频写，它把时钟基准
    // 覆写回旧 pts（前跳后画面冻结的根因之一）；再清一次吸收该污染窗口，
    // 残余由 video_loop 的分片等待（20ms 重读时钟）兜底
    audio_.clear(sec);
    position_sec_.store(sec);
    audio_.setPaused(paused_.load());
    fprintf(stderr, "[seek] -> %.1fs 完成\n", sec);
}

// ---- 内挂字幕解码（R4，demux 线程独占）----
// 字幕解码不走 send_packet/receive_frame：avcodec_decode_subtitle2 是字幕类
// 解码器现行的唯一入口（官方 examples 同款）。AVSubtitle 的时间是相对包 pts
// 的毫秒偏移（end_display < 0 表示"跟随到下一条字幕"）
void VideoPlayer::decodeSubtitle(AVPacket* pkt)
{
    const AVStream* st = fmt_->streams[sub_stream_];
    AVSubtitle sub;
    int got = 0;
    const int dret = avcodec_decode_subtitle2(subcodec_, &sub, &got, pkt);
    // 逐条字幕的诊断输出会拖慢 demux 线程（它同时在给两个解码队列供料），
    // 一部电影上千条字幕 = 上万行日志。改为只报异常（解码失败/空文本）
    if (dret < 0) {
        fprintf(stderr, "[subtitle] decode 失败 ret=%d size=%d\n", dret, pkt->size);
        av_packet_unref(pkt);
        return;
    }
    if (!got) {
        av_packet_unref(pkt);
        return;
    }
    if (pkt->pts != AV_NOPTS_VALUE && sub.num_rects > 0) {
        // R92：字幕 PTS 与音视频同轴，同样减去容器起点（.ts 内挂字幕否则整体晚 1.4s）
        const double pts = av_q2d(st->time_base) * pkt->pts - start_time_sec_.load();
        const double start = pts + sub.start_display_time / 1000.0;
        // mkv 的 srt 包时长在 BlockDuration（pkt->duration），decoder 不知道时长
        double end = pts + sub.end_display_time / 1000.0;
        if (sub.end_display_time <= 0 && pkt->duration > 0)
            end = pts + av_q2d(st->time_base) * pkt->duration;
        std::string text;
        for (unsigned i = 0; i < sub.num_rects && text.empty(); ++i) {
            const AVSubtitleRect* r = sub.rects[i];
            // subrip 解码器输出 ASS 格式（rect->ass），text 型才是 r->text
            if (r->type == SUBTITLE_TEXT && r->text)
                text = r->text;
            else if (r->ass)
                text = cleanupAssText(assEventText(r->ass)); // 先按 Dialogue 结构取 Text 字段，再剥样式指令
        }
        if (!text.empty() && sub_cb_) {
            sub_cb_(start, end, text);
        } else if (!text.empty()) {
            fprintf(stderr, "[subtitle] 解出文本但无回调（字幕流 %d）\n", sub_stream_);
        }
    }
    avsubtitle_free(&sub);
    av_packet_unref(pkt);
}

// ---- 轨道列表（R4 换轨 UI）----
std::vector<VideoPlayer::TrackInfo> VideoPlayer::audioTracks() const
{
    std::vector<TrackInfo> out;
    if (!fmt_) return out; // 未打开时 QML 绑定也会来求值
    for (unsigned i = 0; i < fmt_->nb_streams; ++i) {
        if (fmt_->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO)
            continue;
        const AVDictionaryEntry* lang = av_dict_get(fmt_->streams[i]->metadata, "language", nullptr, 0);
        out.push_back({(int)i, avcodec_get_name(fmt_->streams[i]->codecpar->codec_id),
                       lang ? lang->value : ""});
    }
    return out;
}

std::vector<VideoPlayer::TrackInfo> VideoPlayer::subtitleTracks() const
{
    std::vector<TrackInfo> out;
    if (!fmt_) return out;
    for (unsigned i = 0; i < fmt_->nb_streams; ++i) {
        if (fmt_->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE)
            continue;
        const AVDictionaryEntry* lang = av_dict_get(fmt_->streams[i]->metadata, "language", nullptr, 0);
        out.push_back({(int)i, avcodec_get_name(fmt_->streams[i]->codecpar->codec_id),
                       lang ? lang->value : ""});
    }
    return out;
}

// R37：章节列表——fmt_->chapters（mp4/mkv 常见；无章节返回空）。
// TrackInfo 字段挪用：index=章号（0 起），lang=标题，codec 名字段放起始秒字符串
std::vector<VideoPlayer::TrackInfo> VideoPlayer::chapters() const
{
    std::vector<TrackInfo> out;
    if (!fmt_)
        return out;
    for (unsigned i = 0; i < fmt_->nb_chapters; ++i) {
        const AVChapter* ch = fmt_->chapters[i];
        const AVDictionaryEntry* title = av_dict_get(ch->metadata, "title", nullptr, 0);
        // R92：章节时间同样归零到文件内时间（QML 直接用这个秒数 seek）
        const double start = ch->start * av_q2d(ch->time_base) - start_time_sec_.load();
        TrackInfo t;
        t.index = (int)i;
        t.codec = std::to_string((int)(std::max(0.0, start) + 0.5)); // 整秒字符串，QML 侧跳转用
        // 兜底标题用 snprintf 而非 QString：core 层约定不含任何 Qt 头
        // （历史上这里用 QString，靠 player-app 的 /FI 强制包含才编过，
        //   一旦链进不链 Qt 的目标（如 wp-core-tests）就断）
        char fallback[32];
        snprintf(fallback, sizeof(fallback), "第 %u 章", i + 1);
        t.lang = title ? title->value : std::string(fallback);
        out.push_back(std::move(t));
    }
    return out;
}

void VideoPlayer::close()
{
    is_live_ = false; // R34：换片重置直播态
    loop_a_.store(-1.0); // R37：换片重置 A-B 循环
    loop_b_.store(-1.0);
    start_time_sec_.store(0.0); // R92：换片重置容器起点（否则下一部无偏移片源会整体提前）
    if (sws_) { sws_freeContext(sws_); sws_ = nullptr; }
    if (vframe_) { av_frame_free(&vframe_); }
    if (rgb_frame_) { av_frame_free(&rgb_frame_); }
    if (rgb_buf_) { av_free(rgb_buf_); rgb_buf_ = nullptr; }
    if (vcodec_) { avcodec_free_context(&vcodec_); }
    if (acodec_) { avcodec_free_context(&acodec_); }
    if (subcodec_) { avcodec_free_context(&subcodec_); }
    sub_stream_ = -1;
    if (aframe_) { av_frame_free(&aframe_); }
    if (swr_) { swr_free(&swr_); }
    tempo_.destroy();
    if (conv_buf_) { av_free(conv_buf_); conv_buf_ = nullptr; }
    if (hw_sws_) { sws_freeContext(hw_sws_); hw_sws_ = nullptr; }
    if (yuv_sws_ && yuv_sws_ != (SwsContext*)-1) { sws_freeContext(yuv_sws_); }
    yuv_sws_ = nullptr; // 含哨兵，换片后重置
    if (yuv_norm_frame_) { av_frame_free(&yuv_norm_frame_); }
    if (hw_sw_frame_) { av_frame_free(&hw_sw_frame_); }
    if (hw_yuv_frame_) { av_frame_free(&hw_yuv_frame_); }
    if (hw_device_ctx_) { av_buffer_unref(&hw_device_ctx_); }
    hw_pix_fmt_ = AV_PIX_FMT_NONE;
    audio_.close();
    vq_.reset();
    aq_.reset();
    if (fmt_) { avformat_close_input(&fmt_); }
    video_stream_ = audio_stream_ = -1;
    width_.store(0);
    height_.store(0);
    duration_sec_.store(0.0);
    position_sec_.store(0.0);
    io_wake_.store(false);
    is_open_.store(false);
}

} // namespace core
