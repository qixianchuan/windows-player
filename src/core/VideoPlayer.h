// VideoPlayer.h — 播放内核（M3）：读包线程 + 视频/音频双解码线程 + 有界队列
// 音频主时钟同步：视频帧按 pts 对照 audio clock，超前等待、落后丢帧
// 纯 C++/FFmpeg，不含任何 Qt 头；UI 层通过回调拿 RGB 帧
#pragma once

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm> // 第八轮 review：set_audio_delay 用了 std::clamp，本头必须自带（否则单独 include 它的 TU 编不过）
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "AudioConfig.h"
#include "AudioOutput.h"
#include "AudioTempo.h"
#include "PacketQueue.h"

namespace core {

class VideoPlayer {
public:
    // rgb: RGB24 连续缓冲（stride = width*3），pts 单位秒。回调在视频解码线程触发
    using FrameCallback = std::function<void(const uint8_t* rgb, int width, int height, double pts)>;
    // R5：YUV420P 三平面直出（跳过 swscale），挂了即优先走此路径（仅 420P 系）
    using YuvCallback = std::function<void(const uint8_t* const yuv[3], const int stride[3],
                                           int width, int height, double pts)>;
    // 注意：EOF 回调在音频解码线程上触发，实现方不得在回调里同步调用
    // stop()/open()——那会 join 当前线程自己（std::system_error）；应投递到宿主线程
    using EofCallback = std::function<void()>;
    // 内挂字幕（R4）：demux 线程解码出一条字幕（显示窗口秒 + UTF-8 文本）
    using SubtitleCallback = std::function<void(double start, double end, const std::string& text)>;

    // 轨道信息（R4 换轨 UI 用）
    struct TrackInfo {
        int index = -1;          // 流号
        std::string codec;       // 编码名
        std::string lang;        // language metadata（可能为空）
    };

    VideoPlayer() = default;
    ~VideoPlayer() { stop(); }

    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    // audioPref/subPref：指定流号（-1 = 自动选择）；换轨用"记录位置后重开"实现。
    // R8：subPref 取 kSubtitleOff（-2）表示"用户明确关闭内挂字幕"——不能复用 -1，
    // 因为 av_find_best_stream 的 wanted_stream_nb=-1 语义是"自动挑最佳"，会照样选中字幕。
    bool open(const std::string& path, std::string* err = nullptr,
              int audioPref = -1, int subPref = -1);
    // R8：关闭内挂字幕的 subPref 哨兵值（区别于 -1 的"自动"）
    static constexpr int kSubtitleOff = -2;
    bool start();
    void setPaused(bool paused);
    void stop();
    // 跳转到目标秒（M4）：seek 文件 + flush 解码器 + 清空队列/缓冲
    bool seek(double sec);

