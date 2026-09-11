#include "AudioOutput.h"

#include <SDL.h>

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
    want.samples = 2048; // 回调每次约 23ms 的数据量
    want.callback = &AudioOutput::sdl_callback;
    want.userdata = this;

    SDL_AudioSpec have{};
    dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (dev_ == 0) {
        if (err) *err = std::string("SDL_OpenAudioDevice: ") + SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }

    buf_.assign(kBufSize, 0);
    read_pos_ = write_pos_ = used_ = 0;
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

void AudioOutput::write(const uint8_t* data, int bytes)
{
    std::unique_lock<std::mutex> lk(mu_);
    if (!open_flag_ || bytes <= 0) return;

    const size_t cap = (size_t)buf_.size();
    const size_t free_space = cap - used_;
    if (free_space < (size_t)bytes) {
        // 约 100ms 内等不出空间就丢弃这批（比卡住解码线程好；M3 队列化后天然背压）
        if (data_cv_.wait_for(lk, std::chrono::milliseconds(100),
                              [&] { return !open_flag_ || cap - used_ >= (size_t)bytes; })
            && open_flag_ && cap - used_ < (size_t)bytes)
            return;
        if (!open_flag_) return;
    }
    if (cap - used_ < (size_t)bytes) return; // 等后仍不够，放弃

    const size_t w = write_pos_ % cap;
    const size_t first = std::min((size_t)bytes, cap - w);
    memcpy(buf_.data() + w, data, first);
    memcpy(buf_.data(), data + first, (size_t)bytes - first);
    write_pos_ += (size_t)bytes;
    used_ += (size_t)bytes;
    bytes_written_.fetch_add((uint64_t)bytes);
    lk.unlock();
    data_cv_.notify_one();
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
    }
    memset(stream + n, 0, (size_t)len - n);
    self->space_cv_.notify_one();
}

} // namespace core
