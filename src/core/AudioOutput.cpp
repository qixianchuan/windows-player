#ifndef NOMINMAX
#define NOMINMAX // 必须在任何 windows.h 之前定义，防止 min/max 宏污染 std::min/std::max
#endif
#include "AudioOutput.h"

#include <SDL.h>

#include <chrono>
#include <cstdio>
#include <cstring>

#include "AudioConfig.h"

namespace core {

double AudioOutput::nowMs()
{
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// EVENTS 与 AUDIO 都要在：前者是设备热插拔事件的来源（SDL_AUDIODEVICEREMOVED）。
// 刻意不在 close() 里退 EVENTS —— 它是进程级基础设施，且退订会让
// "设置页未播放时刷新设备列表" 与 "播放中" 反复 init/quit 打架
bool AudioOutput::ensureSubsystems(std::string* err)
{
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
            if (err) *err = std::string("SDL_InitSubSystem(AUDIO): ") + SDL_GetError();
            return false;
        }
    }
    if (!SDL_WasInit(SDL_INIT_EVENTS)) {
        if (SDL_InitSubSystem(SDL_INIT_EVENTS) < 0) {
            if (err) *err = std::string("SDL_InitSubSystem(EVENTS): ") + SDL_GetError();
            return false;
        }
    }
    return true;
}

std::vector<std::string> AudioOutput::listDevices()
{
    std::vector<std::string> out;
    if (!ensureSubsystems(nullptr))
        return out;
    // iscapture=0：输出（播放）方向的设备
    const int n = SDL_GetNumAudioDevices(0);
    if (n <= 0)
        return out; // dummy 驱动 / 无设备时返回空列表，属正常
    out.reserve((size_t)n);
    for (int i = 0; i < n; ++i) {
        const char* nm = SDL_GetAudioDeviceName(i, 0);
        if (nm && *nm)
            out.emplace_back(nm);
    }
    return out;
}

bool AudioOutput::openDeviceLocked(const std::string& device, bool fallback_to_default,
                                   std::string* err)
{
    SDL_AudioSpec want{};
    want.freq = want_rate_;
    want.format = AUDIO_S16SYS;
    want.channels = want_channels_;
    want.samples = kSdlLatencySamples; // 回调每次约 23ms 的数据量
    want.callback = &AudioOutput::sdl_callback;
    want.userdata = this;

    SDL_AudioSpec have{};
    const char* name = device.empty() ? nullptr : device.c_str();
    uint32_t id = SDL_OpenAudioDevice(name, 0, &want, &have, 0);
    if (id == 0 && name) {
        const std::string first = SDL_GetError();
        if (!fallback_to_default) {
            if (err)
                *err = std::string("设备 \"") + name + "\" 打开失败: " + first;
            return false;
        }
        // 配置里的设备已不在（拔掉/改名）：退回系统默认，否则"打开文件"会整体失败
        fprintf(stderr, "[audio] 设备 \"%s\" 不可用（%s），回退系统默认\n", name, first.c_str());
        id = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (id == 0) {
            if (err) *err = std::string("回退默认设备仍失败: ") + SDL_GetError();
            return false;
        }
        device_name_.clear();
    } else if (id == 0) {
        if (err) *err = std::string("SDL_OpenAudioDevice: ") + SDL_GetError();
        return false;
    } else {
        device_name_ = device;
    }

    // 声道数必须精确匹配：swr 的 out_chlayout 与后续按字节计的时钟都按源声道数算，
    // 驱动换了声道数就意味着数据被解释错（不是音质问题，是错位）
    if (have.channels != want.channels) {
        SDL_CloseAudioDevice(id);
        if (err) {
            char buf[160];
            snprintf(buf, sizeof(buf), "设备声道数不匹配（请求 %d，驱动给 %d）", want.channels,
                     have.channels);
            *err = buf;
        }
        return false;
    }
    // 采样率允许驱动改（常见：请求 44.1k、设备原生 48k）。
    // 关键是我们以 have.freq 为准对外报告 deviceRate()，调用方据此建 swr——
    // 这样重采样始终由我们自己做，用户配的 soxr/precision 才真正参与
    if (have.freq != want.freq) {
        fprintf(stderr, "[audio] 设备采样率请求 %dHz，驱动给 %dHz（按后者建重采样）\n",
                want.freq, have.freq);
    }

    dev_ = id;
    device_rate_ = have.freq;
    device_channels_ = have.channels;
    bps_ = have.freq * have.channels * 2; // S16 交错
    return true;
}

