#ifndef NOMINMAX
#define NOMINMAX // 必须在任何 windows.h 之前定义，防止 min/max 宏污染 std::min/std::max
#endif
#include "AudioOutput.h"

#include <SDL.h>

#include <chrono>
#include <cstdio>
#include <cstring>

namespace core {

bool AudioOutput::open(int freq, int channels, std::string* err)
{
    close();
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        if (err) *err = std::string("SDL_InitSubSystem(AUDIO): ") + SDL_GetError();
        return false;
    }

    SDL_AudioSpec want{};
    want.freq = freq;
    want.format = AUDIO_S16SYS;
    want.channels = channels;
    want.samples = kSdlLatencySamples; // 回调每次约 23ms 的数据量
    want.callback = &AudioOutput::sdl_callback;
    want.userdata = this;

    SDL_AudioSpec have{};
    dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (dev_ == 0) {
        if (err) *err = std::string("SDL_OpenAudioDevice: ") + SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }

    bps_ = have.freq * have.channels * 2; // S16 交错
    buf_.assign(kBufSize, 0);
    read_pos_ = write_pos_ = used_ = 0;
    last_end_pts_ = 0.0;
    pts_valid_ = false;
    // 新设备默认 1x：倍速归零由 VideoPlayer::open 末尾按 pending_speed_ 重新施加，
    // 否则上一部片子的倍速会残留到下一次 clock() 换算里
    speed_.store(1.0f);
    abort_ = false; // 复位上一轮停机遗留的中断标记，否则新文件 write() 立即返回→无声
    open_flag_ = true;
    SDL_PauseAudioDevice(dev_, 0); // 立即开始拉数据
    fprintf(stderr, "[audio] 设备已打开: %dHz %dch S16 (got %dHz %dch)\n",
            freq, channels, have.freq, have.channels);
    return true;
}

void AudioOutput::close()
{
    if (dev_) {
        SDL_PauseAudioDevice(dev_, 1);
        SDL_CloseAudioDevice(dev_);
        dev_ = 0;
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    {
        std::lock_guard<std::mutex> lk(mu_);
        open_flag_ = false;
        buf_.clear();
    }
    space_cv_.notify_all();
}

void AudioOutput::setPaused(bool paused)
{
    if (dev_)
        SDL_PauseAudioDevice(dev_, paused ? 1 : 0);
}

void AudioOutput::requestAbort()
{
    { std::lock_guard<std::mutex> lk(mu_); abort_ = true; }
    space_cv_.notify_all(); // 唤醒卡在背压上的写线程，令其立即返回
}

void AudioOutput::write(const uint8_t* data, int bytes, double pts_start)
{
    std::unique_lock<std::mutex> lk(mu_);
    if (!open_flag_ || bytes <= 0) return;

    const size_t cap = (size_t)buf_.size();
    // 缓冲满则等待空间；关闭/停机被唤醒时直接返回（不永久卡死解码线程）
    space_cv_.wait(lk, [&] { return !open_flag_ || abort_ || cap - used_ >= (size_t)bytes; });
    if (!open_flag_ || abort_) return;

    const size_t w = write_pos_ % cap;
    const size_t first = std::min((size_t)bytes, cap - w);
    memcpy(buf_.data() + w, data, first);
    memcpy(buf_.data(), data + first, (size_t)bytes - first);
    write_pos_ += (size_t)bytes;
    used_ += (size_t)bytes;
    bytes_written_.fetch_add((uint64_t)bytes);

    if (pts_start >= 0.0) {
        // pts_start 是内容时间；这批样本的设备时长 bytes/bps，
        // 对应内容时长 = 设备时长 × speed（atempo 压缩/拉伸）
        last_end_pts_ = pts_start + (double)bytes / (double)bps_ * (double)speed_.load();
        pts_valid_ = true;
    } else if (pts_valid_) {
        // 续块：atempo 一次 push 可能吐出多块，只有首块带真实 pts，
        // 后续块必须按内容时长向后累计——否则时钟会缺掉这一块的时长（回退一截）
        last_end_pts_ += (double)bytes / (double)bps_ * (double)speed_.load();
    }
    lk.unlock();
    data_cv_.notify_one();
}

double AudioOutput::clock() const
{
    std::lock_guard<std::mutex> lk(mu_);
    if (!open_flag_ || bps_ <= 0) return -1.0;
    // 时钟（内容时间）= 缓冲末尾内容 pts − 未播样本对应的内容秒。
    // 缓冲字节按设备率计：设备秒 = used/bps；atempo tempo=s 时
    // 这些样本横跨的内容秒 = 设备秒 × s
    return last_end_pts_ - (double)used_ / (double)bps_ * (double)speed_.load();
}

void AudioOutput::clear(double pts_at)
{
    std::lock_guard<std::mutex> lk(mu_);
    read_pos_ = write_pos_ = used_ = 0;
    if (pts_at >= 0.0)
        last_end_pts_ = pts_at;
    space_cv_.notify_all(); // 唤醒可能卡在 write 背压上的解码线程
}

void AudioOutput::sdl_callback(void* userdata, uint8_t* stream, int len)
{
    auto* self = static_cast<AudioOutput*>(userdata);
    std::lock_guard<std::mutex> lk(self->mu_);
    if (!self->open_flag_) {
        memset(stream, 0, (size_t)len);
        return;
    }
    const size_t cap = self->buf_.size();
    const size_t n = std::min((size_t)len, self->used_);
    if (n < (size_t)len)
        self->underruns_.fetch_add(1); // 供料不足：剩余补静音

    if (n > 0) {
        const size_t r = self->read_pos_ % cap;
        const size_t first = std::min(n, cap - r);
        memcpy(stream, self->buf_.data() + r, first);
        memcpy(stream + first, self->buf_.data(), n - first);
        self->read_pos_ += n;
        self->used_ -= n;
        // 软件音量：对 S16 样本线性缩放（音量在回调线程读取，atomic 无锁）
        const float vol = self->volume_.load();
        if (vol < 0.999f) {
            auto* samples = reinterpret_cast<int16_t*>(stream);
            const int count = (int)(n / sizeof(int16_t));
            for (int i = 0; i < count; ++i)
                samples[i] = (int16_t)(samples[i] * vol);
        }
    }
    memset(stream + n, 0, (size_t)len - n);
    self->space_cv_.notify_one();
}

} // namespace core
