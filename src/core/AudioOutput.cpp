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

void AudioOutput::write(const uint8_t* data, int bytes, double pts_start)
{
    std::unique_lock<std::mutex> lk(mu_);
    if (!open_flag_ || bytes <= 0) return;

    const size_t cap = (size_t)buf_.size();
    // 缓冲满则等待空间；关闭时被唤醒直接返回（不永久卡死解码线程）
    space_cv_.wait(lk, [&] { return !open_flag_ || cap - used_ >= (size_t)bytes; });
    if (!open_flag_) return;

    const size_t w = write_pos_ % cap;
    const size_t first = std::min((size_t)bytes, cap - w);
    memcpy(buf_.data() + w, data, first);
    memcpy(buf_.data(), data + first, (size_t)bytes - first);
    write_pos_ += (size_t)bytes;
    used_ += (size_t)bytes;
    bytes_written_.fetch_add((uint64_t)bytes);

    if (pts_start >= 0.0)
        last_end_pts_ = pts_start + (double)bytes / (double)bps_;
    lk.unlock();
    data_cv_.notify_one();
}

double AudioOutput::clock() const
{
    std::lock_guard<std::mutex> lk(mu_);
    if (!open_flag_ || bps_ <= 0) return -1.0;
    // 时钟 = 最近写入块的末尾 pts − 仍在缓冲里没播的秒数
    return last_end_pts_ - (double)used_ / (double)bps_;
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
