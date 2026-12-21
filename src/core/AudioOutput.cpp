#ifndef NOMINMAX
#define NOMINMAX // 必须在任何 windows.h 之前定义，防止 min/max 宏污染 std::min/std::max
#endif
#include "AudioOutput.h"

#include <SDL.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <algorithm> // R69：std::clamp/std::max/std::min
#include <cmath>     // R69：FFT（三角/幂/开方）
// R69：MSVC 的 <cmath> 只在定义 _USE_MATH_DEFINES 时才有 M_PI——与其动全局宏，
// 不如本文件自带常量（radix-2 只用 π 和 2π）
namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.f * kPi;
}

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

// 打开设备并校验规格。**不提交任何成员**（device_name_/dev_/device_rate_/bps_ 一概不碰）：
// 失败路径必须保持调用前的状态，否则一次失败的切换就会让 currentAudioDevice()
// 报一个我们并不在用的设备（R90 修，详见头文件注释与 REVIEW-R5 P2-2）
AudioOutput::OpenedDevice AudioOutput::openDeviceRaw(const std::string& device,
                                                     bool fallback_to_default)
{
    OpenedDevice r;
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
            r.spec.err = std::string("设备 \"") + name + "\" 打开失败: " + first;
            return r;
        }
        // 配置里的设备已不在（拔掉/改名）：退回系统默认，否则"打开文件"会整体失败
        fprintf(stderr, "[audio] 设备 \"%s\" 不可用（%s），回退系统默认\n", name, first.c_str());
        id = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (id == 0) {
            r.spec.err = std::string("回退默认设备仍失败: ") + SDL_GetError();
            return r;
        }
        r.is_default = true; // 设备名留空 = 系统默认
    } else if (id == 0) {
        r.spec.err = std::string("SDL_OpenAudioDevice: ") + SDL_GetError();
        return r;
    }

    // 规格校验（纯函数，可单测）。声道不一致一律失败：缓冲里的字节按声道数解释，
    // 错一位就是数据错位而非音质问题。采样率允许驱动改——以 have 为准对外报告，
    // 调用方据此建重采样，这样重采样始终由我们自己做、用户配的 soxr 才真正参与
    r.spec = core::checkDeviceSpec(want.channels, have.freq, have.channels);
    if (!r.spec.ok) {
        SDL_CloseAudioDevice(id); // 校验不过：连设备一起关掉，不留半开状态
        return r;
    }
    if (have.freq != want.freq) {
        fprintf(stderr, "[audio] 设备采样率请求 %dHz，驱动给 %dHz（按后者建重采样）\n",
                want.freq, have.freq);
    }

    r.id = id;
    return r;
}

// 提交设备成员。**调用方必须已持有 mu_**（函数名里的 Locked 就是这个意思）——
// 与调用方的缓冲处理放在同一临界区：否则"新 bps_ 已生效而旧缓冲还没清"会有一个
// clock() 按新 bps_ 解释旧字节的窗口。
// 注意：绝不要在这里再取一次 mu_（std::mutex 非递归，二次加锁是 UB，
// MSVC 会以 0xC0000409 fail-fast 直接终止进程，且没有任何输出可查）
void AudioOutput::commitDeviceLocked(const OpenedDevice& d, const std::string& name)
{
    dev_ = d.id;
    device_name_ = d.is_default ? std::string() : name;
    device_rate_ = d.spec.rate;
    device_channels_ = d.spec.channels;
    bps_ = d.spec.bps;
}