    bool is_open() const { return is_open_.load(); }
    bool is_paused() const { return paused_; }
    // R8：播放是否已自然结束（解码线程已退出；此后 seek 需重开文件）
    bool finished() const { return demux_done_.load(); }
    // R92：打开世代号——每次 open() 自增。EOF 回调排队到 GUI 后若用户已经
    // seek/换片，桥接层用这个号丢弃过期通知（第七轮 review 挂账：EOF 与 seek 重开竞态）
    uint64_t openGeneration() const { return generation_.load(); }
    double duration() const { return duration_sec_.load(); }
    // R34：直播流（HLS live 等）——无时长且输入不可 seek；UI 据此禁拖动，EOF 不触发连播
    bool isLive() const { return is_live_; }
    // 读流错误（非 EOF）后置位：上层据此区分“网络抖动断流”与“播完”
    bool isIoError() const { return io_error_.load(); }
    // R37：A-B 循环——setLoopAB(a,b)（b<=a 清除）；音频时钟越过 B 回跳 A
    void setLoopAB(double a, double b) { loop_a_.store(a); loop_b_.store(b); }
    double loopA() const { return loop_a_.load(); }
    double loopB() const { return loop_b_.load(); }
    // R46：loudnorm 开关/目标响度——audio_loop 循环头消费重建请求（同 set_speed 的
    // 异步模式：UI 线程绝不抢 speed_mu_，暂停时延到恢复播放生效）
    void setLoudnorm(bool on);
    void setLoudnormI(int i);
    bool loudnorm() const { return loudnorm_.load(); }
    int loudnormI() const { return loudnormI_.load(); }
    // R46：均衡器——0=关 1=人声 2=音乐 3=电影 4=自定义
    void setEqPreset(int p);
    void setEqBand(int i, int db);
    int eqPreset() const { return eqPreset_.load(); }
    int eqBand(int i) const;
    // R34：容器级总码率（bit_rate；本地封装常为 0，网络流/MP4/MKV 多有标注）
    int64_t streamBitRate() const { return fmt_ ? fmt_->bit_rate : 0; }
    double position() const { return position_sec_.load(); }
    int width() const { return width_.load(); }
    int height() const { return height_.load(); }
    double fps() const { return fps_.load(); }
    // M3 诊断：音频主时钟与供料统计
    double audio_clock() const { return audio_.clock(); }
    // R69：频谱带透传（QML 经 controller 轮询；n 越界返回 0）
    float spectrum_band(int n) const { return audio_.spectrumBand(n); }
    static constexpr int kSpectrumBands = AudioOutput::kSpectrumBands;
    // M4：软件音量
    void set_audio_volume(float v) { audio_.setVolume(v); }
    float audio_volume() const { return audio_.volume(); }
    // R18：硬解开关（open 前设置生效）
    void set_hw_decode(bool on) { hw_decode_ = on; }
    bool hw_decode() const { return hw_decode_; }
    // R6：暂停态逐帧（前进一步；后退用 seek 回上一帧实现）
    bool stepForward();
    // R6：截图帧回调注册（暂停态也能出帧）——复用 FrameCallback，无需新接口
    // M4：倍速（atempo 变速不变调；视频经音频主时钟自动跟随）
    bool set_playback_speed(float speed);
    uint64_t audio_underruns() const { return audio_.underruns(); }
    uint64_t video_dropped() const { return video_dropped_.load(); }
    // R20：性能面板数据源
    double decode_ms() const { return decode_ms_.load(); }   // 单帧解码+转换滚动均值
    double real_fps() const { return fps_real_.load(); }     // 实测渲染帧率
    size_t vq_size() const { return vq_.size(); }
    size_t aq_size() const { return aq_.size(); }
    double audio_buffered() const { return audio_.buffered(); }
    int audio_sample_rate() const { return audio_rate_; }
    int audio_channels() const { return audio_channels_; }
    // R27：设备实际输出采样率（= swr 的目标率；设备未开返回 0）
    int audio_out_rate() const { return audio_.deviceRate(); }

    // ---- R27：音频输出设备与重采样配置 ----
    // 配置在 open() 前设置生效；设备切换可随时生效（不断播）
    void set_audio_config(const AudioConfig& cfg) { audio_cfg_ = cfg; }
    const AudioConfig& audio_config() const { return audio_cfg_; }
    static std::vector<std::string> list_audio_devices() { return AudioOutput::listDevices(); }
    std::string current_audio_device() const { return audio_.deviceName(); }
    bool switch_audio_device(const std::string& name, std::string* err = nullptr);
    double last_audio_switch_ms() const { return audio_.lastSwitchMs(); }
    // R27：切换时的静音窗口（毫秒）。验收看的这个数，不是总耗时
    double last_audio_silence_ms() const { return audio_.lastSilenceMs(); }
    // 轮询设备热插拔事件；返回值是 AudioOutput::kDevicesChanged/kCurrentRemoved 的位组合
    unsigned pump_audio_device_events() { return audio_.pumpDeviceEvents(); }
    // 当前链路是否真的在做重采样。为 false 时重采样器设置不参与（直通），
    // 设置页据此提示用户，避免把"配了没生效"当成 bug
    bool audio_resampling_active() const
    {
        return needsResample(audio_rate_, audio_.deviceRate());
    }

    void set_frame_callback(FrameCallback cb) { frame_cb_ = std::move(cb); }
    void set_eof_callback(EofCallback cb) { eof_cb_ = std::move(cb); }
    void set_subtitle_callback(SubtitleCallback cb) { sub_cb_ = std::move(cb); }
    void set_yuv_callback(YuvCallback cb) { yuv_cb_ = std::move(cb); }

