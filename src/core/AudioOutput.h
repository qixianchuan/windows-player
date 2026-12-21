// AudioOutput.h — SDL2 音频输出（M2 建立，M3 增加音频主时钟）
// 解码线程 write() 进环形缓冲，SDL 回调线程拉取喂卡；S16SYS 交错格式
// M3：write 附带 pts 起点后可估算当前播放时刻 clock()（= 末尾pts - 未播时长）
// R27：输出设备可选/可热切换（切换不断播）；采样率由调用方按配置决定
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "AudioConfig.h" // R27/R90：DeviceSpecCheck / AudioConfig

namespace core {

class AudioOutput {
public:
    AudioOutput() = default;
    ~AudioOutput() { close(); }

    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // R27：枚举输出设备名（不含"系统默认"——那是空字符串的语义）。
    // 未初始化过音频子系统时会临时初始化；SDL 的 dummy 驱动下返回空列表属正常
    static std::vector<std::string> listDevices();

    // 打开设备。输出格式固定 S16 交错。
    // R27 起 freq 是**输出采样率**（由调用方按 AudioConfig 算好，可与源采样率不同——
    // 重采样由 FFmpeg swr 负责，因为 SDL 的内部转换器不可配质量）。
    // device 为空 = 系统默认设备
    bool open(int freq, int channels, std::string* err = nullptr,
              const std::string& device = std::string());
    void close();
    void setPaused(bool paused);

    // 停机前调用：唤醒卡在 write() 背压上的解码线程使其立即返回。
    // 暂停时 SDL 回调不再消费、缓冲恒满，write() 会冻结在 space_cv_ 上；
    // 若不在 join 前唤醒它，VideoPlayer::stop() 会永久卡死。open() 会复位此标记
    void requestAbort();

    // 阻塞式写入（缓冲满则等待空间，停止时被唤醒后返回）。
    // pts_start：这批样本第一颗的 pts（秒）；<0 表示未知，时钟按追加时长推进
    void write(const uint8_t* data, int bytes, double pts_start = -1.0);

    // 音频主时钟：估算当前实际播放到的时刻（秒）；设备未开返回 -1
    double clock() const;
    // R92：设备在途延迟估算（秒）。clock() 在播放时已扣掉它；UI/诊断可单独显示
    double outputLatency() const
    {
        return device_rate_ > 0 ? (double)kSdlLatencySamples / (double)device_rate_ : 0.0;
    }

    // 缓冲里还没播完的秒数（EOF 判定用：解码端已无数据且 buffered()==0 即播空）
    double buffered() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return bps_ > 0 ? (double)used_ / (double)bps_ : 0.0;
    }

    // seek 用：清空环形缓冲并把时钟基准重置到目标 pts（秒，<0 则只清缓冲）
    void clear(double pts_at = -1.0);

    // 软件音量 0.0~1.0（在 SDL 回调里对 S16 样本缩放，无需系统混音器）
    void setVolume(float v)
    {
        // 限幅防负值/超界；atomic 保证跨线程可见
        volume_.store(v < 0.f ? 0.f : (v > 1.f ? 1.f : v));
    }
    float volume() const { return volume_.load(); }

    // 变速因子（atempo 路径）：环形缓冲里的字节按设备采样率计，
    // 但对应的内容秒 = 设备秒 × speed，时钟换算必须乘上
    // H5r5：切速重锚定——存量字节是旧速产出的，若只改 speed_，
    // clock() 会用新速解释全部存量 → 时钟瞬跳 ±(缓冲量×Δspeed)≈±5s
    //（1x→2x 冻结数秒 / 2x→1x 爆丢帧）。改为改写 last_end_pts_ 保持
    // "当前播放头"连续：new_end = now_content + used/bps × s_new
    void setSpeed(float s);
    float speed() const { return speed_.load(); } // R46：loudnorm 开关重建滤镜图时读当前速度

    uint64_t bytes_written() const { return bytes_written_.load(); }
    uint64_t underruns() const { return underruns_.load(); }

    // ---- R27：设备选择与热切换 ----
    // 切换到另一个输出设备而**不中断播放**：与 open() 的唯一实质区别是
    // 环形缓冲（已解码未播的音频）与时钟基准被保留下来，格式一致时听感连续。
    // device 为空 = 切回系统默认
    bool switchDevice(const std::string& device, std::string* err = nullptr);

    const std::string& deviceName() const { return device_name_; }
    // 设备实际生效的采样率（驱动可能不接受请求值；调用方须用它来建 swr，
    // 否则重采样职责会悄悄落到 SDL 内部、用户配的 soxr 就白配了）
    int deviceRate() const { return device_rate_; }
    int deviceChannels() const { return device_channels_; }
    // R69：频谱可视化——16 个对数频带能量（0~1，sdl_callback 采样线程写入）。
    // 原子单 float 数组：QML 轮询读无需加锁；写覆盖竞态只影响一帧显示（可视化可容忍）
    static constexpr int kSpectrumBands = 16;
    float spectrumBand(int i) const
    {
        return (i >= 0 && i < kSpectrumBands) ? spectrum_[i].load(std::memory_order_relaxed) : 0.f;
    }
    // 最近一次设备切换耗时（毫秒，含新设备端点唤醒，因设备而异 70~300ms）
    double lastSwitchMs() const { return last_switch_ms_; }
    // 最近一次切换的**静音窗口**（毫秒）——真正的听感指标，也是验收看的那个数。
    // 开新设备期间旧设备仍在出声，所以它明显小于 lastSwitchMs()
    double lastSilenceMs() const { return last_silence_ms_; }

