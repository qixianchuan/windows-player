// AudioOutput.h — SDL2 音频输出（M2 建立，M3 增加音频主时钟）
// 解码线程 write() 进环形缓冲，SDL 回调线程拉取喂卡；S16SYS 交错格式
// M3：write 附带 pts 起点后可估算当前播放时刻 clock()（= 末尾pts - 未播时长）
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace core {

class AudioOutput {
public:
    AudioOutput() = default;
    ~AudioOutput() { close(); }

    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // 打开设备。输出格式固定 S16 交错，采样率/声道数由源决定
    bool open(int freq, int channels, std::string* err = nullptr);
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
    void setSpeed(float s) { speed_.store(s > 0.f ? s : 1.f); }

    uint64_t bytes_written() const { return bytes_written_.load(); }
    uint64_t underruns() const { return underruns_.load(); }

private:
    static void sdl_callback(void* userdata, uint8_t* stream, int len);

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
    uint32_t dev_ = 0;
    bool open_flag_ = false;
    bool abort_ = false;        // write() 的可中断出口（停机时置位，open() 复位）
    int bps_ = 0;               // 每秒字节数 freq*ch*2
    double last_end_pts_ = 0.0; // 最近一次写入块末尾的 pts（秒）
    bool pts_valid_ = false;    // last_end_pts_ 是否已建立基准（续块靠它决定能否累计）
};

} // namespace core