    // R4：轨道列表与当前选择（QML 换轨菜单数据源）
    std::vector<TrackInfo> audioTracks() const;
    std::vector<TrackInfo> subtitleTracks() const;
    // R37：章节列表（index=章号 0 起，lang=标题，codec 名字段挪作起始秒的字符串）
    std::vector<TrackInfo> chapters() const;
    int audioStream() const { return audio_stream_; }
    int subtitleStream() const { return sub_stream_; }
    // R28：视频传递函数（0=SDR，1=PQ，2=HLG）——open 时从 color_trc 判定，渲染端选 tone mapping
    int hdrMode() const { return hdr_mode_; }
    // R54：HDR 白点（nits，0=未知）——MaxCLL 优先、mastering max_luminance 兜底，tonemap 用
    int maxLum() const { return max_lum_; }
    // 色彩矩阵（0=流未标注，由渲染层按分辨率兜底；709 / 601）——YUV→RGB 用。
    // 此前渲染层一律按帧高猜，>=720p 当 709。这会在两类真实内容上偏色：
    // 高分辨率的 601 片子（老 DVD / 录屏）与低分辨率的 709 片子（网络短视频）。
    int colorMatrix() const { return matrix_; }
    // 色域范围（false=limited 16-235，true=full 0-255）——着色器展开用
    bool fullRange() const { return full_range_; }
    // R58：音轨延迟（秒）——音画不同步补偿，正=音频推迟；实时生效（atomic）
    void set_audio_delay(double d) { audio_delay_.store(std::clamp(d, -5.0, 5.0)); }
    double audio_delay() const { return audio_delay_.load(); }
    // R48：信息面板——codec 名/像素格式（acodec_ 的 sample_fmt 在 audioTracks 里已有线索，
    // 但信息面板要的是"当前流参数"而非轨道列表，直接暴露这两个只读查询）
    std::string videoCodecName() const
    {
        return vcodec_ ? avcodec_get_name(vcodec_->codec_id) : std::string();
    }
    std::string videoPixFmtName() const
    {
        return vcodec_ ? av_get_pix_fmt_name(vcodec_->pix_fmt) : std::string();
    }
    std::string audioCodecName() const
    {
        return acodec_ ? avcodec_get_name(acodec_->codec_id) : std::string();
    }

private:
    void demux_loop();      // 读包线程：av_read_frame → 分发到两个 packet 队列
    void do_seek(double sec); // 在 demux 线程内执行 seek（FormatContext 只允许该线程碰）
    void decodeSubtitle(AVPacket* pkt); // R4：demux 线程内解码内挂字幕（decode_subtitle2）
    bool apply_tempo(float speed); // 建/销毁 atempo 滤镜链（持 speed_mu_）；1x 时销毁回 swr 直通
    // 第七轮 review：apply_tempo 的"不取锁"版本（调用方已持 speed_mu_，用于设备率变更后的重建）
    bool apply_tempo_locked(float speed);
    // 第七轮 review：设备实际输出率变化后，按新率重建 swr 与 atempo 图（在 audio_loop 内调用）
    void rebuild_audio_for_rate(int rate);
    // 第七轮 review：EOF 通知的唯一出口（eof_fired_ 防重）。有音轨时须先等环形缓冲播空再调，
    // 无音轨时没有 audio_loop 可依赖，由 video_loop 直接调（否则连播/循环/关机全失效）
    void notifyEofOnce(const char* why);
    // 第七轮 review：A-B 循环回跳门卫。原先只在 handle_audio_frame 里判断，
    // 而无音轨文件根本不走那条路径 → A-B 循环静默失效
    void maybeLoopBack();
    // R12：冲刷 atempo 内部缓冲到 AudioOutput（EOF/切速前调用，需持 speed_mu_；
    // push(nullptr) 后滤镜图进入 EOF 态不可复用，调用方随后必须 destroy）
    void drain_tempo_locked();
    // R27：按 out_rate 建/重建重采样器（open 内调用）。needsResample 为真时才设置
    // resampler/precision —— 同率直通时设了也不参与，不如显式跳过并在日志说明
    bool build_swr(int out_rate, std::string* err);
    // R27：EOF 时把 swr 内部延迟的尾部样本取出来（重采样时按滤波器长度缓存，
    // 不 flush 会丢掉结尾一小段并让时钟少算）。需持 speed_mu_
    void flush_swr_tail_locked();
    void video_loop();      // 视频解码线程：解码 → sws → 按音频时钟同步上屏
    void rebuild_video_buffers(); // 帧尺寸变化时重建 RGB 缓冲/缩放链（防 sws 越界写）
    void audio_loop();      // 音频解码线程：解码 → swr/atempo → AudioOutput
    void handle_audio_frame(AVFrame* aframe); // swr + write（audio_loop 内调用）
    void close();