void AudioOutput::closeDeviceLocked()
{
    if (dev_) {
        SDL_PauseAudioDevice(dev_, 1);
        SDL_CloseAudioDevice(dev_);
        dev_ = 0;
    }
}

bool AudioOutput::open(int freq, int channels, std::string* err, const std::string& device)
{
    close();
    if (!ensureSubsystems(err))
        return false;

    want_rate_ = freq > 0 ? freq : 48000;
    want_channels_ = channels > 0 ? channels : 2;
    paused_ = false;
    switching_.store(false); // 复位上一轮 close/switch 留下的标记
    // 打开失败/回退默认时 device_name_ 由 openDeviceLocked 写好，先清空避免串味
    device_name_.clear();
    if (!openDeviceLocked(device, /*fallback_to_default=*/true, err))
        return false;

    buf_.assign(kBufSize, 0);
    read_pos_ = write_pos_ = used_ = 0;
    last_end_pts_ = 0.0;
    pts_valid_ = false;
    // 新设备默认 1x：倍速归零由 VideoPlayer::open 末尾按 pending_speed_ 重新施加，
    // 否则上一部片子的倍速会残留到下一次 clock() 换算里
    speed_.store(1.0f);
    abort_ = false; // 复位上一轮停机遗留的中断标记，否则新文件 write() 立即返回→无声
    {
        std::lock_guard<std::mutex> lk(mu_);
        open_flag_ = true;
    }
    SDL_PauseAudioDevice(dev_, 0); // 立即开始拉数据
    fprintf(stderr, "[audio] 设备已打开: 请求 %dHz %dch S16，实际 %dHz %dch%s\n", freq, channels,
            device_rate_, device_channels_,
            device_name_.empty() ? " [系统默认]" : (" [" + device_name_ + "]").c_str());
    return true;
}