    // 设备热插拔事件位标志（pumpDeviceEvents 的返回值）
    static constexpr unsigned kDevicesChanged = 1u; // 设备列表有增删，UI 应刷新下拉
    static constexpr unsigned kCurrentRemoved = 2u; // 当前使用的设备已被移除，应切默认

    // 轮询 SDL 音频设备事件（SDL_PollEvent 只能在主线程调）。
    // 判据刻意不依赖事件里的 which（默认设备场景语义绕），而是查"当前设备名是否还在列表里"
    unsigned pumpDeviceEvents();

private:
    static void sdl_callback(void* userdata, uint8_t* stream, int len);

    // 打开/关闭设备（不碰缓冲状态，buffers 由 open/switchDevice 按各自语义处理）。
    // fallback_to_default：设备名打不开时是否退回系统默认。
    //   open() 传 true —— 配置的设备被拔掉不该让"打开文件"整个失败；
    //   switchDevice() 传 false —— 用户主动选的设备打不开必须报错，静默换设备更糟
    //
    // R90 起拆成两步：openDeviceRaw 只负责"打开 + 校验"，**不提交任何成员**；
    // 成员由 commitDevice 在同一临界区里连同缓冲状态一起提交。
    // 原实现先在校验前写 device_name_、并无锁写 bps_/dev_/device_rate_，两个后果：
    //   1) 校验失败时 device_name_ 已指向一个我们并不在用的设备 →
    //      currentAudioDevice() 说谎、重试同一设备会被"同名即已在该设备"提前返回 true、
    //      热插拔判定也会按错误的名字去查列表（挂账 REVIEW-R5 P2-2）
    //   2) bps_ 等无锁写、而 clock()/write() 都持锁读 → 数据竞争
    struct OpenedDevice {
        uint32_t id = 0;
        bool is_default = false; // 请求的设备不可用、已回退系统默认
        DeviceSpecCheck spec;
        bool ok() const { return id != 0 && spec.ok; }
    };
    OpenedDevice openDeviceRaw(const std::string& device, bool fallback_to_default);
    // 持锁提交（调用方须已持 mu_，或确保同一临界区内没有别的持锁者）
    void commitDeviceLocked(const OpenedDevice& d, const std::string& name);
    void closeDeviceLocked();
    static bool ensureSubsystems(std::string* err);
    static double nowMs();

    static constexpr int kBufSize = 1 << 20; // 1MB ≈ 5.9s（44100Hz 双声道 S16）
    static constexpr int kSdlLatencySamples = 2048; // 与 open() 的 samples 一致

    std::vector<uint8_t> buf_;
    size_t read_pos_ = 0, write_pos_ = 0, used_ = 0; // 单调递增取模环形
    mutable std::mutex mu_; // clock() 为 const，锁需 mutable
    std::condition_variable space_cv_, data_cv_;
    std::atomic<uint64_t> bytes_written_{0};
    std::atomic<uint64_t> underruns_{0};
    std::atomic<float> volume_{1.0f};
    std::atomic<float> speed_{1.0f};
    // R69：频谱带能量（sdl_callback 线程写 / QML 经 controller 轮询读，relaxed 即可——
    // 可视化容忍读写竞态读到半新值）
    std::atomic<float> spectrum_[kSpectrumBands] = {};
    void updateSpectrum(const int16_t* s, int frames); // R69：输出采样→FFT→频带能量
    // FFT 暂存。成员而非函数级 static：static 版本被所有实例共享，
    // 与"音频回调无共享可变状态"的纪律相悖（当前单实例无害，但属于埋雷）
    static constexpr int kFftSize = 256;
    float fft_re_[kFftSize] = {}, fft_im_[kFftSize] = {};
    // 设备切换期间置位：回调在**取 mu_ 之前**检查它并直接输出静音。
    // 原因：SDL_CloseAudioDevice 会等待音频线程退出，而回调要拿 mu_；
    // 若切换流程持有 mu_ 去关设备就是死锁。让回调提前退出即可解耦（见 PITFALLS §8）
    std::atomic<bool> switching_{false};
    uint32_t dev_ = 0;
    bool open_flag_ = false;
    // R92：clock() 的在途延迟补偿。SDL 回调每次从环形缓冲拉走 kSdlLatencySamples
    // 帧，这些样本还要经过设备缓冲才真正出声；原 clock() 把它们当成"已播"，
    // 导致音频主时钟恒定超前约 2048/44100≈46ms（第五轮 review 挂账 P2）。
    // 设备率不同补偿随之缩放；暂停时设备不再拉数据，不做补偿（测试口径也不变）
    std::atomic<bool> paused_{false}; // R27：切换设备后要恢复暂停态
    bool abort_ = false;        // write() 的可中断出口（停机时置位，open() 复位）
    int bps_ = 0;               // 每秒字节数 freq*ch*2
    double last_end_pts_ = 0.0; // 最近一次写入块末尾的 pts（秒）
    bool pts_valid_ = false;    // last_end_pts_ 是否已建立基准（续块靠它决定能否累计）
    // R27 设备状态
    // 请求的规格（switchDevice 重开设备要用；SDL 的 SDL_AudioSpec 不便放进头文件）
    int want_rate_ = 0;
    int want_channels_ = 0;
    std::string device_name_;   // 空 = 系统默认
    int device_rate_ = 0;
    int device_channels_ = 0;
    double last_switch_ms_ = 0.0;
    double last_silence_ms_ = 0.0; // 切换时真正的静音窗口（开新设备阶段旧设备还在出声）
};

} // namespace core