    AVFormatContext* fmt_ = nullptr;
    AVCodecContext* vcodec_ = nullptr;
    AVCodecContext* acodec_ = nullptr;
    AVCodecContext* subcodec_ = nullptr; // 字幕解码器（R4，demux 线程独占）

    // R7 硬解（D3D11VA）：解码在 GPU，帧下载回系统内存（NV12/P010…）→ sws 归一化为 YUV420P
    AVBufferRef* hw_device_ctx_ = nullptr;
    AVPixelFormat hw_pix_fmt_ = AV_PIX_FMT_NONE;
    bool hw_decode_ = true; // R18：默认自动尝试硬解
    AVFrame* hw_sw_frame_ = nullptr;   // 下载目标（格式取 hw_frames_ctx->sw_format）
    // 第七轮 review：下载目标/解交错链的源格式。不能写死 NV12——D3D11VA 的 sw_format 随位深变化
    //（8bit=NV12、10bit=P010），写死会让 10bit 硬解每帧传输失败（黑屏）或按错误尺寸写
    AVPixelFormat hw_sw_fmt_ = AV_PIX_FMT_NONE;
    SwsContext* hw_sws_ = nullptr;     // sw_format → YUV420P（UV 解交错 + 降位深，开销很小）
    SwsContext* yuv_sws_ = nullptr;    // 高位深/422/444 源 → YUV420P 归一化（R28，10bit 等）
    AVFrame* yuv_norm_frame_ = nullptr; // 归一化输出（复用给 YUV 回调）
    AVFrame* hw_yuv_frame_ = nullptr;  // 解交错输出（复用给 YUV 回调）
    static enum AVPixelFormat get_hw_format(AVCodecContext* ctx, const enum AVPixelFormat* fmts);
    // H3：AVIO 中断回调——stop() 置 io_abort_ 后打断阻塞中的 av_read_frame/open（网络断流不冻结 GUI）
    static int io_interrupt(void* opaque);
    SwsContext* sws_ = nullptr;
    SwrContext* swr_ = nullptr; // 1x 直通的格式转换 + 重采样（目标率 = 设备实际率）
    AudioTempo tempo_;          // M4：atempo 变速不变调（speed≠1 时启用）
    // 第七轮 review：设备率变更请求（0 = 无）。由 switch_audio_device 在 GUI 线程投递、
    // audio_loop 循环头消费——重建 swr 需持 speed_mu_，在 GUI 线程抢锁会与 write 背压死锁
    std::atomic<int> swr_rate_req_{0};
    int video_stream_ = -1;
    int audio_stream_ = -1;
    int sub_stream_ = -1;      // 内挂字幕流（R4，可选）
    int hdr_mode_ = 0;         // R28：0=SDR 1=PQ(HDR10) 2=HLG（open 时从 color_trc 判定）
    int max_lum_ = 0;          // R54：HDR 白点 nits（0=未知）——MaxCLL 优先，mastering 兜底
  int matrix_ = 0;          // YUV→RGB 色彩矩阵：0=未标注（渲染层按分辨率兜底）/ 709 / 601
  bool full_range_ = false; // true=full range(0-255)；false=limited(16-235，8bit 消费内容事实标准)
    std::atomic<double> audio_delay_{0.0}; // R58：音轨延迟（秒，>0=音频推迟=画面等它）——只影响同步比较，不改 position
    bool is_live_ = false;     // R34：直播流（无时长且输入不可 seek）
    std::atomic<double> loop_a_{-1.0}, loop_b_{-1.0}; // R37/R10：A-B 循环区间（秒；跨线程读写，原子）
    // R46：响度归一化（loudnorm；开/关 + 目标响度 LUFS，-30~0）
    std::atomic<bool> loudnorm_{false};
    std::atomic<int> loudnormI_{-16}; // EBU R128 常见目标：-16（流媒体）/ -23（广播）
    std::atomic<bool> ln_req_{false}; // 开关/目标变更 → audio_loop 循环头重建滤镜图
    // R46：均衡器——0=关 1=人声 2=音乐 3=电影 4=自定义；自定义 10 段增益（dB，-12~+12）
    std::atomic<int> eqPreset_{0};
    std::atomic<int> eqGains_[10] = {}; // {} 值初始化：atomic<int> 全部置 0（C++17 起合法）
    std::atomic<bool> eq_req_{false};
    // R92：这些字段 GUI 读、解码/读包线程写。原为裸 int/double（第六轮 review 挂账"形式竞争"），
    // 分辨率切换时 GUI 可能读到半新值（宽新高低 → 控件按错误宽高比布局）。
    std::atomic<int> width_{0}, height_{0};
    std::atomic<double> fps_{25.0};
    std::atomic<double> duration_sec_{0.0};
    // R92：容器起点（秒）。.ts/MPEG-PS 等 start_time>0 的片源，所有 PTS 都带这个偏移；
    // 对外一律用"文件内时间"（= 原始 pts - start_time_），否则进度/时长/字幕/拖动整体偏移
    std::atomic<double> start_time_sec_{0.0};