void AudioOutput::closeDeviceLocked()
{
    if (dev_) {
        SDL_PauseAudioDevice(dev_, 1);
        SDL_CloseAudioDevice(dev_);
        // dev_ 的写也统一持锁：clock()/write() 都在 mu_ 下读它派生的 bps_，
        // 无锁写属于数据竞争（R90 修，REVIEW-R5 P2-2 后半）
        std::lock_guard<std::mutex> lk(mu_);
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
    paused_.store(false);
    switching_.store(false); // 复位上一轮 close/switch 留下的标记

    // 打开 + 校验：这一步不碰任何成员，失败则状态保持"未打开"（R90）
    const OpenedDevice d = openDeviceRaw(device, /*fallback_to_default=*/true);
    if (!d.ok()) {
        if (err) *err = d.spec.err;
        return false;
    }

    // 新设备默认 1x：倍速归零由 VideoPlayer::open 末尾按 pending_speed_ 重新施加，
    // 否则上一部片子的倍速会残留到下一次 clock() 换算里
    speed_.store(1.0f);
    abort_ = false; // 复位上一轮停机遗留的中断标记，否则新文件 write() 立即返回→无声
    // 提交、缓冲复位、open_flag_ 置位在同一临界区：外部看到的状态要么是旧的、
    // 要么是全新的，没有中间态。此刻新设备仍处于暂停态，回调还不会进来读这些字段
    {
        std::lock_guard<std::mutex> lk(mu_);
        commitDeviceLocked(d, device);
        buf_.assign(kBufSize, 0);
        read_pos_ = write_pos_ = used_ = 0;
        last_end_pts_ = 0.0;
        pts_valid_ = false;
        open_flag_ = true;
    }
    SDL_PauseAudioDevice(dev_, 0); // 立即开始拉数据
    fprintf(stderr, "[audio] 设备已打开: 请求 %dHz %dch S16，实际 %dHz %dch%s\n", freq, channels,
            device_rate_, device_channels_,
            device_name_.empty() ? " [系统默认]" : (" [" + device_name_ + "]").c_str());
    // R92：把补偿量打出来，方便现场核 A/V 同步（每帧回调拉走一整块，块内样本尚未出声）
    fprintf(stderr, "[audio] 在途延迟补偿: %.1f ms（%d 帧 @ %dHz），播放时从主时钟扣除\n",
            outputLatency() * 1000.0, kSdlLatencySamples, device_rate_);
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
    const bool was_paused = paused_.load();
    const double buffered_before = buffered(); // "不断播"的判据：切换后这个秒数不应归零
    const uint32_t old_dev = dev_; // 旧设备句柄先另存（下面 commitDeviceLocked 会覆写 dev_）

    const double t0 = nowMs();
    // 顺序刻意是"先开新、成功后再关旧"：
    //   若先关旧再开新，静音窗口 = 关旧 + 新设备 WASAPI 初始化（实测 294ms，超过 200ms 目标）；
    //   改成先开新，旧设备一直输出到关闭那一刻，静音窗口只剩"关旧 + 启动新"的几十毫秒。
    // 安全性：SDL_OpenAudioDevice 成功后新设备处于暂停态（要 PauseAudioDevice(id,0) 才开始拉数据），
    //   所以开新设备期间不会有第二个回调来抢环形缓冲里的数据
    // 第七轮 review：开新设备期间**不**置 switching_ —— 旧设备继续正常出声，这才是"不断播"。
    // 原实现一进函数就置位，旧设备立刻静音返回（不输出也不消费），但静音计时却从
    // "新设备开好"才开始算 → 上报的静音窗口系统性少算整段开新设备时间（73~286ms），
    // 让 200ms 验收口径永远看起来达标。
    // 安全性：openDeviceRaw 不提交任何成员（bps_/dev_ 都不动），回调此时读到的仍是旧设备
    // 状态；主线程这期间也不持 mu_，不存在与回调互等。
    const OpenedDevice d = openDeviceRaw(device, /*fallback_to_default=*/false);
    if (!d.ok()) {
        // 新设备打不开，旧设备根本没被碰过（openDeviceRaw 不提交任何成员）
        // → 播放零中断，也无需"退回原设备"那套重开
        fprintf(stderr, "[audio] 切换设备失败（%s），原设备继续使用\n", d.spec.err.c_str());
        if (err) *err = d.spec.err;
        return false;
    }
    const double t_open = nowMs();
    // 真静音 = 从"旧设备被暂停"到"新设备开始拉数据"。开新设备那段旧设备仍在出声，不计入
    double silence_start = t_open;
    if (old_dev) {
        // 只在要停旧设备的这一刻起让回调静音：SDL_CloseAudioDevice 会等音频线程退出，
        // 而回调要拿 mu_；先置位即让回调直接静音返回，避免关闭流程与它互等
        switching_.store(true, std::memory_order_release);
        silence_start = nowMs();
        SDL_PauseAudioDevice(old_dev, 1);
        SDL_CloseAudioDevice(old_dev);
    }
    const double t_close = nowMs();

    {
        // 提交新设备成员与"格式变了就清缓冲"必须在同一临界区：
        // 分开写会有一个 clock() 按新 bps_ 解释旧缓冲字节的窗口（R90 修）
        std::lock_guard<std::mutex> lk(mu_);
        commitDeviceLocked(d, device);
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
    paused_.store(paused);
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
    // 时钟（内容时间）= 缓冲末尾内容 pts − 未播样本对应的内容秒 − 设备在途。
    // 缓冲字节按设备率计：设备秒 = used/bps；atempo tempo=s 时
    // 这些样本横跨的内容秒 = 设备秒 × s
    double c = last_end_pts_ - (double)used_ / (double)bps_ * (double)speed_.load();
    // R92：SDL 回调一次拉走 kSdlLatencySamples 帧，它们已离开环形缓冲但还没出声。
    // 不扣这段，音频主时钟恒定超前约 46ms（2048/44100），视频按它对齐会整体偏早。
    // 暂停时设备不拉数据，环形缓冲里剩下的才是"真正没播"的全部，故不扣。
    if (!paused_.load())
        c -= outputLatency() * (double)speed_.load();
    return c;
}

void AudioOutput::setSpeed(float s)
{
    if (s <= 0.f) s = 1.f;
    std::lock_guard<std::mutex> lk(mu_);
    // 保持播放头不变地换算缓冲末尾基准（见头文件注释）
    if (open_flag_ && bps_ > 0 && used_ > 0) {
        // R92：clock() 现在会扣"设备在途"（随倍速缩放），换基准时必须把它一起带上，
        // 否则切倍速瞬间播放头会跳 46ms×(s1−s2)
        const double lat = paused_.load() ? 0.0 : outputLatency();
        const double now = last_end_pts_
            - (double)used_ / (double)bps_ * (double)speed_.load()
            - lat * (double)speed_.load();
        speed_.store(s);
        last_end_pts_ = now + (double)used_ / (double)bps_ * (double)s + lat * (double)s;
    } else {
        speed_.store(s); // 空缓冲：无存量可重解释，直接生效
    }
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

    // R69：频谱采样——对刚送进设备的样本做 FFT（在回调线程，16 频带 × 每 ~10ms
    // 一次的 256 点 radix-2 仅微秒级，不影响供数）。取输出流（含音量/补零）：
    // 静音/暂停时频谱自然落零，无需额外状态
    if (n >= (size_t)len / 2) // 半满以下跳过（underrun 边缘的谱没意义）
        self->updateSpectrum(reinterpret_cast<const int16_t*>(stream),
                             (int)(len / (sizeof(int16_t) * (size_t)std::max(1, self->device_channels_))));
}

// ---- R69：频谱提取（输出样本 → 256 点 FFT → 16 个对数频带能量）----
void AudioOutput::updateSpectrum(const int16_t* s, int frames)
{
    constexpr int kN = kFftSize;
    if (frames < kN / 2 || device_rate_ <= 0)
        return;
    const int ch = std::max(1, device_channels_);
    const int take = std::min(frames, kN);

    // 取首声道 + Hann 窗（频带泄漏压边瓣；幅度补偿窗损 ×2）
    for (int i = 0; i < take; ++i) {
        const float w = 0.5f * (1.f - std::cos(kTwoPi * i / (take - 1)));
        fft_re_[i] = (s[(size_t)i * ch] / 32768.f) * w;
        fft_im_[i] = 0.f;
    }
    for (int i = take; i < kN; ++i) { fft_re_[i] = 0.f; fft_im_[i] = 0.f; }

    // 位反转置换 + 迭代 radix-2（无递归、无动态分配——音频回调线程纪律）
    for (int i = 1, j = 0; i < kN; ++i) {
        int bit = kN >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(fft_re_[i], fft_re_[j]);
            std::swap(fft_im_[i], fft_im_[j]);
        }
    }
    for (int len = 2; len <= kN; len <<= 1) {
        const float ang = -kTwoPi / len;
        const float wr = std::cos(ang), wi = std::sin(ang);
        for (int i = 0; i < kN; i += len) {
            float cr = 1.f, ci = 0.f;
            for (int k = 0; k < len / 2; ++k) {
                const float ur = fft_re_[i + k], ui = fft_im_[i + k];
                const float vr = fft_re_[i + k + len / 2] * cr - fft_im_[i + k + len / 2] * ci;
                const float vi = fft_re_[i + k + len / 2] * ci + fft_im_[i + k + len / 2] * cr;
                fft_re_[i + k] = ur + vr; fft_im_[i + k] = ui + vi;
                fft_re_[i + k + len / 2] = ur - vr; fft_im_[i + k + len / 2] = ui - vi;
                const float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr; cr = ncr;
            }
        }
    }

    // 16 个对数频带（~40Hz ~ 16kHz 上限随设备率钳制）：每带取区间内最大 bin 幅度。
    // 归一化到 0~1（÷(N/2·窗增益)，sqrt 压缩让低能量可见），attack 立即/decay 0.82
    // 平滑——频谱条跳动太"电子"不好看，缓落更像播放器
    const float nyquist = device_rate_ / 2.f;
    for (int b = 0; b < kSpectrumBands; ++b) {
        const float f0 = 40.f * std::pow(400.f, b / (float)kSpectrumBands);      // 40~16000Hz 对数切
        const float f1 = 40.f * std::pow(400.f, (b + 1) / (float)kSpectrumBands);
        const int bin0 = std::min(kN / 2 - 1, (int)(f0 / nyquist * (kN / 2)));
        const int bin1 = std::max(bin0 + 1, std::min(kN / 2, (int)(f1 / nyquist * (kN / 2))));
        float peak = 0.f;
        for (int k = bin0; k < bin1; ++k) {
            const float mag = std::sqrt(fft_re_[k] * fft_re_[k] + fft_im_[k] * fft_im_[k]);
            peak = std::max(peak, mag);
        }
        float v = std::sqrt(peak * 2.f * (float)kN / 4.f); // 窗损≈½，粗归一
        v = std::clamp(v, 0.f, 1.f);
        const float old = spectrum_[b].load(std::memory_order_relaxed);
        const float out = v > old ? v : old * 0.82f;       // attack 即时，decay 缓落
        spectrum_[b].store(out, std::memory_order_relaxed);
    }
}

} // namespace core


