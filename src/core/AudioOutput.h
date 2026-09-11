// AudioOutput.h — SDL2 音频输出（M2）
// 解码线程 write() 进环形缓冲，SDL 回调线程拉取喂卡；S16SYS 交错格式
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

    // 打开设备。M2 简化：输出格式固定 S16 交错，声道数/采样率由源决定
    bool open(int freq, int channels, std::string* err = nullptr);
    void close();
    void setPaused(bool paused);

    // 解码线程调用：缓冲满时限时等待（约 100ms），仍放不下则丢弃，绝不让解码线程永久卡死
    void write(const uint8_t* data, int bytes);

    uint64_t bytes_written() const { return bytes_written_.load(); }
    uint64_t underruns() const { return underruns_.load(); }
    bool is_open() const { return dev_ != 0; }

private:
    static void sdl_callback(void* userdata, uint8_t* stream, int len);

    static constexpr int kBufSize = 1 << 20; // 1MB ≈ 5.9s（44100Hz 双声道 S16）

    std::vector<uint8_t> buf_;
    size_t read_pos_ = 0, write_pos_ = 0, used_ = 0; // 单调递增取模环形
    std::mutex mu_;
    std::condition_variable space_cv_, data_cv_;
    std::atomic<uint64_t> bytes_written_{0};
    std::atomic<uint64_t> underruns_{0};
    uint32_t dev_ = 0;
    bool open_flag_ = false;
};

} // namespace core