    AVFrame* vframe_ = nullptr;
    AVFrame* rgb_frame_ = nullptr;
    AVFrame* aframe_ = nullptr;
    uint8_t* rgb_buf_ = nullptr;
    uint8_t* conv_buf_ = nullptr;
    int conv_buf_bytes_ = 0;

    int audio_rate_ = 0;
    int audio_channels_ = 0;
    AudioConfig audio_cfg_;      // R27：设备/输出采样率/重采样器（open 前设置）
    float pending_speed_ = 1.0f; // open 前请求的倍速，open 成功后应用
    std::mutex speed_mu_; // swr_ 重建与 audio_loop 使用之间的互斥
    AudioOutput audio_;

    // M3 线程模型：1 读包 + 2 解码，packet 队列有界形成背压
    PacketQueue vq_{256};
    PacketQueue aq_{256};
    std::thread demux_th_, video_th_, audio_th_;
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> demux_done_{false}; // R8：demux 线程 EOF 退出后置位；上层 seek 时据此重开文件
    std::atomic<bool> step_req_{false};  // R6：暂停态单步请求（消费一帧后重新挂起）
    std::atomic<double> video_speed_{1.0}; // R6：无音轨文件的倍速因子（有音轨时主时钟自动跟随）
    std::atomic<double> position_sec_{0.0};
    std::atomic<uint64_t> video_dropped_{0};
    std::atomic<double> decode_ms_{0}; // 滚动均值（指数平滑）
    std::atomic<double> fps_real_{0};
    std::atomic<double> seek_req_{-1.0}; // >=0 表示 seek 请求（目标秒），demux 线程消费
    // H2：倍速异步请求——UI 线程不再抢 handle_audio_frame 持着的 speed_mu_（暂停时该锁被
    // 阻塞在 write 背压上长期持有，同步抢锁会死锁 GUI）。>0 表待应用，audio_loop 循环头消费
    std::atomic<float> speed_req_{0.f};
    // H3：IO 中断标志，open() 起始置 false、stop() 起始置 true，供 interrupt_callback 读取
    std::atomic<bool> io_abort_{false};
    // R92：seek 打断标志——seek() 置位后，阻塞在 av_read_frame 的读包线程会收到
    // AVERROR_EXIT；读包循环识别"这是自己人要 seek"而非断流，回循环头消费请求。
    // 没有它，网络卡顿/慢盘时拖动最长要等 rw_timeout（15s）才生效（第七轮 review 挂账 P3）
    std::atomic<bool> io_wake_{false};
    // 读流错误（非 EOF）标志：demux 重试耗尽后置位，连播前上层可查，避免网络抖动误跳下一集
    std::atomic<bool> io_error_{false};
    // R11：flush 请求——FFmpeg 契约要求同一 AVCodecContext 的所有操作（含
    // avcodec_flush_buffers）单线程串行，故 demux 线程只置请求，由拥有
    // 该 codec 的解码线程自己执行（实测跨线程 flush 会损坏帧线程池锁）
    std::atomic<bool> vflush_req_{false};
    std::atomic<bool> aflush_req_{false};
    // EOF 只通知一次（audio_loop 尾部的缓冲播空等待期间可能被重复检查）；
    // 复用同一实例换片时必须在 open() 里重新武装，否则第二集之后再也不会触发连播
    std::atomic<bool> eof_fired_{false};
    // R92：打开世代号（每次 open 自增）。EOF 回调把当前号一起排队，GUI 执行前
    // 比对；用户已 seek/换片则丢弃（第七轮 review 挂账：EOF 排队与 seek 重开竞态）
    std::atomic<uint64_t> generation_{0};
    std::mutex pause_mu_;
    std::condition_variable pause_cv_;

    FrameCallback frame_cb_;
    EofCallback eof_cb_;
    SubtitleCallback sub_cb_;
    YuvCallback yuv_cb_;
    std::atomic<bool> is_open_{false};
};

} // namespace core