bool AudioOutput::switchDevice(const std::string& device, std::string* err)
{
    if (!dev_) {
        if (err) *err = "音频设备未打开（先打开文件再切换）";
        return false;
    }
    if (device == device_name_) {
        last_switch_ms_ = 0.0;
        return true; // 同名即已在该设备上，无需真的关开一遍（关开会造成无谓的静音）
    }

    const int prev_rate = device_rate_;
    const int prev_channels = device_channels_;
    const bool was_paused = paused_;
    const double buffered_before = buffered(); // "不断播"的判据：切换后这个秒数不应归零
    const uint32_t old_dev = dev_;             // 旧设备句柄先另存（openDeviceLocked 会覆写成员）

    const double t0 = nowMs();
    // 顺序刻意是"先开新、成功后再关旧"：
    //   若先关旧再开新，静音窗口 = 关旧 + 新设备 WASAPI 初始化（实测 294ms，超过 200ms 目标）；
    //   改成先开新，旧设备一直输出到关闭那一刻，静音窗口只剩"关旧 + 启动新"的几十毫秒。
    // 安全性：SDL_OpenAudioDevice 成功后新设备处于暂停态（要 PauseAudioDevice(id,0) 才开始拉数据），
    //   所以开新设备期间不会有第二个回调来抢环形缓冲里的数据
    std::string e;
    if (!openDeviceLocked(device, /*fallback_to_default=*/false, &e)) {
        // 新设备打不开，旧设备根本没被碰过 → 播放零中断，无需"退回原设备"那套重开
        fprintf(stderr, "[audio] 切换设备失败（%s），原设备继续使用\n", e.c_str());
        if (err) *err = e;
        return false;
    }
    const double t_open = nowMs();
    // 关键指标是"静音窗口"，不是总耗时：开新设备期间旧设备仍在正常出声，
    // 只有"停旧 → 启动新"这一段是真的没声音。总耗时里的大头（新设备端点唤醒，
    // 实测 73~286ms 因设备而异）并不影响听感
    double silence_start = t_open;
    if (old_dev) {
        silence_start = nowMs();
        SDL_PauseAudioDevice(old_dev, 1);
        SDL_CloseAudioDevice(old_dev);
    }
    const double t_close = nowMs();

    {
        std::lock_guard<std::mutex> lk(mu_);
        const bool same_format = (device_rate_ == prev_rate && device_channels_ == prev_channels);
        if (!same_format) {
            // bps_ 变了：缓冲里存的字节是按旧设备率计的样本，按新率解释时长会整体漂移，
            // 只能清掉（代价是一小段静音，此时"不断播"让位于"时钟正确"）
            buf_.assign(kBufSize, 0);
            read_pos_ = write_pos_ = used_ = 0;
            last_end_pts_ = 0.0;
            pts_valid_ = false;
            fprintf(stderr, "[audio] 设备格式变化(%dHz/%dch -> %dHz/%dch) → 清空缓冲\n",
                    prev_rate, prev_channels, device_rate_, device_channels_);
        }
        open_flag_ = true;
    }
    if (!was_paused)
        SDL_PauseAudioDevice(dev_, 0);
    last_silence_ms_ = was_paused ? 0.0 : nowMs() - silence_start;

    switching_.store(false);
    last_switch_ms_ = nowMs() - t0;
    fprintf(stderr,
            "[audio] 已切换设备 -> \"%s\"（%dHz %dch）：静音 %.1f ms"
            "（总耗时 %.1f = 开新 %.1f + 关旧 %.1f）\n",
            device_name_.empty() ? "系统默认" : device_name_.c_str(), device_rate_,
            device_channels_, last_silence_ms_, last_switch_ms_, t_open - t0, t_close - t_open);
    if (device_rate_ == prev_rate && device_channels_ == prev_channels)
        fprintf(stderr, "[audio] 缓冲保留不断播：未播 %.2fs -> %.2fs\n", buffered_before,
                buffered());
    return true;
}

unsigned AudioOutput::pumpDeviceEvents()
{
    if (!SDL_WasInit(SDL_INIT_EVENTS)) {
        ensureSubsystems(nullptr);
        if (!SDL_WasInit(SDL_INIT_EVENTS))
            return 0;
    }
    bool added = false, removed = false;
    SDL_Event ev;
    // 必须把队列取空，否则事件累积到上限后 SDL 会开始丢弃新事件
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_AUDIODEVICEADDED)
            added = true;
        else if (ev.type == SDL_AUDIODEVICEREMOVED)
            removed = true;
    }
    unsigned flags = 0;
    if (added || removed)
        flags |= kDevicesChanged;
    // 用系统默认设备时不特殊处理：SDL 自己会跟着默认设备走
    if (removed && dev_ && !device_name_.empty()) {
        const std::vector<std::string> devs = listDevices();
        if (findDeviceIndex(devs, device_name_) < 0)
            flags |= kCurrentRemoved;
    }
    return flags;
}

void AudioOutput::close()
{
    switching_.store(true); // 让在途回调不取锁、直接静音返回，避免下面的关闭流程等它
    closeDeviceLocked();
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
    paused_ = paused;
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
    // 设备切换/关闭进行中：**不取锁**直接输出静音。
    // 这一行是死锁的解药：主线程此刻正在 SDL_CloseAudioDevice 等本线程退出，
    // 若这里再去争 mu_（而主线程可能持有它）就会互等到底
    if (self->switching_.load(std::memory_order_acquire)) {
        memset(stream, 0, (size_t)len);
        return;
    }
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
