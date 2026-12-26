#include "PlayerController.h"
#include "HotkeyRules.h"   // R95（O-02）：默认键位表 + 生效键位/固定快捷键冲突检测
#include "JsonFile.h"      // R95（O-03）：QSaveFile 原子落盘
#include "ProcessWatch.h" // R94（O-07）：wp::watchProcess 异步子进程看门狗
#include "UpdateChecker.h" // R56：离线包 info.txt 版本号

#include <core/ClipExporter.h> // R30：片段截取（src/ 根已在 include 路径）
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QStandardPaths>
#include <QFile>
#include <QStringDecoder>
#include <QTimer>
#include <QFileSystemWatcher>
#include <QProcess>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFutureWatcher> // R95（O-10）：流拷贝导出放线程池，不阻塞 GUI
#include <QtConcurrent/QtConcurrentRun>
#include <QGuiApplication> // R88：screens()
#include <QScreen>         // R88：屏几何/displayName
#include <limits>          // R88：NaN 哨兵
#include <algorithm>
#include <cmath>

namespace {

QDir dataDir()
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    if (!d.exists())
        d.mkpath(".");
    return d;
}

QJsonObject readJson(const QString& name)
{
    QFile f(dataDir().filePath(name));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

// 原子落盘。直接 Truncate 覆盖的话，进程在写到一半被杀（崩溃/断电/任务管理器结束）
// 会留下半截 JSON——而 settings.json 是全部设置的唯一真值源，读回时
// QJsonDocument::fromJson 失败会静默返回空对象，等于用户设置全丢。
// R95（O-03）：旧实现 remove+rename 之间崩溃会连旧文件一起丢；改用 QSaveFile
// （wp::writeJsonFile），commit() 才原子替换目标。
void writeJson(const QString& name, const QJsonObject& o)
{
    wp::writeJsonFile(dataDir().filePath(name), o);
}

} // namespace

PlayerController::PlayerController(QObject* parent)
    : QObject(parent)
{
    player_.set_frame_callback([this](const uint8_t* rgb, int w, int h, double /*pts*/) {
        // 非 YUV420P 走 RGB 路径（QML Image），GPU item 休眠
        if (renderMode_.exchange(0) != 0)
            emit renderModeChanged();
        video_sink_.publish(rgb, w, h);
        emit frameReady();
        emit positionChanged();
        updateSubtitle(player_.position()); // R3：视频线程上换字幕行
    });
    player_.set_yuv_callback([this](const uint8_t* const yuv[3], const int stride[3],
                                    int w, int h, double pts) {
        // YUV420P → GPU 直渲（R5），RGB provider 不再更新
        if (renderMode_.exchange(1) != 1)
            emit renderModeChanged();
        Q_UNUSED(pts)
        if (rhiItem_)
            rhiItem_->presentYuv(yuv, stride, w, h, player_.hdrMode(), player_.maxLum(),
                          player_.colorMatrix(), player_.fullRange());
        emit positionChanged();
        updateSubtitle(player_.position());
    });
    player_.set_eof_callback([this] {
        // 本回调跑在音频解码线程上，必须排队切回主线程再换片（变异验证 M3：
        // 直接换片会让音频线程 join 自己 → std::system_error，进程 abort）
        // R92：把"当前打开世代"一起带进队列。EOF 通知与用户 seek/换片存在竞态：
        // EOF 排队的瞬间用户拖了进度条，PlayerController::seek 会 open() 重开文件，
        // 队列里的旧 onEof 随后执行会把刚打开的新片当成"播完"跳下一集。
        const uint64_t gen = player_.openGeneration();
        QMetaObject::invokeMethod(this, [this, gen] {
            if (gen != player_.openGeneration() || !player_.is_open()) {
                fprintf(stderr, "[eof] 过期通知（世代 %llu -> %llu, open=%d），丢弃\n",
                        (unsigned long long)gen,
                        (unsigned long long)player_.openGeneration(),
                        (int)player_.is_open());
                return;
            }
            emit playbackFinished();
            onEof(); // M5：播放列表连播
        }, Qt::QueuedConnection);
    });
    player_.set_subtitle_callback([this](double s, double e, const std::string& t) {
        // R4：内挂字幕回调在 demux 线程 → 排队到主线程改 internalSubs_
        //（与视频线程的 updateSubtitle 读同一把锁互斥）
        QMetaObject::invokeMethod(this, [this, s, e, t] {
            {
                std::lock_guard<std::mutex> lk(subMu_);
                internalSubs_.push_back({s, e, QString::fromStdString(t)});
                // 第八轮 review：原来是"只留最近 60 条"。60 条对白≈2 分钟，长片往回拖/倍速回看时
                // 更早的字幕已被挤出缓存 → 内挂字幕整段消失，而 UI 仍显示"已载入"。
                // 改成按**时间窗**裁剪：只丢比当前位置早 120s 以上的条目（回看 2 分钟够用），
                // 条数上限放到 2000 兜底（防御异常片源刷爆内存）。
                const double keepFrom = player_.position() - 120.0;
                while (!internalSubs_.empty() && internalSubs_.front().end < keepFrom)
                    internalSubs_.erase(internalSubs_.begin());
                while (internalSubs_.size() > 2000)
                    internalSubs_.erase(internalSubs_.begin());
            }
#ifdef HAVE_LIBASS
            // R25：内挂字幕同样要进 libass。否则 GPU 字幕层一旦接管（subtitleGpuActive），
            // QML 文本层会被隐藏，而 libass 的 track 是空的 —— 内挂字幕整块消失（实测
            // mov_text 与 subrip 两种内挂格式都会）。外挂优先的口径在函数内部判断。
            feedInternalSubToAss(s, e, t);
#endif
            emit positionChanged(); // 触发一次重取（长字幕静置时画面帧也在刷，冗余无害）
        }, Qt::QueuedConnection);
    });
    // R19：弹幕状态转发（DanmakuClient 的信号在主线程）
    connect(&danmaku_, &DanmakuClient::matchResult, this,
            [this](const QString& anime, const QString& ep, bool ok) {
        emit danmakuStatus(ok ? QString("匹配: %1 %2").arg(anime, ep)
                              : QString("弹幕匹配失败（检查 AppId/Secret）"));
    });
    connect(&danmaku_, &DanmakuClient::danmakuReady, this, [this](int n) {
        dmIdx_ = 0;
        emit danmakuStatus(QString("弹幕已加载 %1 条").arg(n));
    });
    // 弹幕时间轴推进：对照播放位置逐条发出（暂停时 position 不动 → 自动停）
    dmTimer_ = new QTimer(this);
    connect(dmTimer_, &QTimer::timeout, this, [this] {
        if (!danmakuEnabled_ || !player_.is_open())
            return;
        const auto& list = danmaku_.danmaku();
        const double pos = player_.position();
        // 第七轮 review：回退重扫不能受 dmIdx_ < size 限制——播到超过最后一条后 dmIdx_ 已等于 size，
        // 之后往回拖就永远进不了这个分支，整片再无弹幕（而状态栏仍显示"已加载 N 条"）。
        // 条件本身也不需要"下一条还没到"这层优化：while 的判据已足够
        while (dmIdx_ > 0 && list[dmIdx_ - 1].t > pos)
            --dmIdx_;
        while (dmIdx_ < list.size() && list[dmIdx_].t <= pos) {
            const auto& d = list[dmIdx_];
            // 模式分类放在 C++ 侧（QML 不重复实现这套约定）。高级/代码弹幕（7/8）
            // 需要脚本引擎，本版不渲染，直接丢弃而不是让 QML 猜该怎么画。
            const auto kind = core::DanmakuFilter::classify(d.mode);
            // pos - d.t < 10 用于跳过 seek 越过的老弹幕；
            // R26 起再按屏蔽词过滤 —— 过滤刻意放在**发送侧**而不是拉取侧，
            // 这样改屏蔽词能立刻生效，不需要重新向弹幕源请求一遍
            if (kind != core::DanmakuMode::Unsupported
                && pos - d.t < 10.0
                && !core::DanmakuFilter::isBlocked(d.text.toStdString(), dmBlockList_))
                emit danmakuLine(d.text, d.color, (int)kind); // 分类值供 QML 分轨道池
            ++dmIdx_;
        }
    });
    dmTimer_->start(100);

    // R27：设备热插拔轮询。SDL 的音频设备事件只有在主线程 poll 时才派发，
    // 而本进程没有 SDL 事件循环（窗口归 Qt），所以由这个定时器代劳。
    // 500ms 足够——插拔是低频人工操作；顺带让设置页在未播放时也能刷新设备列表
    audioDevTimer_ = new QTimer(this);
    connect(audioDevTimer_, &QTimer::timeout, this, [this] {
        const unsigned ev = player_.pump_audio_device_events();
        if (ev == 0)
            return;
        if (ev & core::AudioOutput::kDevicesChanged)
            refreshAudioDevices();
        if (ev & core::AudioOutput::kCurrentRemoved) {
            // 正在用的设备被拔出：切回系统默认，否则后续写入会静默失败（听起来就是"没声了"）
            fprintf(stderr, "[audio] 当前输出设备已被移除，自动切回系统默认\n");
            std::string err;
            if (player_.switch_audio_device("", &err)) {
                audioDevice_.clear();
                audioStatus_ = QStringLiteral("输出设备已被拔出，已切回系统默认");
            } else {
                audioStatus_ = QStringLiteral("输出设备已被拔出，切默认失败：%1")
                                   .arg(QString::fromStdString(err));
            }
            syncAudioConfigToPlayer();
            emit audioSettingsChanged();
        }
    });
    audioDevTimer_->start(500);

    loadState(); // R2：启动恢复设置
    // R44：启动后台预清理预览缓存（singleShot 排到事件循环，不拖慢启动）
    QTimer::singleShot(5000, this, [this] { enforcePreviewCacheLimit(); });

    // R49：播放历史统计——10s 心跳累积观看时长（暂停不计时），stats.json 落盘走
    // readJson/writeJson 原子模式（与 resume.json 同构）。全本地数据，无网络上报
    stats_ = readJson("stats.json");
    statsTimer_ = new QTimer(this);
    statsTimer_->setInterval(10000);
    connect(statsTimer_, &QTimer::timeout, this, &PlayerController::statsHeartbeat);
    statsTimer_->start();
    // R73：防休眠单点重算——stateChanged 发射点遍布 GUI/解码线程（EOF 回调），
    // QueuedConnection 汇聚到 GUI 线程执行（SetThreadExecutionState 是 per-thread
    // 语义，置位与清除必须同线程；DirectConnection 会跨线程错乱）
    connect(this, &PlayerController::stateChanged, this,
            &PlayerController::updateSleepPrevention, Qt::QueuedConnection);
    // R79：片尾提示检查——positionChanged 由视频线程发射，auto 连接自动落队列到
    // GUI 线程执行（animationExported toast 也因此安全）
    connect(this, &PlayerController::positionChanged, this,
            &PlayerController::checkOutroNotice);
#ifdef HAVE_LIBASS
    // R25：libass 渲染器。放在 loadState() 之后才能把持久化的 subScale_/subOffsetY_ 一并应用。
    // 字体走 Windows 字体目录 + 自动挑一个中文可用的兜底字体（provider=NONE 时兜底字体必填）。
    assRen_ = std::make_unique<AssRenderer>();
    if (assRen_->ready()) {
        assRen_->setFonts("C:\\Windows\\Fonts", std::string(), std::string());
        assRen_->setScale(subScale_);
        // 第七轮 review：双语字幕的间距/次行颜色也是 loadState 读回来的持久化项，这里必须灌进渲染器——
        // 否则重启后"存了双语间距 20px"对 libass 完全不生效（assHeader 不生成 Sub2 样式）
        assRen_->setBilingual(subBilingualGap_, subSecondColorAss());
        // 偏移不在这里设：它的量纲要按视频显示区高度换算，而此时 attachRhiItem 还没发生
        // （统一由 updateAssSubtitle 下发，见那里的注释）
        fprintf(stderr, "[ass] libass %d 就绪，特效字幕走 GPU 叠加层\n", ass_library_version());
    } else {
        fprintf(stderr, "[ass] libass 初始化失败，字幕回退纯文本路径\n");
    }
#endif
}

void PlayerController::loadState()
{
    const auto s = readJson("settings.json").toVariantMap();
    if (s.contains("volume"))
        volume_ = s.value("volume").toFloat();
    volume_ = std::clamp(volume_, 0.0f, 1.0f);
    player_.set_audio_volume(volume_);
    if (s.contains("speed")) {
        speed_ = std::clamp(s.value("speed").toFloat(), 0.25f, 4.0f);
        // open 前设置 → pending_speed_ 机制，open 成功后自动生效
        player_.set_playback_speed(speed_);
    }
    winW_ = s.value("width").toInt();
    winH_ = s.value("height").toInt();
    recent_ = s.value("recent").toStringList();
    // R17：字幕样式记忆
    if (s.contains("subScale"))
        subScale_ = std::clamp(s.value("subScale").toDouble(), 0.5, 3.0);
    if (s.contains("subOffsetY"))
        subOffsetY_ = std::clamp(s.value("subOffsetY").toInt(), -200, 400);
    // R45：恢复双语叠放
    if (s.contains("subBilingualGap"))
        subBilingualGap_ = std::clamp(s.value("subBilingualGap").toInt(), 0, 60);
    if (s.contains("subSecondColor"))
        subSecondColor_ = s.value("subSecondColor").toString();
    // R18：设置页项
    if (s.contains("hwDecode"))
        hwDecode_ = s.value("hwDecode").toBool();
    if (s.contains("loopPlaylist"))
        loopPlaylist_ = s.value("loopPlaylist").toBool();
    player_.set_hw_decode(hwDecode_);
    // R29：画面调节（加载后由构造尾部的 applyVideoAdjust 应用到 rhiItem_）
    if (s.contains("videoBrightness"))
        videoBrightness_ = std::clamp(s.value("videoBrightness").toDouble(), -1.0, 1.0);
    if (s.contains("videoContrast"))
        videoContrast_ = std::clamp(s.value("videoContrast").toDouble(), 0.0, 2.0);
    if (s.contains("videoSaturation"))
        videoSaturation_ = std::clamp(s.value("videoSaturation").toDouble(), 0.0, 2.0);
    if (s.contains("videoTemp"))
        videoTemp_ = std::clamp(s.value("videoTemp").toDouble(), -1.0, 1.0);
    // R19：弹幕配置（AppId/Secret 不落库文件，仅内存态+settings）
    if (s.contains("danmakuEnabled"))
        danmakuEnabled_ = s.value("danmakuEnabled").toBool();
    // R32：恢复收藏集合
    if (s.contains("favorites")) {
        favorites_.clear();
        for (const auto& v : s.value("favorites").toJsonArray())
            favorites_.insert(v.toString());
    }
    // R35：恢复键位表
    if (s.contains("hotkeys")) {
        hotkeys_.clear();
        const auto hk = s.value("hotkeys").toJsonObject();
        for (auto it = hk.begin(); it != hk.end(); ++it)
            hotkeys_.insert(it.key(), it.value().toString());
    }
    // R95（O-01）：恢复全局热键（存的是"期望绑定"；窗口就绪后由 reapplyGlobalHotkeys
    // 真正 RegisterHotKey。只认两个合法 action，手改 settings.json 塞别的键没用）
    if (s.contains("globalHotkeys")) {
        globalHotkeys_.clear();
        const auto gh = s.value("globalHotkeys").toJsonObject();
        for (auto it = gh.begin(); it != gh.end(); ++it) {
            if (it.key() == "pause" || it.key() == "next")
                globalHotkeys_.insert(it.key(), it.value().toString());
        }
    }
    // R39：恢复主题
    if (s.contains("themeLight"))
        themeLight_ = s.value("themeLight").toBool();
    if (s.contains("accentColor"))
        accentColor_ = s.value("accentColor").toString();
    // R40：恢复语言
    if (s.contains("langEn"))
        langEn_ = s.value("langEn").toBool();
    // R46：恢复响度归一化（open 时 apply_tempo/open 建图自然生效）
    if (s.contains("loudnorm"))
        player_.setLoudnorm(s.value("loudnorm").toBool());
    if (s.contains("loudnormI"))
        player_.setLoudnormI(s.value("loudnormI").toInt());
    // R26：弹幕体验设置（范围与 setter 保持一致，落盘值被手改过也不会越界）
    if (s.contains("dmScale"))
        dmScale_ = std::clamp(s.value("dmScale").toDouble(), 0.5, 2.0);
    if (s.contains("dmOpacity"))
        dmOpacity_ = std::clamp(s.value("dmOpacity").toDouble(), 0.1, 1.0);
    if (s.contains("dmAreaPercent"))
        dmAreaPercent_ = std::clamp(s.value("dmAreaPercent").toInt(), 10, 100);
    if (s.contains("dmMaxOnScreen"))
        dmMaxOnScreen_ = std::clamp(s.value("dmMaxOnScreen").toInt(), 1, 300);
    if (s.contains("dmAvoidSubtitle"))
        dmAvoidSubtitle_ = s.value("dmAvoidSubtitle").toBool();
    if (s.contains("dmBlockWords"))
        dmBlockWords_ = s.value("dmBlockWords").toString();
    // 词表在装载时解析一次（与 setDanmakuBlockWords 同口径）
    dmBlockList_ = core::DanmakuFilter::parseWords(dmBlockWords_.toStdString());
    if (s.contains("dmAppId")) {
        danmaku_.setAppId(s.value("dmAppId").toString());
        danmaku_.setAppSecret(s.value("dmSecret").toString());
    }
    if (s.contains("dmBaseUrl"))
        danmaku_.setBaseUrl(s.value("dmBaseUrl").toString());

    // R27：音频输出设置。设备名可能已失效（拔了/改名），
    // 打开文件时 AudioOutput 会自动回退系统默认并打印原因，这里不做存在性校验
    if (s.contains("audioDevice"))
        audioDevice_ = s.value("audioDevice").toString();
    if (s.contains("audioOutRate")) {
        const int r = s.value("audioOutRate").toInt();
        // 与 core::resolveOutRate 同口径：0 或超界 = 跟随源。
        // 落盘的 JSON 是手可改的，非法值必须在这里就挡掉
        audioOutRate_ = (r < core::kMinOutRate || r > core::kMaxOutRate) ? 0 : r;
    }
    if (s.contains("audioResampler"))
        audioResampler_ = core::parseResampler(s.value("audioResampler").toString().toStdString());
    if (s.contains("audioSoxrPrecision"))
        audioPrecision_ = core::clampPrecision(s.value("audioSoxrPrecision").toDouble());
    if (s.contains("smartSort")) // R55：智能排序开关读回
        smart_sort_ = s.value("smartSort").toBool();
    if (s.contains("subDelay")) // R57：字幕时间轴偏移读回（±60s 合理范围）
        subDelay_ = std::clamp(s.value("subDelay").toDouble(), -60.0, 60.0);
    if (s.contains("audioDelay")) // R58：音轨延迟读回（±5s 合理范围）
        player_.set_audio_delay(s.value("audioDelay").toDouble());
    if (s.contains("snapshotFormat")) // R68：截图格式读回（非法值回落 png）
        snapshot_format_ = s.value("snapshotFormat").toString() == "jpg" ? "jpg" : "png";
    if (s.contains("snapshotQuality"))
        snapshot_quality_ = std::clamp(s.value("snapshotQuality").toInt(), 1, 99);
    if (s.contains("spectrumEnabled")) // R69：频谱开关读回
        spectrum_enabled_ = s.value("spectrumEnabled").toBool();
    if (s.contains("aspectMode")) // R72：显示比例读回（0~3 合法域，越界回落适应源）
        aspect_mode_ = std::clamp(s.value("aspectMode").toInt(), 0, 3);
    if (s.contains("preventSleep")) // R73：防休眠开关读回
        prevent_sleep_ = s.value("preventSleep").toBool();
    if (s.contains("burstFrames")) // R74：连拍最近参数读回（clamp 域与内核一致）
        burst_frames_ = std::clamp(s.value("burstFrames").toInt(), 2, 30);
    if (s.contains("burstFps"))
        burst_fps_ = std::clamp(s.value("burstFps").toDouble(), 1.0, 24.0);
    if (s.contains("skipIntroOutro")) // R79：跳过片头片尾开关读回
        skip_intro_outro_ = s.value("skipIntroOutro").toBool();
    if (!skip_intro_outro_) stopBlackScan(); // 导入设置关闭预扫时也要立即取消
    if (s.contains("subPreset")) // R85：当前预设名读回（预设本体在 presets.json，改名/删除自洽）
        active_preset_ = s.value("subPreset").toString();
    syncAudioConfigToPlayer();
    refreshAudioDevices();
    // R95（O-01）：构造期 hotkeyHwnd_ 还是 0，此处是 no-op；settings 导入后 loadState
    // 会重新走到这里，热键立即按新配置重注册
    reapplyGlobalHotkeys();
}

bool PlayerController::open(const QString& path)
{
    stashPosition(); // R2：换片前记住上一个文件的位置
    // R92：旧片的黑帧预扫必须在这里就停——player_.open() 内部会 stop() 旧管线，
    // 但 ffmpeg 预扫是独立进程，不随内核停；不杀就会在换片后继续抢磁盘扫旧文件
    stopBlackScan();
    std::string err;
    if (!player_.open(path.toStdString(), &err)) {
        error_ = QString::fromStdString(err);
        emit errorOccurred(error_);
        emit stateChanged();
        return false;
    }
    // 短片可能在界面完成字幕匹配前就读完，续播目标必须先于读包线程生效。
    const double rp = resumePosition(path);
    const bool resume = rp > 5.0 && rp < player_.duration() - 5.0;
    clearInternalSubs();
    const bool started = resume ? player_.startAt(rp) : player_.start();
    if (!started) {
        error_ = QStringLiteral("无法启动播放");
        emit errorOccurred(error_);
        emit stateChanged();
        return false;
    }
    currentPath_ = path;
    // 不变量：current_ 永远指向正在播的条目。单开列表外文件时置 -1，
    // 否则该片 EOF 会拿陈旧 current_ 去连播旧列表的"下一集"（第五轮 review 发现）
    // 第七轮 review：改用 indexOf 统一赋值——原写法只在"不在列表"时置 -1；若打开的是列表内
    // 但非当前项的条目，current_ 会停在旧值，EOF 时连播到错误的下一条
    current_ = playlist_.indexOf(path);
    // 第八轮 review：流偏好是"按片"状态，换片必须回到"自动"。原实现 audioPref_/subPref_ 只在
    // switchAudioTrack/switchSubtitleTrack 里写、从不清零 → 上一部选了流 2 或关掉内挂字幕后，
    // 下一部（哪怕只有一条音轨）仍按旧流号开，命中 AVERROR 直接把音频/字幕判成"无"。
    audioPref_ = -1;
    subPref_ = -1;
    cancelShutdownCountdown(); // R59：用户开了新片 = 反悔了，撤掉倒数
    chapter_marks_.clear(); // R75：章节标记是会话级，换片即清空（头文件注释的承诺）
    // 第七轮 review：A-B 循环与片段起止点也是"按片状态"。内核 close() 会重置自己那份
    //（VideoPlayer::close 里 loop_a_/loop_b_ = -1），桥接侧不重置就与内核分叉：
    // 换片后 Ctrl+L 第一次按走的是"清除"分支（loopB_ 还是旧片的值），
    // Ctrl+E 会拿旧片的时间戳去截新片 —— 导出成功、内容是错的
    if (loopA_ >= 0 || loopB_ >= 0) {
        loopA_ = loopB_ = -1.0;
        player_.setLoopAB(-1.0, -1.0);
        emit loopChanged();
    }
    if (clipStart_ >= 0 || clipEnd_ >= 0) {
        clipStart_ = clipEnd_ = -1.0;
        emit clipChanged();
    }
    pushRecent(path);
    // R49：打开即计一次播放（心跳只累积时长，次数在此记录）
    {
        const QString key = QDir::toNativeSeparators(path);
        QJsonObject e = stats_.value(key).toObject();
        e.insert("count", e.value("count").toInt() + 1);
        e.insert("last", (qint64)QDateTime::currentSecsSinceEpoch());
        stats_.insert(key, e);
        saveStats();
        ++statsVersion_;
        emit statsChanged(); // R93：统计榜 model 重算
    }
    danmaku_.matchAndFetch(path); // R19：自动匹配弹幕
    loadBookmarksFor(path); // R37：恢复本书签列表
    dmIdx_ = 0;
    // R3：字幕自动加载；R31 升级为同目录扫描——
    // 1) 完全同名（Video.ass/.ssa/.srt，ass 优先） 2) 近似名（Video.chs.srt 等带语言后缀）
    // 近似名按语言优先级排序：简中 > 繁中 > 双语 > 英文 > 其他
    {
        const QFileInfo fi(path);
        QDir dir = fi.dir();
        const QString base = fi.completeBaseName();
        const QStringList exts = { "ass", "ssa", "srt" };
        QString best;
        int bestScore = -1;
        // 语言后缀评分（越大越优先）
        auto langScore = [](const QString& nameLower) {
            if (nameLower.contains(".chs") || nameLower.contains(".sc") || nameLower.contains(".gb"))
                return 5; // 简中
            if (nameLower.contains(".cht") || nameLower.contains(".tc") || nameLower.contains(".big5"))
                return 4; // 繁中
            if (nameLower.contains(".chs&eng") || nameLower.contains(".双语"))
                return 6; // 双语最优
            if (nameLower.contains(".zh") || nameLower.contains(".chi"))
                return 3;
            if (nameLower.contains(".eng") || nameLower.contains(".en."))
                return 2;
            return 1; // 无标注：兜底
        };
        for (const QFileInfo& sub : dir.entryInfoList(QDir::Files)) {
            const QString n = sub.fileName();
            if (!n.startsWith(base + ".", Qt::CaseInsensitive))
                continue; // 只看 Video.* 前缀（同名或同名.语言后缀）
            const QString ext = sub.suffix().toLower();
            if (!exts.contains(ext))
                continue;
            // 同名直接最高分；近似名按语言评分（同分时 ass > ssa > srt，靠 exts 顺序保底）
            int score = (n.compare(base + "." + ext, Qt::CaseInsensitive) == 0)
                ? 100 : langScore(n.toLower());
            if (score > bestScore) {
                bestScore = score;
                best = sub.absoluteFilePath();
            }
        }
        if (!best.isEmpty())
            loadSubtitle(best);
        else
            loadSubtitle(QString()); // 无外挂字幕：清空当前字幕（原同名逻辑兜底行为）
    }
    if (resume)
        emit resumedAt(rp);
    // R79：黑帧预扫（开关开着才实际扫）。必须在续播 seek 之后——缓存命中是同步
    // applyBlackResult，排在前面会被续播 seek 覆盖（续播点在片头内时又落回黑段）
    startBlackScan(path);
    emit tracksChanged();
    notifyAudioStateAfterOpen(); // R27：设备实际率/设备名要 open 后才确定，须显式通知
    emit stateChanged();
    return true;
}

void PlayerController::notifyAudioStateAfterOpen()
{
    refreshAudioDevices(); // 设备可能因"配置的设备不存在"回退默认 → 列表/当前名都可能变
    emit audioSettingsChanged();
}

void PlayerController::seek(double sec)
{
    // R34：直播流不可拖动（无时长无起点，seek 语义不存在）
    if (player_.isLive() || !std::isfinite(sec))
        return;
    // finished() 表示读包已结束，解码队列可能尚未播空。重开后先登记目标再启动。
    if (player_.finished() && !currentPath_.isEmpty()) {
        std::string err;
        if (!player_.open(currentPath_.toStdString(), &err, audioPref_, subPref_)) {
            error_ = QString::fromStdString(err);
            emit errorOccurred(error_);
            emit stateChanged();
            return;
        }
        clearInternalSubs();
        const double dur = player_.duration();
        const double target = dur > 0 ? std::clamp(sec, 0.0, std::max(0.0, dur - 0.1)) : std::max(0.0, sec);
        if (!player_.startAt(target)) {
            error_ = QStringLiteral("无法从指定位置重新播放");
            emit errorOccurred(error_);
            emit stateChanged();
            return;
        }
        emit tracksChanged();
        notifyAudioStateAfterOpen();
        emit stateChanged();
        return;
    }
    player_.seek(sec);
    emit positionChanged();
}

void PlayerController::play()
{
    // 第八轮 review：EOF 后解码线程已退出（finished()），setPaused(false) 只是解一个没人等的谓词，
    // 画面不会回来。这里复用 seek() 的"重开文件后跳到当前位置"路径（0.1s 内由此处补跳）。
    if (player_.finished() && !currentPath_.isEmpty()) {
        seek(player_.position());
        return;
    }
    player_.setPaused(false);
    emit stateChanged();
}
void PlayerController::pause() { player_.setPaused(true); emit stateChanged(); }
void PlayerController::togglePause()
{
    player_.setPaused(!player_.is_paused());
    emit stateChanged();
}

void PlayerController::setVolume(float v)
{
    v = std::clamp(v, 0.0f, 1.0f);
    volume_ = v;
    player_.set_audio_volume(v);
}

void PlayerController::setSpeed(float s)
{
    s = std::clamp(s, 0.25f, 4.0f);
    speed_ = s;
    player_.set_playback_speed(s);
}

// ---- 播放列表（M5）----

// ---- R55：播放列表智能排序 ----
// 自然排序：QCollator numericMode 把 "S2E10" 与 "S2E9" 当数字比较（字典序会
// 把 10 排在 9 前），剧名-季-集的常见命名（Show S01E02 / Show 1x02 / Show 2）
// 无需手写正则拆段即可正确归组。手动拖拽顺序（moveInPlaylist）仍优先——
// 排序只在"批量入列"和"开关切换"时应用一次，不覆盖用户的整理结果
void PlayerController::setSmartSort(bool on)
{
    if (smart_sort_ == on)
        return;
    smart_sort_ = on;
    saveAllState(); // settings.json 持久化（loadState 读回）
    emit settingsChanged();
    if (!smart_sort_ || playlist_.isEmpty())
        return;
    // 开启时对现有列表重排（正在播的条目跟随移动，current_ 同步修正）
    const QString cur = currentIndex() >= 0 ? playlist_[current_] : QString();
    QCollator col;
    col.setNumericMode(true);
    col.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(playlist_.begin(), playlist_.end(),
              [&col](const QString& a, const QString& b) { return col.compare(a, b) < 0; });
    current_ = playlist_.indexOf(cur); // 找不到（被去重？）才回 -1，正常恒命中
    emit playlistChanged();
}

void PlayerController::addToPlaylist(const QStringList& paths)
{
    bool added = false;
    for (const QString& p : paths) {
        const QString local = p.startsWith("file://") ? QUrl(p).toLocalFile() : p;
        if (!local.isEmpty() && !playlist_.contains(local)) {
            playlist_.append(local);
            added = true;
        }
    }
    // R55：批量入列（文件夹监视/整目录）后按自然序重排一次；单个追加不打乱手动整理
    if (added && smart_sort_ && paths.size() > 1) {
        const QString cur = current_ >= 0 ? playlist_[current_] : QString();
        QCollator col;
        col.setNumericMode(true);
        col.setCaseSensitivity(Qt::CaseInsensitive);
        std::sort(playlist_.begin(), playlist_.end(),
                  [&col](const QString& a, const QString& b) { return col.compare(a, b) < 0; });
        current_ = playlist_.indexOf(cur);
    }
    emit playlistChanged();
    // 尚未在播：列表来文件就直接开第一集。
    // 第七轮 review：current_ < 0 有两种含义（"单开列表外文件" / "还没开播"），必须用 currentPath_
    // 区分——正在单开一个列表外文件时把文件加进列表，不该抢播列表第 0 项。
    // 资源管理器多选打开正是这条路径：open(第1个) 后 addToPlaylist(其余)
    if (current_ < 0 && currentPath_.isEmpty() && !playlist_.isEmpty())
        playAt(0);
}

// R32：拖拽排序——条目从 from 移到 to（QML ListView 的 DropArea 语义：to 是插入位置）。
// 正在播的条目被移动时同步修正 current_，保证"下一集"语义跟随条目而不是索引位置。
bool PlayerController::moveInPlaylist(int from, int to)
{
    if (from < 0 || from >= playlist_.size() || to < 0 || to > playlist_.size() || from == to)
        return false;
    if (to > from)
        --to; // 抽出元素后，后半段的插入索引要左移一位
    const QString item = playlist_.takeAt(from);
    playlist_.insert(to, item);
    // 修正当前播放指针：正在播的条目还在列表里就跟它走（条目被拖走时"下一集"语义跟随）
    const QString playingPath = currentFilePath();
    if (!playingPath.isEmpty())
        current_ = playlist_.indexOf(playingPath);
    else if (current_ == from)
        current_ = to;
    emit playlistChanged();
    return true;
}

// R32：收藏切换——收藏的条目在列表中置顶分组（收藏区在前，组内按原顺序）。
// 置顶通过重排 playlist_ 实现，current_ 跟住正在播的条目。
bool PlayerController::toggleFavorite(const QString& path)
{
    const QString p = path.startsWith("file://") ? QUrl(path).toLocalFile() : path;
    if (p.isEmpty())
        return false;
    const bool nowFav = !favorites_.contains(p);
    if (nowFav)
        favorites_.insert(p);
    else
        favorites_.remove(p);
    // 收藏 → 置顶重排：先按"是否收藏"分两桶，各桶保持原相对顺序
    QStringList favs, rest;
    for (const QString& it : playlist_)
        (favorites_.contains(it) ? favs : rest).append(it);
    if (favs.size() != playlist_.size()) { // 有变化才重排
        const QString playingPath = currentFilePath();
        playlist_ = favs + rest;
        if (!playingPath.isEmpty())
            current_ = playlist_.indexOf(playingPath);
        emit playlistChanged();
    }
    // R93：星标绑定的是 isFavorite(path)（无 NOTIFY）。无论是否触发重排都要通知，
    // 否则"收藏已在列表里的条目但顺序没变"时星标不亮。
    ++favoritesVersion_;
    emit favoritesChanged();
    return nowFav;
}

// R32：文件夹监视——整目录入列后调用；目录里新增视频文件时自动追加进列表。
// watcher 生命周期随 controller；重复调用切目录（先移除旧监听）。
void PlayerController::watchFolder(const QString& dir)
{
    if (!watcher_) {
        watcher_ = new QFileSystemWatcher(this);
        connect(watcher_, &QFileSystemWatcher::directoryChanged, this,
                [this](const QString& d) {
                    const auto files = lsDir(d,
                        { ".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".ts" });
                    // 第八轮 review：原来是"只追加、不删除"——目录里删掉/重命名的文件仍留在列表里，
                    // 连播到它时 open 直接失败停在原地。改成对**当前目录来源**的条目做全量 diff：
                    // 新增的追加，已消失的移除（只动本目录下的条目，不动用户从别处拖进来的）。
                    const QString dirNorm = QDir::toNativeSeparators(d);
                    QStringList dropped;
                    for (const QString& it : playlist_) {
                        if (QDir::toNativeSeparators(QFileInfo(it).absolutePath()) != dirNorm)
                            continue;
                        if (!files.contains(it))
                            dropped.append(it);
                    }
                    for (const QString& it : dropped)
                        removeFromPlaylist(it);
                    QStringList fresh;
                    for (const QString& f : files)
                        if (!playlist_.contains(f))
                            fresh.append(f);
                    if (!fresh.isEmpty())
                        addToPlaylist(fresh); // 内部会 emit playlistChanged
                });
    }
    const QString local = dir.startsWith("file://") ? QUrl(dir).toLocalFile() : dir;
    if (!watcher_->directories().isEmpty())
        watcher_->removePaths(watcher_->directories());
    if (!local.isEmpty() && QDir(local).exists())
        watcher_->addPath(local); // 目录删除时 QFileSystemWatcher 自行失效，不崩溃
}

void PlayerController::playAt(int index)
{
    if (index < 0 || index >= playlist_.size())
        return;
    if (open(playlist_[index])) {
        current_ = index;
        emit playlistChanged();
        emit stateChanged();
    }
}

void PlayerController::clearPlaylist()
{
    playlist_.clear();
    current_ = -1;
    emit playlistChanged();
}

QStringList PlayerController::lsDir(const QString& dir, const QStringList& exts) const
{
    QDir d(dir);
    if (!d.exists())
        return {};
    QStringList nameFilters;
    for (const QString& e : exts)
        nameFilters << "*" + e;
    // QDir 按名称排序；QML 拿到纯本地路径
    QStringList files;
    for (const QFileInfo& fi : d.entryInfoList(nameFilters, QDir::Files, QDir::Name))
        files << QDir::toNativeSeparators(fi.absoluteFilePath());
    return files;
}

void PlayerController::removeFromPlaylist(const QString& path)
{
    const int idx = playlist_.indexOf(path);
    if (idx < 0)
        return;
    const bool wasCurrent = (idx == current_);
    playlist_.removeAt(idx);
    if (idx < current_)
        --current_;                      // 移除的是前面的条目：当前下标跟着左移
    else if (wasCurrent)
        current_ = playlist_.indexOf(currentPath_); // 在播的正好被移除：按路径重定位（-1 = 不在列表）
    emit playlistChanged();
}

// ---- R2：状态持久化 ----

void PlayerController::pushRecent(const QString& path)
{
    recent_.removeAll(path);
    recent_.prepend(path);
    if (recent_.size() > 10)
        recent_.resize(10);
    emit recentChanged();
}

void PlayerController::clearRecent()
{
    recent_.clear();
    emit recentChanged();
}

void PlayerController::setWindowSize(int w, int h)
{
    winW_ = w;
    winH_ = h;
}

// ---- R88：窗口位置按屏记忆 ----
// 只记 x/y（w/h 走既有 setWindowSize 通道）；屏标识=displayName()（持久字符串，不依赖
// 枚举顺序——按 index 记会在插拔/重排后错屏）。恢复时屏不在或坐标越界（屏外）则回落
// 主屏居中——多屏 DPI 缩放下 QScreen::geometry 已是设备无关像素，直接比对即可
QPointF PlayerController::savedWinPos() const
{
    QSettings s;
    s.beginGroup("window");
    const QString name = s.value("screen").toString();
    for (QScreen* scr : QGuiApplication::screens()) {
        if (scr->name() != name)
            continue;
        const QPointF p = s.value("pos").toPointF();
        // 坐标须落在该屏可见区域内（允许少量边缘溢出 20px 容差）
        const QRect g = scr->geometry();
        if (g.adjusted(-20, -20, 20, 20).contains(p.toPoint()))
            return p;
        break; // 屏在但坐标越界（拔掉副屏前的旧位置）：回落
    }
    const double nan = std::numeric_limits<double>::quiet_NaN();
    return QPointF(nan, nan); // NaN = QML 侧不设置（默认定位）
}

void PlayerController::saveWinPos(qreal x, qreal y, const QString& screenName)
{
    QSettings s;
    s.beginGroup("window");
    s.setValue("screen", screenName);
    s.setValue("pos", QPointF(x, y));
}

QString PlayerController::snapshotsDir() const
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)
           + "/windows-player");
    if (!d.exists())
        d.mkpath(".");
    return d.absolutePath();
}

// ---- R37：书签（按文件存 bookmarks.json，原子写）----
namespace {
QJsonObject readBookmarks()
{
    QFile f(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + "/bookmarks.json");
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}
void writeBookmarks(const QJsonObject& root)
{
    // R95（O-03）：同 writeJson，改 QSaveFile 原子替换
    const QString p = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + "/bookmarks.json";
    wp::writeJsonFile(p, root);
}
}

void PlayerController::loadBookmarksFor(const QString& path)
{
    bookmarks_.clear();
    if (!path.isEmpty()) {
        const QJsonArray arr = readBookmarks().value(QDir::toNativeSeparators(path)).toArray();
        for (const auto& v : arr)
            bookmarks_.append(v.toDouble());
    }
    emit bookmarksChanged();
}

void PlayerController::bookmarkAdd()
{
    if (currentPath_.isEmpty())
        return;
    const double pos = player_.position();
    int at = 0;
    for (; at < bookmarks_.size(); ++at)
        if (bookmarks_.at(at).toDouble() > pos)
            break;
    if (at > 0 && pos - bookmarks_.at(at - 1).toDouble() < 2.0)
        return; // 2s 内去重
    bookmarks_.insert(at, pos);
    QJsonObject root = readBookmarks();
    QJsonArray arr;
    for (const auto& v : bookmarks_)
        arr.append(v.toDouble());
    root.insert(QDir::toNativeSeparators(currentPath_), arr);
    writeBookmarks(root);
    emit bookmarksChanged();
}

void PlayerController::bookmarkRemove(int index)
{
    if (index < 0 || index >= bookmarks_.size() || currentPath_.isEmpty())
        return;
    bookmarks_.removeAt(index);
    QJsonObject root = readBookmarks();
    QJsonArray arr;
    for (const auto& v : bookmarks_)
        arr.append(v.toDouble());
    if (arr.isEmpty())
        root.remove(QDir::toNativeSeparators(currentPath_));
    else
        root.insert(QDir::toNativeSeparators(currentPath_), arr);
    writeBookmarks(root);
    emit bookmarksChanged();
}

void PlayerController::bookmarkJump(int index)
{
    if (index < 0 || index >= bookmarks_.size())
        return;
    seek(bookmarks_.at(index).toDouble());
}

// ---- R37：章节 ----
// [{ "index": 0, "title": "...", "start": 12 }, ...]；无章节返回空列表
QVariantList PlayerController::chaptersList() const
{
    QVariantList out;
    for (const auto& ch : player_.chapters()) {
        QVariantMap e;
        e.insert("index", ch.index);
        e.insert("title", QString::fromStdString(ch.lang));
        e.insert("start", QString::fromStdString(ch.codec).toDouble()); // codec 字段挪作起始秒
        out.append(e);
    }
    return out;
}

int PlayerController::chapterCount() const
{
    return (int)player_.chapters().size();
}

// ---- R86：章节导航 ----
// 当前章 = 起始秒 ≤ position 的最后一章（章节边界即下一章开头）。
// 无章节/未播放返回 -1（QML 高亮判 -1 不点亮）
int PlayerController::currentChapterIndex() const
{
    const double pos = player_.position();
    int cur = -1;
    for (const auto& ch : player_.chapters()) {
        const double start = QString::fromStdString(ch.codec).toDouble();
        if (start <= pos + 0.5)
            cur = ch.index; // chapters() 按序返回，最后命中的就是当前章
        else
            break;
    }
    return cur;
}

// dir=+1 下一章 / -1 上一章。prev 语义（标准播放器）：章内已播 >3s 先回本章开头，
// 再按一次才真正跳上一章——不然"想重听本章"会误跳到上一章
void PlayerController::chapterStep(int dir)
{
    const auto chapters = player_.chapters();
    if (chapters.empty())
        return;
    const double pos = player_.position();
    const int cur = currentChapterIndex();
    if (dir > 0) {
        const int next = cur + 1;
        if (next < (int)chapters.size())
            seek(QString::fromStdString(chapters[next].codec).toDouble());
    } else {
        const double curStart = cur >= 0 ? QString::fromStdString(chapters[cur].codec).toDouble() : 0.0;
        if (cur >= 0 && pos - curStart > 3.0) {
            seek(curStart); // 章内回开头
            return;
        }
        const int prev = cur - 1;
        if (prev >= 0)
            seek(QString::fromStdString(chapters[prev].codec).toDouble());
        else
            seek(0.0); // 已在第一章：回片头
    }
}

// ---- R30：片段截取 v1 ----

void PlayerController::clipMarkStart()
{
    clipStart_ = player_.position();
    if (clipEnd_ >= 0 && clipEnd_ <= clipStart_)
        clipEnd_ = -1.0; // 入点越过旧出点：出点作废重标
    emit clipChanged();
}

void PlayerController::clipMarkEnd()
{
    clipEnd_ = player_.position();
    emit clipChanged();
}

QString PlayerController::clipExport()
{
    if (clipStart_ < 0 || clipEnd_ < 0 || clipEnd_ <= clipStart_)
        return QStringLiteral("请先用 I / O 标记入点和出点（出点需大于入点）");
    if (currentPath_.isEmpty())
        return QStringLiteral("没有正在播放的文件");
    if (clipExporting_)
        return QStringLiteral("已有片段导出任务在进行中，请稍候");

    // 同目录 <原名>_clip_<起>s-<止>s.mp4（v1 固定 mp4 容器，兼容绝大多数源）
    QFileInfo fi(currentPath_);
    const QString out = fi.absolutePath() + "/" + fi.completeBaseName()
        + QStringLiteral("_clip_%1s-%2s.mp4").arg((int)clipStart_).arg((int)clipEnd_);

    // R95（O-10）：流拷贝导出从 GUI 线程同步执行挪到线程池（QtConcurrent::run）——
    // 长片段（流拷贝虽快但仍要读完整段字节）不再卡住界面。结果经 QFutureWatcher
    // 排队回主线程发 clipExported；watcher 以 this 为父随控制器销毁，任务 lambda
    // 只捕获值（不碰 this），控制器先析构也不会悬空。
    const QString in = currentPath_;
    const double start = clipStart_, end = clipEnd_;
    clipExporting_ = true;
    auto* watcher = new QFutureWatcher<core::ClipResult>(this);
    connect(watcher, &QFutureWatcher<core::ClipResult>::finished, this, [this, watcher, out] {
        const core::ClipResult r = watcher->result();
        watcher->deleteLater();
        clipExporting_ = false;
        if (!r.ok)
            emit clipExported(QStringLiteral("导出失败：%1").arg(QString::fromStdString(r.err)));
        else
            emit clipExported(QStringLiteral("已导出：%1").arg(out));
    });
    watcher->setFuture(QtConcurrent::run([in, start, end, out] {
        return core::exportClipStreamCopy(in.toStdString(), start, end, out.toStdString());
    }));
    return QStringLiteral("正在导出片段…（流拷贝）");
}

// R36/R47 共用：ffmpeg.exe 定位（exe 旁 → third_party → PATH 兜底）
QString PlayerController::ffmpegExe() const
{
    const QString app = QCoreApplication::applicationDirPath();
    for (const QString& base : { app, QDir::cleanPath(app + "/../../third_party/ffmpeg/bin") }) {
        const QString p = QDir(base).filePath("ffmpeg.exe");
        if (QFileInfo::exists(p))
            return p;
    }
    return QStringLiteral("ffmpeg.exe");
}

// ---- R47：动图导出（GIF/APNG）----
// 复用 R30 的片段起止点；ffmpeg 子进程重编码（流拷贝出不了动图）。
// GIF 用官方两遍法：先 palettegen 从片段采样生成最优调色板，再 paletteuse 上色——
// 默认单遍的通用调色板在动画面面上色带明显，两遍法是画质与成本的最佳平衡。
// APNG 无调色板概念，单遍直出。quality 档定帧率/宽度：0=12fps/320w，1=15fps/480w，2=24fps/640w。
void PlayerController::exportAnimation(const QString& fmt, int quality)
{
    if (clipStart_ < 0 || clipEnd_ < 0 || clipEnd_ <= clipStart_) {
        emit animationExported(QStringLiteral("请先用 I / O 标记入点和出点"));
        return;
    }
    if (currentPath_.isEmpty()) {
        emit animationExported(QStringLiteral("没有正在播放的文件"));
        return;
    }
    const double dur = clipEnd_ - clipStart_;
    if (dur > 60.0) { // 动图不是视频剪辑：超 60s 基本是误操作，直接拒绝省得占满磁盘
        emit animationExported(QStringLiteral("片段过长（%1s），动图请控制在 60s 内").arg((int)dur));
        return;
    }

    const bool isGif = fmt.compare("gif", Qt::CaseInsensitive) == 0;
    const int fps = quality <= 0 ? 12 : quality == 1 ? 15 : 24;
    const int width = quality <= 0 ? 320 : quality == 1 ? 480 : 640;
    QFileInfo fi(currentPath_);
    const QString out = fi.absolutePath() + "/" + fi.completeBaseName()
        + QStringLiteral("_anim_%1s-%2s.%3").arg((int)clipStart_).arg((int)clipEnd_)
              .arg(isGif ? "gif" : "apng");

    // scale 高度用 -2 保持偶数对齐（sws 要求）；fps 统一 -r；lanczos 高质量缩放
    const QString vf = QStringLiteral("fps=%1,scale=%2:-2:flags=lanczos").arg(fps).arg(width);
    // R94（O-07）：进度提示先于 start() 发出——FailedToStart 若同步回调，顺序才不会倒挂
    emit animationExported(QStringLiteral("导出中…（%1s 片段）").arg((int)dur));
    auto* proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::MergedChannels);

    if (!isGif) {
        // APNG 单遍
        wp::watchProcess(proc, this, [this, proc, out](int code, QProcess::ExitStatus, bool failedStart) {
            proc->deleteLater();
            if (failedStart)
                emit animationExported(QStringLiteral("导出失败：无法启动 ffmpeg（请确认 ffmpeg.exe 存在且未被拦截）"));
            else if (code == 0 && QFile::exists(out))
                emit animationExported(QStringLiteral("已导出：%1").arg(out));
            else
                emit animationExported(QStringLiteral("导出失败（exit %1）").arg(code));
        });
        proc->start(ffmpegExe(), {
            "-y", "-v", "error",
            "-ss", QString::number(clipStart_), "-to", QString::number(clipEnd_),
            "-i", currentPath_,
            "-vf", vf, "-plays", "0", out });
    } else {
        // GIF 两遍法：链式两进程（第一遍调色板完成后再启动第二遍上色）
        const QString palette =
            QDir::temp().filePath(QStringLiteral("wp_palette_%1.png").arg(QCoreApplication::applicationPid()));
        wp::watchProcess(proc, this,
                [this, proc, vf, palette, out](int code, QProcess::ExitStatus, bool failedStart) {
                    proc->deleteLater();
                    if (failedStart) {
                        emit animationExported(QStringLiteral("导出失败：无法启动 ffmpeg（调色板阶段）"));
                        return;
                    }
                    if (code != 0) {
                        emit animationExported(QStringLiteral("调色板生成失败（exit %1）").arg(code));
                        return;
                    }
                    QProcess* p2 = new QProcess(this);
                    p2->setProcessChannelMode(QProcess::MergedChannels);
                    wp::watchProcess(p2, this,
                            [this, p2, out, palette](int c2, QProcess::ExitStatus, bool failedStart2) {
                                p2->deleteLater();
                                QFile::remove(palette); // 调色板是中间产物，用完即弃
                                if (failedStart2)
                                    emit animationExported(QStringLiteral("导出失败：无法启动 ffmpeg（上色阶段）"));
                                else if (c2 == 0 && QFile::exists(out))
                                    emit animationExported(QStringLiteral("已导出：%1").arg(out));
                                else
                                    emit animationExported(QStringLiteral("导出失败（exit %1）").arg(c2));
                            });
                    p2->start(ffmpegExe(), {
                        "-y", "-v", "error",
                        "-ss", QString::number(clipStart_), "-to", QString::number(clipEnd_),
                        "-i", currentPath_,
                        "-i", palette,
                        "-lavfi", vf + " [x]; [x][1:v] paletteuse",
                        out });
                });
        proc->start(ffmpegExe(), {
            "-y", "-v", "error",
            "-ss", QString::number(clipStart_), "-to", QString::number(clipEnd_),
            "-i", currentPath_,
            "-vf", vf + ",palettegen", palette });
    }
}

// ---- R53：精确剪辑（重编码）----
// 硬件编码器探测：ffmpeg -encoders 输出里找 nvenc/qsv/amf，软编 libx264 兜底。
// 结果进程内缓存（首次探测 ~200ms 子进程开销，之后免费）；方法 const 故用
// 函数级 static（C++11 magic static 线程安全）
QString PlayerController::pickVideoEncoder() const
{
    static QString cached;
    static bool probed = false;
    if (probed)
        return cached;
    probed = true;
    QProcess p;
    p.start(ffmpegExe(), { "-hide_banner", "-encoders" });
    if (p.waitForFinished(4000)) {
        const QString out = QString::fromUtf8(p.readAllStandardOutput());
        if (out.contains("h264_nvenc"))       cached = "h264_nvenc"; // N 卡
        else if (out.contains("h264_qsv"))    cached = "h264_qsv";   // Intel 核显
        else if (out.contains("h264_amf"))    cached = "h264_amf";   // A 卡
        else                                  cached = "libx264";
    } else {
        cached = "libx264";
    }
    return cached;
}

// 精确剪辑导出：与流拷贝（R30，快但切点对齐关键帧）互补的帧精确模式。
// 关键语义：-ss 放 -i 前在"重编码"场景下是帧精确的（ffmpeg 2.1+ 会解码并丢弃
// 入点前的帧到精确位置），比 -ss 后置快得多；流拷贝做不到这一点（只能切关键帧）
void PlayerController::exportClipPrecise()
{
    if (clipStart_ < 0 || clipEnd_ < 0 || clipEnd_ <= clipStart_) {
        emit animationExported(QStringLiteral("请先用 I / O 标记入点和出点"));
        return;
    }
    if (currentPath_.isEmpty()) {
        emit animationExported(QStringLiteral("没有正在播放的文件"));
        return;
    }
    QFileInfo fi(currentPath_);
    const QString out = fi.absolutePath() + "/" + fi.completeBaseName()
        + QStringLiteral("_precise_%1s-%2s.mp4").arg((int)clipStart_).arg((int)clipEnd_);
    const QString enc = pickVideoEncoder();

    auto* proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    // R94（O-07）：接 errorOccurred（经 watchProcess）——ffmpeg 起不来时给明确失败提示
    wp::watchProcess(proc, this, [this, proc, out](int code, QProcess::ExitStatus, bool failedStart) {
        proc->deleteLater();
        if (failedStart)
            emit animationExported(QStringLiteral("精确导出失败：无法启动 ffmpeg（请确认 ffmpeg.exe 存在且未被拦截）"));
        else if (code == 0 && QFile::exists(out))
            emit animationExported(QStringLiteral("已导出（精确）：%1").arg(out));
        else
            emit animationExported(QStringLiteral("精确导出失败（exit %1）").arg(code));
    });

    QStringList args = {
        "-y", "-v", "error",
        "-ss", QString::number(clipStart_),
        "-i", currentPath_,
        "-t", QString::number(clipEnd_ - clipStart_),
        "-c:v", enc,
    };
    // 质量参数按编码器分家：软编 CRF（恒定质量），硬编统一码率档（各家 rc 语义不一，取交集）
    if (enc == "libx264")
        args << "-crf" << "20" << "-preset" << "veryfast";
    else
        args << "-b:v" << "8M";
    args << "-c:a" << "aac" << "-b:a" << "192k" << out;
    // R94（O-07）：进度提示先于 start()（FailedToStart 同步回调时顺序不倒挂）
    emit animationExported(
        QStringLiteral("精确导出中…（编码器 %1，重编码慢于流拷贝）").arg(enc));
    proc->start(ffmpegExe(), args);
}

// ---- R56：崩溃离线包一键打 zip ----
// 收集三件套（R51 定义的 dmp + 日志说明 + 版本）打包到桌面，用户直接附件反馈。
// dmp 不存在也照样打包（说明文件里注明"无崩溃记录"）——用户拿不准该不该反馈时
// 不应被"没有 dump"卡住。压缩走 PowerShell Compress-Archive（Win10+ 内置，免依赖）
void PlayerController::exportCrashBundle()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString dmp = QDir(dir).filePath("crash.dmp");
    // 暂存目录：把零散要素归拢成包结构（info.txt + 可选 dmp）
    const QString stage = QDir::temp().filePath(QStringLiteral("wp_crash_%1").arg(QCoreApplication::applicationPid()));
    QDir(stage).removeRecursively();
    QDir().mkpath(stage);
    const QString ver = UpdateChecker::currentVersion();
    const QString info = QStringLiteral(
        "windows-player 崩溃反馈包\n"
        "版本: %1\n"
        "系统: %2\n"
        "打包时间: %3\n"
        "dump: %4\n"
        "复现步骤: <请按时间顺序补记在这里>\n"
        "补充说明: 播放的文件名/网络流地址（脱敏后）、当时正在做的操作\n")
        .arg(ver, QSysInfo::prettyProductName(),
             QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"),
             QFileInfo(dmp).exists() ? "见随附 crash.dmp" : "无崩溃记录（该文件在崩溃时生成）");
    const QString infoPath = QDir(stage).filePath("info.txt");
    { QFile f(infoPath); if (f.open(QIODevice::WriteOnly)) f.write(info.toUtf8()); }
    bool hasDmp = false;
    if (QFileInfo(dmp).exists()) {
        hasDmp = QFile::copy(dmp, QDir(stage).filePath("crash.dmp"));
        // R56 脱敏：minidump 只取 MiniDumpNormal|WithHandleData（R51），本身不含
        // 文件内容堆栈，媒体文件路径可能出现在模块/句柄表里——说明文件里提醒用户
    }

    const QString zip = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation)
        + QStringLiteral("/crash-bundle-%1.zip")
              .arg(QDateTime::currentDateTime().toString("MMdd-HHmmss"));
    auto* proc = new QProcess(this);
    // R94（O-07）：接 errorOccurred——PowerShell 起不来时同样要清暂存目录并给出失败提示
    wp::watchProcess(proc, this, [this, proc, stage, zip, hasDmp](int code, QProcess::ExitStatus, bool failedStart) {
        proc->deleteLater();
        QDir(stage).removeRecursively(); // 暂存目录用完即弃
        if (failedStart)
            emit animationExported(QStringLiteral("打包失败：无法启动 PowerShell（Compress-Archive 不可用）"));
        else if (code == 0 && QFile::exists(zip))
            emit animationExported(QStringLiteral("离线包已生成：%1%2")
                .arg(zip, hasDmp ? "" : QStringLiteral("（无 dump，仅环境说明）")));
        else
            emit animationExported(QStringLiteral("打包失败（exit %1）").arg(code));
    });
    // Compress-Archive 的 Path 含空格 → 交给 powershell -Command 拼引号最稳
    // R94（O-07）：进度提示先于 start()（FailedToStart 同步回调时顺序不倒挂）
    emit animationExported(QStringLiteral("正在打包离线包…"));
    proc->start("powershell", { "-NoProfile", "-Command",
        QStringLiteral("Compress-Archive -Path '%1\\*' -DestinationPath '%2' -Force")
            .arg(stage, zip) });
}

// ---- R60：截图连拍（PNG 序列）----
// 现有单帧截图走 QML grabToImage（GUI 渲染一帧）；连拍 N 帧不能连点 N 次截图，
// 走 ffmpeg 子进程从当前时刻解码 N 帧输出 image2 序列（%02d 编号），画质与
// 单帧截图同源（都是解码后像素，非屏幕抓拍）。帧率参数控制取样密度
//（不是源帧率——连拍的目的是挑构图，密集采样才有得挑）
void PlayerController::burstScreenshot(int frames, double fps)
{
    if (currentPath_.isEmpty()) {
        emit animationExported(QStringLiteral("没有正在播放的文件"));
        return;
    }
    frames = std::clamp(frames, 2, 30);
    fps = std::clamp(fps, 1.0, 24.0);
    const double pos = player_.position();

    QFileInfo fi(currentPath_);
    const QString dir = fi.absolutePath() + "/" + fi.completeBaseName()
        + QStringLiteral("_burst_%1s").arg((int)pos);
    QDir().mkpath(dir); // 序列放独立子目录（N 个文件别扫截图文件夹的兴）
    const QString pattern = dir + "/frame_%02d.png";

    auto* proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    // R94（O-07）：接 errorOccurred——ffmpeg 起不来时不再永远停在「连拍中…」
    wp::watchProcess(proc, this,
            [this, proc, dir, frames](int code, QProcess::ExitStatus, bool failedStart) {
                proc->deleteLater();
                if (failedStart)
                    emit animationExported(QStringLiteral("连拍失败：无法启动 ffmpeg（请确认 ffmpeg.exe 存在且未被拦截）"));
                else if (code == 0 && QDir(dir).exists())
                    emit animationExported(QStringLiteral("已连拍 %1 帧：%2").arg(frames).arg(dir));
                else
                    emit animationExported(QStringLiteral("连拍失败（exit %1）").arg(code));
            });
    // R94（O-07）：进度提示先于 start()（FailedToStart 同步回调时顺序不倒挂）
    emit animationExported(QStringLiteral("连拍中…（%1 帧 @%2fps）").arg(frames).arg(fps));
    proc->start(ffmpegExe(), {
        "-y", "-v", "error",
        "-ss", QString::number(pos), // 重编码场景 -ss 前置即帧精确（R53 同语义）
        "-i", currentPath_,
        "-frames:v", QString::number(frames),
        "-vf", QStringLiteral("fps=%1").arg(fps),
        pattern }); // PNG 无损，无质量参数可言（-q:v 只对有损编码器生效）
}

// ---- R65：播放列表媒体信息列（惰性探测）----
// 大列表逐条 ffprobe 不可接受（几百条 × ~200ms 子进程），方案：delegate 可见时才
// 发起探测（QML Component.onCompleted 调本函数），结果进程内缓存 + 代数计数刷 QML。
// ffprobe 输出 csv（duration|width|height）单行，-v error 静默；失败（损坏/探测中
// 退出）留空缓存不重试——下次版本代数变化自然重查
void PlayerController::mediaInfoBrief(const QString& path)
{
    if (path.isEmpty())
        return;
    {
        std::lock_guard<std::mutex> lk(mediaInfoMu_);
        if (mediaInfoCache_.contains(path))
            return; // 已有结果（或已失败留空）——不重复起子进程
        mediaInfoCache_.insert(path, QString()); // 占位防并发重复探测
    }
    auto* proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    // R94（O-07）：接 errorOccurred——ffprobe 起不来时也要落缓存占位（留空）并推进代数，
    // 否则 QML 侧永远不知道这次探测已经结束
    wp::watchProcess(proc, this,
            [this, proc, path](int code, QProcess::ExitStatus, bool failedStart) {
                proc->deleteLater();
                QString brief;
                if (!failedStart && code == 0) {
                    // 第八轮 review：ffprobe -of csv=p=0 对 "format=duration:stream=width,height" 输出的是
                    // **两行**——先是流维度 "640,360"，再是 "30.023000"（format 行）。原实现
                    // 直接 split(',') 只拿到 2 段，`parts.size() >= 3` 恒假 → 整列恒空
                    // （实测 t1/t3/v_only/uhd4k/t3sub 全部 parts=2）。
                    // 改为按行取：有逗号的行 = 宽高，纯数字行 = 时长。
                    const QStringList lines = QString::fromUtf8(proc->readAllStandardOutput())
                                                  .split('\n', Qt::SkipEmptyParts);
                    int w = 0, h = 0;
                    double dur = 0.0;
                    for (const QString& raw : lines) {
                        const QString ln = raw.trimmed();
                        if (ln.isEmpty())
                            continue;
                        const QStringList f = ln.split(',');
                        if (f.size() >= 2) {
                            w = f[0].toInt();
                            h = f[1].toInt();
                        } else {
                            const double d = ln.toDouble();
                            if (d > 0) dur = d;
                        }
                    }
                    if (dur > 0) {
                        const int m = (int)(dur / 60), s = (int)dur % 60;
                        brief = QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QChar('0'));
                        if (w > 0 && h > 0)
                            brief += QStringLiteral(" · %1x%2").arg(w).arg(h);
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(mediaInfoMu_);
                    mediaInfoCache_.insert(path, brief);
                }
                mediaInfoGen_.fetch_add(1);
                emit mediaInfoReady(); // 代数+1 → QML playlistModelVersion 变化触发重查
            });
    // 注意不能用 replace("ffmpeg","ffprobe")：开发环境路径含目录名 ffmpeg
    // （third_party/ffmpeg/bin/ffmpeg.exe）会被一并替换成不存在的 ffprobe 目录
    {
        const QFileInfo ffi(ffmpegExe());
        proc->start(ffi.absolutePath() + "/ffprobe.exe", {
            "-v", "error",
            "-show_entries", "format=duration:stream=width,height",
            "-select_streams", "v:0",
            "-of", "csv=p=0", path });
    }
}

// QML 查询接口：delegate 渲染时取缓存（探测未完成返回空串，占位不闪跳）
QString PlayerController::mediaInfoCached(const QString& path) const
{
    std::lock_guard<std::mutex> lk(mediaInfoMu_);
    return mediaInfoCache_.value(path);
}

// ---- R67：字幕偏移导出（R57 挂账）----
// 把当前外挂 srt 按 subDelay_ 平移后重写落盘（<原名>.shifted.srt，同目录）。
// 用途：用户调好偏移后"固化"进文件，换播放器/分享时无需再调。
// 播放内偏移（subDelay_）语义是"字幕推迟 subDelay_ 秒显示"= 重写时每条时间戳
// +subDelay_；条目取 subs_ 缓存（已过解析/剥标签，与屏幕所见一致）。
// 负平移允许（首条可能 <0，clamp 到 0 与 assTimecode 同语义——srt 无负时间）
QString PlayerController::exportShiftedSrt()
{
    if (subPath_.isEmpty())
        return QStringLiteral("没有已加载的外挂 srt 字幕");
    const double shift = subDelay_;
    if (std::abs(shift) < 0.001)
        return QStringLiteral("时间偏移为 0，无需导出");

    std::vector<core::SubtitleEntry> entries;
    {
        std::lock_guard<std::mutex> lk(subMu_);
        entries = subs_;
    }
    if (entries.empty())
        return QStringLiteral("当前字幕无有效条目");

    // srt 时间戳格式化器（与 ASS 的 h:mm:ss.cc 不同：hh:mm:ss,mmm 三位毫秒）
    auto srtTime = [](double sec) {
        if (!(sec > 0.0))
            sec = 0.0; // 负平移首条 clamp（srt 无负时间）
        const long long ms = (long long)std::llround(sec * 1000.0);
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld,%03lld",
                      ms / 3600000, (ms / 60000) % 60, (ms / 1000) % 60, ms % 1000);
        return std::string(buf);
    };

    QFileInfo fi(subPath_);
    const QString out = fi.absolutePath() + "/" + fi.completeBaseName()
        + QStringLiteral(".shifted%1s.srt").arg(shift >= 0 ? "+" : "").arg(shift, 0, 'f', 1);
    QFile f(out);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QStringLiteral("写入失败：%1").arg(out);
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        f.write(QString::fromStdString(
                    std::to_string(i + 1) + "\n"
                    + srtTime(e.start + shift) + " --> " + srtTime(e.end + shift) + "\n"
                    + e.text + "\n\n")
                    .toUtf8());
    }
    return QStringLiteral("已导出（平移 %1%2s）：%3")
        .arg(shift >= 0 ? "+" : "").arg(shift, 0, 'f', 1).arg(out);
}

// ---- R68：截图格式选项 ----
// QML grabToImage 的 saveToFile 无法控制 JPEG 质量，所以 QImage 交到这里落盘。
// PNG 无损（quality 参数被 QImage 忽略）；JPEG 按持久化质量（1~99）
QString PlayerController::saveSnapshotImage(const QImage& img)
{
    if (img.isNull())
        return QString();
    const QString stamp = QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss");
    const bool jpg = snapshot_format_.compare("jpg", Qt::CaseInsensitive) == 0;
    const QString path = snapshotsDir() + QStringLiteral("/wp_%1.%2").arg(stamp).arg(jpg ? "jpg" : "png");
    if (!img.save(path, jpg ? "JPG" : "PNG", jpg ? snapshot_quality_ : -1))
        return QString();
    return path;
}

void PlayerController::setSnapshotFormat(const QString& f)
{
    const QString v = (f.compare("jpg", Qt::CaseInsensitive) == 0) ? "jpg" : "png";
    if (snapshot_format_ == v)
        return;
    snapshot_format_ = v;
    saveAllState();
    emit settingsChanged();
}

void PlayerController::setSnapshotQuality(int q)
{
    q = std::clamp(q, 1, 99);
    if (snapshot_quality_ == q)
        return;
    snapshot_quality_ = q;
    saveAllState();
    emit settingsChanged();
}

void PlayerController::setSpectrumEnabled(bool on) // R69：频谱可视化开关
{
    if (spectrum_enabled_ == on)
        return;
    spectrum_enabled_ = on;
    saveAllState();
    emit settingsChanged();
}

void PlayerController::setAspectMode(int m) // R72：显示比例（0=适应源 1=16:9 2=4:3 3=拉伸）
{
    m = std::clamp(m, 0, 3);
    if (aspect_mode_ == m)
        return;
    aspect_mode_ = m;
    saveAllState();
    emit settingsChanged();
}

// ---- R73：播放防休眠 ----
// SetThreadExecutionState 是 **per-thread** 语义：置位线程必须就是之后清除的线程，
// 否则 A 线程置的请求没人清。stateChanged 的发射点遍布 GUI 线程与解码线程（EOF 回调），
// 全部经 QueuedConnection 汇聚到 GUI 线程单点执行——跨线程直连会错乱
void PlayerController::updateSleepPrevention()
{
#ifdef Q_OS_WIN
    // "真在播"谓词与 R49 心跳同口径：isPlaying() 是 is_open()，暂停不算在播
    const bool playing = prevent_sleep_ && isPlaying() && !isPaused();
    SetThreadExecutionState(playing
        ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED // 视频：屏幕也别灭
        : ES_CONTINUOUS);                                          // 裸 CONTINUOUS = 清除本线程请求
#endif
}

void PlayerController::setPreventSleep(bool on)
{
    if (prevent_sleep_ == on)
        return;
    prevent_sleep_ = on;
    saveAllState();
    emit settingsChanged();
    updateSleepPrevention(); // 开关即时生效（不必等下一次状态变化）
}

// ---- R74：连拍最近参数（记忆上次值）----
void PlayerController::setBurstFrames(int n)
{
    n = std::clamp(n, 2, 30); // 与 burstScreenshot 内 clamp 同域
    if (burst_frames_ == n)
        return;
    burst_frames_ = n;
    saveAllState();
    emit settingsChanged();
}

void PlayerController::setBurstFps(double f)
{
    f = std::clamp(f, 1.0, 24.0);
    if (std::abs(burst_fps_ - f) < 0.01)
        return;
    burst_fps_ = f;
    saveAllState();
    emit settingsChanged();
}

// ---- R79：自动跳过片头/片尾（黑帧检测）----
void PlayerController::setSkipIntroOutro(bool on)
{
    if (skip_intro_outro_ == on)
        return;
    skip_intro_outro_ = on;
    if (!on) stopBlackScan();
    saveAllState();
    emit settingsChanged();
    // 开启时不回头扫当前片（预扫挂在 open 流程）；下次换片生效
}

// blackdetect 结果缓存（md5 key，同 R36 模式）："introEnd|outroStart"，负数=无黑段
static QString blackCachePath(const QString& path)
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/thumbs/black");
    if (!d.exists())
        d.mkpath(".");
    return d.filePath(QString::fromUtf8(
        QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Md5).toHex().left(16)) + ".txt");
}

// 解析 blackdetect 输出行（black_start:X black_end:Y；stderr 行经 MergedChannels 并入 stdout）。
// head=true 取黑段结束点（片头），false 取起点（片尾）；offset 还原 -ss 窗口的绝对时间
static double parseBlackLine(const QString& out, bool head, double offset)
{
    static const QRegularExpression re(R"(black_start:(\d+\.?\d*) black_end:(\d+\.?\d*))");
    const auto m = re.match(out);
    if (!m.hasMatch())
        return -1.0;
    return (head ? m.captured(2).toDouble() : m.captured(1).toDouble()) + offset;
}

void PlayerController::stopBlackScan()
{
    blackScanPath_.clear(); // 先失效：即使 finished 信号已经在事件队列里，结果也不再应用
    introEnd_ = outroStart_ = -1.0;
    outroNotified_ = false;
    QProcess* old = blackProc_;
    blackProc_ = nullptr;
    wp::cancelScan(old, this);
}

void PlayerController::startBlackScan(const QString& path)
{
    // R92：预扫是"按片"任务——先收掉上一片的进程（头/尾都算），再决定是否开新的。
    // 原来只在成功启动时覆盖 blackProc_，且尾窗口进程从未记账：连按 PgDown 会
    // 同时跑多个 ffmpeg，换片后旧扫描仍在后台解码（第五轮 review 挂账）
    stopBlackScan();
    if (!skip_intro_outro_ || path.isEmpty() || path.startsWith("http")) return; // 网络流不预扫（IO/时效）
    blackScanPath_ = path;

    // 读缓存：命中直接应用（自动 seek 片头 + 允许片尾提示），不命中后台扫
    QFile cf(blackCachePath(path));
    if (cf.open(QIODevice::ReadOnly)) {
        const QStringList v = QString::fromUtf8(cf.readAll()).trimmed().split('|');
        if (v.size() == 2) {
            introEnd_ = v[0].toDouble();
            outroStart_ = v[1].toDouble();
            applyBlackResult();
            return;
        }
    }

    // 窗口定界用文件探测时长（open 同步探测已完成，此处应已就绪；兜底 600s）
    const double total = player_.duration() > 0 ? player_.duration() : 600.0;
    const double headSpan = std::min(90.0, total);
    const double tailSpan = std::min(60.0, total);
    const double tailFrom = std::max(0.0, total - tailSpan);
    const QString ffmpeg = ffmpegExe();

    // 两窗口串行（头→尾），全程异步：头窗口 finished 回调里再启动尾窗口（避免双进程
    // 抢同一磁盘）；绝不 waitForFinished——那会冻死 GUI 线程。blackdetect 日志走
    // stderr，MergedChannels 并入 stdout 才读得到
    auto* headProc = new QProcess(this);
    blackProc_ = headProc;
    headProc->setProcessChannelMode(QProcess::MergedChannels);
    // R94（O-07）：经 watchProcess 同时接 errorOccurred——ffmpeg 起不来（FailedToStart）
    // 时旧实现不会进 finished 回调，blackProc_ 永远挂在 head 阶段、预扫静默死掉。
    // 失败时直接收尾：不写缓存、不起尾窗口，introEnd_/outroStart_ 保持 -1。
    wp::watchProcess(headProc, this,
            [this, headProc, path, ffmpeg, tailFrom, tailSpan](int code, QProcess::ExitStatus status, bool failedStart) {
        if (blackProc_ != headProc) return; // 即使重新打开同一路径也不接受旧任务
        blackProc_ = nullptr;
        headProc->deleteLater();
        if (blackScanPath_ != path || !skip_intro_outro_) return;
        if (!wp::scanSucceeded(code, status, failedStart)) {
            fprintf(stderr, "[blackscan] 片头预扫失败，跳过预扫 code=%d\n", code);
            return;
        }
        introEnd_ = parseBlackLine(QString::fromUtf8(headProc->readAll()), true, 0.0);

        auto* tailProc = new QProcess(this);
        blackProc_ = tailProc; // R92：尾窗口也要记账，否则换片时无从 kill
        tailProc->setProcessChannelMode(QProcess::MergedChannels);
        wp::watchProcess(tailProc, this,
                [this, tailProc, path, tailFrom](int tailCode, QProcess::ExitStatus tailStatus, bool failedStartTail) {
            if (blackProc_ != tailProc) return;
            blackProc_ = nullptr;
            tailProc->deleteLater();
            if (blackScanPath_ != path || !skip_intro_outro_) return;
            if (!wp::scanSucceeded(tailCode, tailStatus, failedStartTail)) {
                // 只应用已完成的片头结论，不能把失败的片尾结果缓存为无黑场。
                fprintf(stderr, "[blackscan] 片尾预扫失败 code=%d\n", tailCode);
                applyBlackResult();
                return;
            }
            outroStart_ = parseBlackLine(QString::fromUtf8(tailProc->readAll()), false, tailFrom);
            QFile cf(blackCachePath(path));
            if (cf.open(QIODevice::WriteOnly | QIODevice::Truncate))
                cf.write(QStringLiteral("%1|%2").arg(introEnd_).arg(outroStart_).toUtf8());
            applyBlackResult();
        });
        tailProc->start(ffmpeg, { "-v", "info", "-ss", QString::number(tailFrom),
                                  "-t", QString::number(tailSpan), "-i", path,
                                  "-vf", "blackdetect=d=2:pix_th=0.10", "-an", "-f", "null", "-" });
    });
    headProc->start(ffmpeg, { "-v", "info", "-ss", "0",
                              "-t", QString::number(headSpan), "-i", path,
                              "-vf", "blackdetect=d=2:pix_th=0.10", "-an", "-f", "null", "-" });
}

// 预扫结果应用：播放位置还落在片头黑段内 → seek 越过黑段结束点
void PlayerController::applyBlackResult()
{
    if (blackScanPath_ != currentPath_ || introEnd_ <= 0)
        return;
    if (player_.position() < introEnd_ - 1.0) { // 还没播出黑段（容差 1s）
        player_.seek(introEnd_);
        emit animationExported(QStringLiteral("已跳过片头（黑场至 %1s）").arg((int)introEnd_));
    }
}

void PlayerController::checkOutroNotice() // positionChanged 每次调用；一次性提示后置位
{
    if (outroNotified_ || outroStart_ <= 0 || blackScanPath_ != currentPath_)
        return;
    if (player_.position() >= outroStart_ - 1.0) {
        outroNotified_ = true;
        emit animationExported(QStringLiteral("片尾正片已结束（黑场自 %1s）").arg((int)outroStart_));
    }
}

// ---- R75：章节标记（EDL 简版）----
void PlayerController::markChapter()
{
    if (currentPath_.isEmpty())
        return;
    const double pos = player_.position();
    // 同点重复标记（3s 内）忽略——手抖双击不应产生两章
    if (!chapter_marks_.empty() && std::abs(chapter_marks_.back().first - pos) < 3.0)
        return;
    chapter_marks_.emplace_back(pos, QStringLiteral("章节 %1").arg(chapter_marks_.size() + 1));
    const int sec = (int)(pos + 0.5);
    emit animationExported(QStringLiteral("已标记 %1 @ %2:%3")
        .arg(chapter_marks_.back().second)
        .arg(sec / 60)
        .arg(sec % 60, 2, 10, QChar('0')));
}

void PlayerController::clearChapterMarks()
{
    if (chapter_marks_.empty())
        return;
    chapter_marks_.clear();
    emit animationExported(QStringLiteral("已清空章节标记"));
}

// OBS/YouTube 章节文本：每行 "M:SS 标题"（<10 分钟无前导零，YouTube 认这个格式），
// 落视频同目录 <原名>.chapters.txt——手动贴进简介或给 OBS 用都行
QString PlayerController::exportChapterText()
{
    if (currentPath_.isEmpty())
        return QStringLiteral("没有正在播放的文件");
    if (chapter_marks_.empty())
        return QStringLiteral("尚无章节标记（先在右键菜单标记）");
    std::sort(chapter_marks_.begin(), chapter_marks_.end()); // 标记可能乱序打点
    QFileInfo fi(currentPath_);
    const QString out = fi.absolutePath() + "/" + fi.completeBaseName() + ".chapters.txt";
    QFile f(out);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QStringLiteral("写入失败：%1").arg(out);
    for (const auto& [pos, title] : chapter_marks_) {
        const int sec = (int)(pos + 0.5);
        f.write(QStringLiteral("%1:%2 %3\n")
                    .arg(sec / 60)
                    .arg(sec % 60, 2, 10, QChar('0'))
                    .arg(title)
                    .toUtf8());
    }
    return QStringLiteral("已导出 %1 章：%2").arg(chapter_marks_.size()).arg(out);
}

QVariantList PlayerController::chapterMarks() const
{
    QVariantList out;
    for (const auto& [pos, title] : chapter_marks_) {
        QVariantMap m;
        m.insert("pos", pos);
        m.insert("title", title);
        out.append(m);
    }
    return out;
}

// ---- R82：视频旋转按片记忆 ----
// R50 的 videoRot 是 QML 会话态，换片归零——竖拍片每次打开都要重转很烦。
// rotation.json 记 path→度数（±180 clamp，|deg|<0.5 视为 0 并删键防碎片）；
// QML 换片（stateChanged）取值恢复，PinchHandler 松手/双击复位时保存
double PlayerController::rotFor(const QString& path) const
{
    if (path.isEmpty())
        return 0.0;
    return std::clamp(readJson("rotation.json").value(path).toDouble(), -180.0, 180.0);
}

void PlayerController::saveRot(const QString& path, double deg)
{
    if (path.isEmpty())
        return;
    deg = std::clamp(deg, -180.0, 180.0);
    QJsonObject o = readJson("rotation.json");
    if (std::abs(deg) < 0.5) {
        if (!o.contains(path))
            return; // 归零且本就无记录：免写
        o.remove(path); // 转正了就删键（大多数片是 0，表别无限膨胀）
    } else {
        o.insert(path, deg);
    }
    writeJson("rotation.json", o);
}

// ---- R85：字幕样式预设 ----
// 预设=四参数（字号/边距/双语间距/次行颜色）的命名快照，存 presets.json
// （name -> {scale,offsetY,gap,color}）。应用走既有 setter（libass 转发/持久化/
// 信号都在里面），预设本身不是真值源——参数各自仍是单一真值，预设只是快照，
// 改参数后预设不会"偷偷跟着变"（快照语义，所见即所存）
QVariantList PlayerController::subtitlePresets() const
{
    QVariantList out;
    const QJsonObject o = readJson("presets.json");
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QJsonObject p = it.value().toObject();
        QVariantMap m;
        m.insert("name", it.key());
        m.insert("scale", p.value("scale").toDouble(1.0));
        m.insert("offsetY", p.value("offsetY").toInt(0));
        m.insert("gap", p.value("gap").toInt(0));
        m.insert("color", p.value("color").toString());
        out.append(m);
    }
    return out;
}

void PlayerController::saveSubtitlePreset(const QString& name)
{
    const QString n = name.trimmed();
    if (n.isEmpty())
        return;
    QJsonObject o = readJson("presets.json");
    QJsonObject p;
    p.insert("scale", subScale_);
    p.insert("offsetY", subOffsetY_);
    p.insert("gap", subBilingualGap_);
    p.insert("color", subSecondColor_);
    o.insert(n, p);
    writeJson("presets.json", o);
    active_preset_ = n;
    saveAllState(); // active_preset_ 记忆 + 刷新预设列表
    emit settingsChanged();
}

QString PlayerController::applySubtitlePreset(const QString& name)
{
    const QJsonObject p = readJson("presets.json").value(name).toObject();
    if (p.isEmpty())
        return QStringLiteral("没有这个预设：%1").arg(name);
    // 全走既有 setter——clamp/libass 转发/信号/持久化都已在里面（单一真值源）
    setSubtitleScale(p.value("scale").toDouble(1.0));
    setSubtitleOffsetY(p.value("offsetY").toInt(0));
    setSubBilingualGap(p.value("gap").toInt(0));
    setSubSecondColor(p.value("color").toString());
    active_preset_ = name;
    saveAllState();
    emit settingsChanged();
    return QStringLiteral("已应用预设：%1").arg(name);
}

void PlayerController::deleteSubtitlePreset(const QString& name)
{
    QJsonObject o = readJson("presets.json");
    if (!o.contains(name))
        return;
    o.remove(name);
    writeJson("presets.json", o);
    if (active_preset_ == name) {
        active_preset_.clear(); // 删的是当前档：显示回"未选"，参数保持不动
        saveAllState();
    }
    emit settingsChanged();
}

// ---- R76：设置导出/导入（settings.json 迁移）----
// 导出=完整拷贝当前 settings.json + schemaVersion 标记（当前键集为 1）；
// 导入=JSON 校验 + 版本检查 + 落盘 + loadState() 热应用（loadState 逐键 contains
// 检查，未知键天然忽略——向后兼容就是免费的；缺键保留现值）
QString PlayerController::exportSettings()
{
    QJsonObject o = readJson("settings.json");
    o.insert("schemaVersion", 1);
    o.insert("appVersion", UpdateChecker::currentVersion()); // 信息字段，导入不校验
    const QString out = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
        + QStringLiteral("/windows-player-settings.json");
    QFile f(out);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QStringLiteral("写入失败：%1").arg(out);
    f.write(QJsonDocument(o).toJson());
    return QStringLiteral("已导出：%1").arg(out);
}

QString PlayerController::importSettings(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QStringLiteral("无法打开：%1").arg(path);
    QJsonParseError pe{};
    const QJsonObject o = QJsonDocument::fromJson(f.readAll(), &pe).object();
    if (pe.error != QJsonParseError::NoError || o.isEmpty())
        return QStringLiteral("不是有效的设置文件（JSON 解析失败或为空）");
    if (o.contains("schemaVersion") && o.value("schemaVersion").toInt() > 1)
        return QStringLiteral("文件来自更新版本（schema %1），请先升级播放器")
            .arg(o.value("schemaVersion").toInt());
    writeJson("settings.json", o);
    loadState(); // 热应用：成员赋值 + 音频配置同步/设备刷新都在里面
    emit settingsChanged(); // QML 绑定重读
    // 第七轮 review：loadState 直接写成员、绕过所有 setter 的副作用，只发 settingsChanged 会让
    // 主题 / 语言 / 弹幕 / 音频 / 字幕样式"存了但不生效"，而提示却写"已导入并应用"。
    // 这里按 loadState 会改动的维度逐一补发（顺序无关，都是让 QML 重读 + 下游重下发）
    emit themeChanged();
    emit langChanged();
    emit danmakuSettingsChanged();
    emit audioSettingsChanged();
    emit subtitleChanged();
    // R93：loadState 直接赋值，收藏与 EQ 的 Q_INVOKABLE 绑定源不会自己重算
    ++favoritesVersion_;
    emit favoritesChanged();
    ++eqVersion_;
    emit eqChanged();
#ifdef HAVE_LIBASS
    if (assRen_) {
        std::lock_guard<std::mutex> lk(assMu_);
        // 字幕字号与双语样式同样是 loadState 直接赋值的，必须显式灌回渲染器
        assRen_->setScale(subScale_);
        assRen_->setBilingual(subBilingualGap_, subSecondColorAss());
    }
#endif
    return QStringLiteral("已导入并应用：%1").arg(path);
}

// R5：QML Component.onCompleted 时把 VideoRhiItem 交进来（所有权仍在 QML）
void PlayerController::attachRhiItem(QQuickItem* item)
{
    rhiItem_ = qobject_cast<VideoRhiItem*>(item);
    if (!rhiItem_) {
        fprintf(stderr, "[rhi] attachRhiItem: 类型不是 VideoRhiItem，GPU 路径不可用\n");
        return;
    }
    // R25：缓存视频显示区高度 —— 字幕垂直偏移的量纲换算要用（见 updateAssSubtitle）。
    // 存成 atomic 而不是让视频线程每帧去读 QQuickItem::height()：GUI 对象不该跨线程碰。
    videoAreaH_.store(rhiItem_->height());
    // R29：rhiItem_ 此时才可用——把 loadState 载入的画面调节参数补应用一次
    applyVideoAdjust();
    connect(rhiItem_, &QQuickItem::heightChanged, this,
            [this] { videoAreaH_.store(rhiItem_ ? rhiItem_->height() : 0.0); });
}

// ---- 字幕（R3）----

bool PlayerController::loadSubtitle(const QString& path)
{
    // R67：记外挂 srt 源路径（偏移导出用）——.ass 原文/空路径不算外挂 srt，导出仅此一种
    subPath_ = (path.endsWith(".srt", Qt::CaseInsensitive) && QFile(path).exists())
        ? path : QString();
    {
        // 第七轮 review：subtitleText_ 必须与 subs_ 在同一把锁内清空。视频线程的 updateSubtitle
        // 持 subMu_ 写它（注释里已写明"写入必须在 subMu_ 内完成"），主线程这里裸 clear()
        // 会与另一侧 operator= 并发释放/改写同一 QArrayData → 偶发堆损坏
        std::lock_guard<std::mutex> lk(subMu_);
        subs_.clear();
        subtitleText_.clear();
        extSubActive_ = false; // R93：装载失败 = 没有外挂字幕，内挂流可以接管
    }
    emit subtitleTextChanged();

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        // 打不开（含"同名文件不存在"）：把 libass 也一起清空，否则上一部片的字幕会留在画面上
#ifdef HAVE_LIBASS
        if (assRen_) {
            std::lock_guard<std::mutex> lk(assMu_);
            assRen_->clear();
            assFedInternal_ = false; // libass 已空，交给后面的内挂字幕流接管
        }
#endif
        emit subtitleChanged();
        return false;
    }
    QByteArray raw = f.readAll();
    if (raw.startsWith("\xEF\xBB\xBF"))
        raw.remove(0, 3);
    QString txt = QString::fromUtf8(raw);
    if (txt.contains(QChar::ReplacementCharacter)) {
        // 不是合法 UTF-8：按系统码页（简中 Windows = GBK）重试
        QStringDecoder dec("GBK");
        txt = dec.decode(raw);
    }

    const QString suffix = QFileInfo(path).suffix().toLower();
    const bool isAssFile = (suffix == "ass" || suffix == "ssa");
    // 纯文本层只对 srt 有意义：.ass/.ssa 的定位与特效无法用 QML Text 表达，
    // 且 GPU 路径下 QML 文本层会被 subtitleGpuActive 整体隐藏
    auto parsed = isAssFile ? std::vector<core::SubtitleEntry>{}
                            : core::SrtParser::parse(txt.toStdString());
    const int srtCount = (int)parsed.size();
    {
        std::lock_guard<std::mutex> lk(subMu_);
        subs_ = parsed;
    }

    bool assOk = false;
#ifdef HAVE_LIBASS
    // R25：同一份内容喂给 libass。srt 走"转成 ASS 事件"的兼容路径，
    // .ass/.ssa 直接装原文（保留卡拉OK/定位/特效标签）
    if (assRen_) {
        std::lock_guard<std::mutex> lk(assMu_);
        assOk = isAssFile ? assRen_->loadAss(txt.toStdString()) : assRen_->loadFromSrt(parsed);
        assFedInternal_ = false; // 外挂接管 libass（无论装载成功与否）
    }
#endif
    {
        std::lock_guard<std::mutex> lk(subMu_);
        // R93：外挂是否生效要按"实际装载结果"记，而不是 subs_ 是否为空。
        // .ass 不进 subs_；解析出 0 条的坏 srt 也不该挡住内挂兜底。
        extSubActive_ = (srtCount > 0) || assOk;
    }

    const QString name = QFileInfo(path).fileName();
    if (isAssFile) {
        fprintf(stderr, "[subtitle] %s -> 原生 ASS/SSA，libass 装载%s\n",
                name.toUtf8().constData(), assOk ? "成功" : "失败/未启用");
        emit subtitleChanged();
        return assOk;
    }
    fprintf(stderr, "[subtitle] %s -> %d 条（ass 兼容路径:%s）\n",
            name.toUtf8().constData(), srtCount, assOk ? "启用" : "未启用");
    emit subtitleChanged();
    return srtCount > 0;
}

void PlayerController::setSubtitleEnabled(bool on)
{
    if (subEnabled_ == on)
        return;
    subEnabled_ = on;
    {
        // 第七轮 review：同 loadSubtitle —— 与视频线程的持锁写互斥，不能裸 clear
        std::lock_guard<std::mutex> lk(subMu_);
        subtitleText_.clear();
    }
    emit subtitleChanged();
    emit subtitleTextChanged();
}

void PlayerController::setSubtitleDelay(double sec)
{
    subDelay_ = sec;
    emit subtitleChanged();
}

// R17：字号/位置样式，随 settings 持久化（saveAllState 时落盘）
// R25 起同时转给 libass —— 这两个值此前在 C++ 侧只被 QML Text 消费，
// 走 GPU 字幕路径时若不转下去，设置页的滑块会完全没有效果
void PlayerController::setSubtitleScale(double s)
{
    subScale_ = std::clamp(s, 0.5, 3.0);
#ifdef HAVE_LIBASS
    if (assRen_) {
        std::lock_guard<std::mutex> lk(assMu_);
        assRen_->setScale(subScale_);
    }
#endif
    emit subtitleChanged();
}

// ---- R45：双语叠放设置 ----
// #RRGGBB → ASS &H00BBGGRR（libass 文本色序：R 在最低字节，与渲染输出色序相反，
// 详见 AssCompose.h 的颜色布局注释）
std::string PlayerController::subSecondColorAss() const
{
    if (subSecondColor_.size() != 7 || subSecondColor_.at(0) != '#')
        return std::string(); // 空/非法 → AssRenderer 用默认浅灰
    // 第八轮 review（第六轮 review 挂账清偿）：原实现裸 std::stoi("#GG0000", 16) 会抛 std::invalid_argument，
    // 而它被 loadState / importSettings / setter 三条路径调用且无捕获 → abort。
    // 触发面是手改 settings.json 或导入坏设置文件（都不是"正常色选器"能产生，但代价是进程直接死）。
    // 改用 QString::toInt(&ok, 16)：不抛异常，失败按"整色非法"回默认浅灰。
    bool okR = false, okG = false, okB = false;
    const int r = subSecondColor_.mid(1, 2).toInt(&okR, 16);
    const int g = subSecondColor_.mid(3, 2).toInt(&okG, 16);
    const int b = subSecondColor_.mid(5, 2).toInt(&okB, 16);
    if (!okR || !okG || !okB)
        return std::string();
    char buf[16];
    std::snprintf(buf, sizeof(buf), "&H00%02X%02X%02X", b, g, r);
    return buf;
}

void PlayerController::setSubBilingualGap(int g)
{
    subBilingualGap_ = std::clamp(g, 0, 60);
#ifdef HAVE_LIBASS
    if (assRen_) {
        std::lock_guard<std::mutex> lk(assMu_);
        assRen_->setBilingual(subBilingualGap_, subSecondColorAss());
    }
#endif
    saveAllState();
    emit settingsChanged();
}

void PlayerController::setSubSecondColor(const QString& c)
{
    subSecondColor_ = c;
#ifdef HAVE_LIBASS
    if (assRen_) {
        std::lock_guard<std::mutex> lk(assMu_);
        assRen_->setBilingual(subBilingualGap_, subSecondColorAss());
    }
#endif
    saveAllState();
    emit settingsChanged();
}

void PlayerController::setSubtitleOffsetY(int px)
{
    subOffsetY_ = std::clamp(px, -200, 400);
    // libass 侧的偏移统一在 updateAssSubtitle() 里换算后下发（要按视频显示区高度做
    // 量纲换算），这里不能直接转下去，否则窗口像素会被当成视频帧像素用
    emit subtitleChanged();
}

// R45：字幕全文搜索——外挂 srt 条目（subs_）大小写不敏感匹配。
// 命中返回 [{start, text}, ...]（按时间升序，subs_ 本身有序）。
QVariantList PlayerController::searchSubtitles(const QString& keyword)
{
    QVariantList out;
    if (keyword.trimmed().isEmpty())
        return out;
    std::lock_guard<std::mutex> lk(subMu_);
    for (const auto& e : subs_) {
        if (QString::fromStdString(e.text).contains(keyword, Qt::CaseInsensitive)) {
            QVariantMap m;
            m.insert("start", e.start);
            m.insert("text", QString::fromStdString(e.text));
            out.append(m);
        }
    }
    return out;
}

#ifdef HAVE_LIBASS
// R25：视频线程驱动 libass 并喂给渲染件。
// 锁顺序恒为 assMu_ ->(presentSubtitle 内部)-> VideoRhiItem::mu_；
// 主线程侧只在装载字幕/改样式时短暂持 assMu_，不存在反向获取，故无死锁。
void PlayerController::updateAssSubtitle(double pos)
{
    if (!assRen_)
        return;
    // 没有 GPU 消费方（RGB 回退路径 / 渲染件还没挂上）时不必渲染：
    // 一次 libass 合成是 w*h*4 的逐像素操作加一次整幅纹理上传，白做代价不低。
    // 此时把接管标志置 false，让 QML 的纯文本字幕层继续兜底显示。
    if (!rhiItem_ || renderMode_.load() != 1) {
        if (subtitleGpuActive_.exchange(false))
            emit subtitleGpuActiveChanged();
        return;
    }
    const int vw = player_.width();
    const int vh = player_.height();
    if (vw <= 0 || vh <= 0)
        return;
    if (!subtitleGpuActive_.exchange(true))
        emit subtitleGpuActiveChanged();

    std::lock_guard<std::mutex> lk(assMu_);
    assRen_->setFrameSize(vw, vh);
    // R17 的 offsetY 量纲是**窗口像素**（QML 侧 bottomMargin = 80 + offsetY），
    // 而 libass 的平移是**视频帧像素**，两者差一个 vh/itemH 的比例。不换算的话同一个
    // 偏移值在两条路径下的视觉位移差好几倍 —— 实测 subOffsetY=-60、帧高 360、显示区高
    // 约 600 时，不换算等于帧内平移 60px，字幕整行被推出画面（截图只剩一条细边），
    // 而 QML 路径下同样 -60 只是让字幕贴近底边、依旧可见。
    const double areaH = videoAreaH_.load();
    const int offFrame = (areaH > 1.0)
        ? (int)std::lround(double(subOffsetY_) * double(vh) / areaH)
        : subOffsetY_;
    assRen_->setOffsetY(-offFrame); // QML 与 libass 的偏移方向相反，故取负

    // 字幕总开关关闭 / libass 报告没有内容：下发一次"无字幕"把上一帧擦掉后就不再重复下发
    auto suppress = [this] {
        if (!assSubSuppressed_) {
            assSubSuppressed_ = true;
            rhiItem_->presentSubtitle(0, 0, nullptr);
        }
    };
    if (!subEnabled_) {
        assRen_->render(pos + subDelay_, nullptr); // 仍推进时间轴，重新打开时不会跳帧
        suppress();
        return;
    }
    int changed = 0;
    const AssFrame* f = assRen_->render(pos + subDelay_, &changed);
    if (!f || !f->valid()) {
        suppress();
        return;
    }
    const bool resumed = assSubSuppressed_;
    assSubSuppressed_ = false;
    // changed==0 = libass 报告与上次完全相同，渲染件里已经有同一份位图；
    // 但刚从抑制态恢复时渲染件里是空的，必须强制重发一次
    if (changed == 0 && !resumed)
        return;
    rhiItem_->presentSubtitle(f->w, f->h, f->rgba.data());
}

// R25：内挂字幕流喂给 libass。
// 与外挂的区别：内挂是 demux 逐块到达、总条数不可预知，所以走"空 track + 增量追加事件"，
// 而不是每来一条就重建整条 track（重建既浪费、又会打断当前正在显示的字幕）。
void PlayerController::feedInternalSubToAss(double start, double end, const std::string& text)
{
    if (!assRen_ || text.empty())
        return;
    {
        std::lock_guard<std::mutex> lk(subMu_);
        // 与 updateSubtitle 的"外挂优先、内挂兜底"口径保持一致：
        // 有外挂字幕时不把内挂塞进 libass，否则两者会在画面上叠字。
        // R93：判据用 extSubActive_（含 .ass 原生路径），不能只看 subs_.empty()
        if (extSubActive_ || !subs_.empty())
            return;
    }
    std::lock_guard<std::mutex> lk(assMu_);
    if (!assRen_->hasTrack())
        assRen_->beginStream();
    if (assRen_->appendEvent(start, end, text))
        assFedInternal_ = true;
}
#endif

// R25：清空内挂字幕缓存，并卸载 libass 里由内挂喂进去的内容。
// 少了后一步的话，"切到无字幕轨 / 关闭内挂字幕"之后 libass 的 track 里还留着事件，
// 画面上的字幕会赖着不走（QML 文本层已被 subtitleGpuActive 隐藏，也没人能顶替它）。
void PlayerController::clearInternalSubs()
{
    {
        std::lock_guard<std::mutex> lk(subMu_);
        internalSubs_.clear();
    }
#ifdef HAVE_LIBASS
    if (assFedInternal_) {
        std::lock_guard<std::mutex> lk(assMu_);
        if (assRen_)
            assRen_->clear();
        assFedInternal_ = false;
    }
#endif
}

void PlayerController::updateSubtitle(double pos)
{
    QString line;
    {
        std::lock_guard<std::mutex> lk(subMu_);
        if (!subEnabled_) {
            // 第六轮 review：关闭字幕时不能因 subtitleText_ 已空就 return——那会跳过下方 updateAssSubtitle
            // 的 suppress()，GPU(libass) 层的上一帧字幕无人擦除，会一直冻在画面上（直到换片）。
            // 仅当文本层与 GPU 层都无事可做时才走快速 return
            if (subtitleText_.isEmpty() && !subtitleGpuActive_.load()) return;
        } else {
            // 外挂 srt 优先；内挂字幕流兜底
            const int idx = core::SrtParser::findAt(subs_, pos + subDelay_);
            if (idx >= 0) {
                line = QString::fromStdString(subs_[idx].text);
            } else {
                for (const auto& s : internalSubs_) {
                    if (pos >= s.start && pos < s.end) {
                        line = s.text;
                        break;
                    }
                }
            }
        }
    }
    // subtitleText_ 由视频线程写、主线程经 getter 无锁读会造成 QString 数据竞争（可崩）。
    // 写入必须在 subMu_ 内完成，与 subtitleText() 的加锁读对齐
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(subMu_);
        changed = (line != subtitleText_);
        if (changed)
            subtitleText_ = line;
    }
    if (changed)
        emit subtitleTextChanged(); // 视频线程发，QML 跨线程连接自动排队

#ifdef HAVE_LIBASS
    // R25：GPU 字幕叠加层（与上面的纯文本层互斥，谁生效由 subtitleGpuActive 决定）
    updateAssSubtitle(pos);
#endif
}

// ---- 轨道（R4）----

QVariantList PlayerController::audioTracksQ() const
{
    QVariantList out;
    for (const auto& t : player_.audioTracks())
        out.append(QVariantMap{{"index", t.index}, {"codec", QString::fromStdString(t.codec)},
                               {"lang", QString::fromStdString(t.lang)}});
    return out;
}

QVariantList PlayerController::subtitleTracksQ() const
{
    QVariantList out;
    for (const auto& t : player_.subtitleTracks())
        out.append(QVariantMap{{"index", t.index}, {"codec", QString::fromStdString(t.codec)},
                               {"lang", QString::fromStdString(t.lang)}});
    return out;
}

void PlayerController::reopenAt(double pos, int audioPref, int subPref)
{
    std::string err;
    if (!player_.open(currentPath_.toStdString(), &err, audioPref, subPref)) {
        error_ = QString::fromStdString(err);
        emit errorOccurred(error_);
        return;
    }
    clearInternalSubs(); // 旧文件的内挂字幕行作废（含 libass 侧）
    const bool restore = pos > 0.5 && pos < player_.duration() - 1.0;
    const bool started = restore ? player_.startAt(pos) : player_.start();
    if (!started) {
        error_ = QStringLiteral("切换轨道后无法启动播放");
        emit errorOccurred(error_);
        emit stateChanged();
        return;
    }
    notifyAudioStateAfterOpen(); // R27：重开走新设备句柄，音频属性须重新广播
    emit tracksChanged();
    emit stateChanged();
    fprintf(stderr, "[track] reopen: audio=%d sub=%d at %.1fs\n",
            player_.audioStream(), player_.subtitleStream(), pos);
}

void PlayerController::switchAudioTrack(int streamIndex)
{
    if (currentPath_.isEmpty() || streamIndex == player_.audioStream())
        return;
    audioPref_ = streamIndex;
    reopenAt(player_.position(), audioPref_, subPref_);
}

void PlayerController::switchSubtitleTrack(int streamIndex)
{
    if (currentPath_.isEmpty() || streamIndex == player_.subtitleStream())
        return;
    // 第八轮 review：-1 是 QML 的"关闭"语义，但 FFmpeg 的 wanted_stream_nb=-1 是"自动选最佳"，
    // 直接透传会让"关闭"重开后字幕照样出现。转成内核的显式哨兵。
    subPref_ = (streamIndex < 0) ? core::VideoPlayer::kSubtitleOff : streamIndex;
    reopenAt(player_.position(), audioPref_, subPref_);
}

void PlayerController::stashPosition()
{
    if (currentPath_.isEmpty() || !player_.is_open())
        return;
    rememberPosition(currentPath_, player_.position(), player_.duration());
    // 不能清 currentPath_：它同时是"当前文件"的唯一真相源。设置项变更也会走
    // saveAllState()→stashPosition()，清空会连带打断换轨/EOF 重开/媒体库进度联动/退出落盘
}

double PlayerController::resumePosition(const QString& path) const
{
    return readJson("resume.json").value(path).toDouble();
}

// ---- R59：看完关机/睡眠 ----
// 模式不持久化：误触发关机代价高（丢工作），每次会话明确选择。
// 倒数 60s 给用户反悔窗口（列表播完≠用户想走）；任何新动作（open）即取消
void PlayerController::setAfterPlayShutdown(int m)
{
    m = std::clamp(m, 0, 2);
    if (shutdown_mode_ == m)
        return;
    shutdown_mode_ = m;
    if (m == 0)
        cancelShutdownCountdown(); // 切回"无"时撤掉进行中的倒数
    emit settingsChanged();
}

void PlayerController::cancelShutdownCountdown()
{
    if (shutdownTimer_) {
        shutdownTimer_->stop();
        shutdownTimer_->deleteLater();
        shutdownTimer_ = nullptr;
    }
}

// SeShutdownPrivilege：ExitWindowsEx 关机需要（睡眠 SetSuspendState 不需要）。
// 每次执行前临时提权，用完即回落——进程常驻提权是不必要的攻击面
static bool acquireShutdownPrivilege()
{
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
        return false;
    TOKEN_PRIVILEGES tp{};
    LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid);
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    const BOOL ok = AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    // GetLastError() 必须在 CloseHandle **之前**取：成功关闭句柄会把 last error
    // 重置成 0，ERROR_NOT_ALL_ASSIGNED 会被吞掉，于是"权限没给上"被误判成成功
    const DWORD err = ok ? GetLastError() : ERROR_SUCCESS;
    CloseHandle(tok);
    return ok && err != ERROR_NOT_ALL_ASSIGNED;
}

void PlayerController::fireShutdownAction()
{
    shutdownTimer_->deleteLater();
    shutdownTimer_ = nullptr;
    if (shutdown_mode_ == 1) {
        // 睡眠：Hibernate=FALSE（常规睡眠），Force=FALSE（尊重其他应用的工作）
        if (HMODULE pw = LoadLibraryW(L"powrprof.dll")) {
            auto p = (BOOLEAN(WINAPI*)(BOOLEAN, BOOLEAN))GetProcAddress(pw, "SetSuspendState");
            if (p) p(FALSE, FALSE);
            FreeLibrary(pw);
        }
    } else if (shutdown_mode_ == 2) {
        if (acquireShutdownPrivilege())
            ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, SHTDN_REASON_MAJOR_APPLICATION
                                                     | SHTDN_REASON_FLAG_PLANNED);
        else
            emit animationExported(QStringLiteral("关机失败：无权限（系统策略限制）"));
    }
}

void PlayerController::beginShutdownCountdown()
{
    cancelShutdownCountdown();
    shutdownTimer_ = new QTimer(this);
    shutdownTimer_->setSingleShot(true);
    connect(shutdownTimer_, &QTimer::timeout, this, &PlayerController::fireShutdownAction);
    shutdownTimer_->start(60000);
    emit animationExported(QStringLiteral("播放完毕，60 秒后%1——打开新文件可取消")
        .arg(shutdown_mode_ == 1 ? "睡眠" : "关机"));
}

void PlayerController::rememberPosition(const QString& path, double pos, double duration)
{
    if (path.isEmpty() || duration <= 0 || pos < 5.0 || pos > duration - 5.0)
        return; // 开头/看完不记录
    QJsonObject o = readJson("resume.json");
    if (o.size() > 300) // 防无限膨胀：超限只留当前一条
        o = QJsonObject{};
    o.insert(path, pos);
    writeJson("resume.json", o);
}

// ---- R49：播放历史统计（全本地）----
void PlayerController::statsHeartbeat()
{
    // 只在"真在播"时累积：没开文件/暂停/已 EOF 都不算观看时长
    if (currentPath_.isEmpty() || !isPlaying() || isPaused())
        return;
    const QString key = QDir::toNativeSeparators(currentPath_);
    QJsonObject e = stats_.value(key).toObject();
    const double pos = player_.position();
    const double dur = player_.duration();
    e.insert("count", e.value("count").toInt() + 0); // count 在 open 时已加，心跳不动
    e.insert("seconds", e.value("seconds").toDouble() + 10.0); // 心跳间隔
    if (pos > e.value("maxPos").toDouble())
        e.insert("maxPos", pos);
    if (dur > 0)
        e.insert("duration", dur);
    if (dur > 0 && pos >= dur - 5.0)
        e.insert("finished", true); // 看到（几乎）结尾 → 记完成
    e.insert("last", (qint64)QDateTime::currentSecsSinceEpoch());
    stats_.insert(key, e);
    saveStats();
    // R93：心跳每 10s 一次，刷新统计榜（原 model: statsTop(10) 建好后永不更新）
    ++statsVersion_;
    emit statsChanged();
}

void PlayerController::saveStats()
{
    writeJson("stats.json", stats_);
}

QVariantList PlayerController::statsTop(int n) const
{
    QVariantList out;
    // {path, seconds} 展开排序（条目量级几百，直接选择排序足够）
    std::vector<std::pair<QString, double>> ranked;
    for (auto it = stats_.begin(); it != stats_.end(); ++it)
        ranked.emplace_back(it.key(), it.value().toObject().value("seconds").toDouble());
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    for (int i = 0; i < (int)ranked.size() && i < n; ++i) {
        const QJsonObject e = stats_.value(ranked[i].first).toObject();
        QVariantMap m;
        m.insert("path", ranked[i].first);
        m.insert("title", QFileInfo(ranked[i].first).fileName());
        m.insert("count", e.value("count").toInt());
        m.insert("seconds", ranked[i].second);
        m.insert("finished", e.value("finished").toBool());
        out.append(m);
    }
    return out;
}

void PlayerController::saveAllState()
{
    stashPosition();
    QVariantMap s;
    s.insert("volume", volume_);
    s.insert("speed", speed_);
    if (winW_ > 0 && winH_ > 0) {
        s.insert("width", winW_);
        s.insert("height", winH_);
    }
    s.insert("recent", recent_);
    s.insert("subScale", subScale_);
    s.insert("subOffsetY", subOffsetY_);
    // R45：双语叠放
    s.insert("subBilingualGap", subBilingualGap_);
    if (!subSecondColor_.isEmpty())
        s.insert("subSecondColor", subSecondColor_);
    s.insert("hwDecode", hwDecode_);
    s.insert("loopPlaylist", loopPlaylist_);
    s.insert("smartSort", smart_sort_); // R55：智能排序开关
    s.insert("subDelay", subDelay_); // R57：字幕时间轴偏移（对白不同步补偿，记住上次值）
    s.insert("audioDelay", player_.audio_delay()); // R58：音轨延迟（音画不同步补偿）
    s.insert("snapshotFormat", snapshot_format_); // R68：截图格式
    s.insert("snapshotQuality", snapshot_quality_); // R68：JPEG 质量
    s.insert("spectrumEnabled", spectrum_enabled_); // R69：频谱可视化开关
    s.insert("aspectMode", aspect_mode_); // R72：显示比例
    s.insert("preventSleep", prevent_sleep_); // R73：播放防休眠开关
    s.insert("burstFrames", burst_frames_); // R74：连拍最近帧数
    s.insert("burstFps", burst_fps_); // R74：连拍最近采样率
    s.insert("skipIntroOutro", skip_intro_outro_); // R79：跳过片头片尾开关
    s.insert("subPreset", active_preset_); // R85：当前字幕样式预设名（显示用）
    // R29：画面调节
    s.insert("videoBrightness", videoBrightness_);
    s.insert("videoContrast", videoContrast_);
    s.insert("videoSaturation", videoSaturation_);
    s.insert("videoTemp", videoTemp_);
    s.insert("danmakuEnabled", danmakuEnabled_);
    // R32：收藏集合（JSON 数组）
    QJsonArray favArr;
    for (const QString& f : favorites_)
        favArr.append(f);
    s.insert("favorites", favArr);
    // R35：键位表（仅存改过的项）
    QJsonObject hkObj;
    for (auto it = hotkeys_.cbegin(); it != hotkeys_.cend(); ++it)
        hkObj.insert(it.key(), it.value());
    s.insert("hotkeys", hkObj);
    // R95（O-01）：全局热键随 settings.json 落盘（原先只写内存，重启即丢）
    QJsonObject ghObj;
    for (auto it = globalHotkeys_.cbegin(); it != globalHotkeys_.cend(); ++it)
        ghObj.insert(it.key(), it.value());
    s.insert("globalHotkeys", ghObj);
    // R39：主题
    s.insert("themeLight", themeLight_);
    if (!accentColor_.isEmpty())
        s.insert("accentColor", accentColor_);
    // R40：语言
    s.insert("langEn", langEn_);
    // R46：响度归一化
    s.insert("loudnorm", player_.loudnorm());
    s.insert("loudnormI", player_.loudnormI());
    // R26：弹幕体验设置
    s.insert("dmScale", dmScale_);
    s.insert("dmOpacity", dmOpacity_);
    s.insert("dmAreaPercent", dmAreaPercent_);
    s.insert("dmMaxOnScreen", dmMaxOnScreen_);
    s.insert("dmAvoidSubtitle", dmAvoidSubtitle_);
    s.insert("dmBlockWords", dmBlockWords_);
    s.insert("dmAppId", danmaku_.appId());
    s.insert("dmSecret", danmaku_.appSecret());
    s.insert("dmBaseUrl", danmaku_.baseUrl());
    // R27：音频输出设置
    s.insert("audioDevice", audioDevice_);
    s.insert("audioOutRate", audioOutRate_);
    s.insert("audioResampler", QString::fromLatin1(core::resamplerName(audioResampler_)));
    s.insert("audioSoxrPrecision", audioPrecision_);
    writeJson("settings.json", QJsonObject::fromVariantMap(s));
    fprintf(stderr, "[r2] saveAllState: recent=%lld volume=%.2f speed=%.2f\n",
            (long long)recent_.size(), volume_, speed_);
}

// ---- R18：设置页 ----

// R29：把画面调节四参数推给渲染层（rhiItem_ 可能尚未创建——QML 在 controller 之后加载）
void PlayerController::applyVideoAdjust()
{
    if (rhiItem_)
        rhiItem_->setAdjust((float)videoBrightness_, (float)videoContrast_,
                            (float)videoSaturation_, (float)videoTemp_);
}

// ---- R37：A-B 循环 ----
namespace {
QString fmtTime37(double s)
{
    if (s < 0) return QStringLiteral("--:--");
    const int t = (int)s;
    return QString("%1:%2:%3").arg(t / 3600).arg((t / 60) % 60, 2, 10, QChar('0')).arg(t % 60, 2, 10, QChar('0'));
}
}
// 三态切换：无 A → 记 A；有 A 无 B → 记 B 启用内核门卫；A/B 全齐 → 清除重来。
QString PlayerController::markABLoop()
{
    if (loopA_ < 0) {
        loopA_ = player_.position();
        loopB_ = -1.0;
        emit loopChanged();
        return QStringLiteral("A 点 %1").arg(fmtTime37(loopA_));
    }
    if (loopB_ < 0) {
        loopB_ = player_.position();
        if (loopB_ <= loopA_ + 0.5) { // 过近无意义：当作清除
            loopA_ = loopB_ = -1.0;
            player_.setLoopAB(-1, -1);
            emit loopChanged();
            return QStringLiteral("B 点过近，A-B 循环已清除");
        }
        player_.setLoopAB(loopA_, loopB_);
        emit loopChanged();
        return QStringLiteral("A-B 循环启用：%1 ~ %2").arg(fmtTime37(loopA_), fmtTime37(loopB_));
    }
    loopA_ = loopB_ = -1.0;
    player_.setLoopAB(-1, -1);
    emit loopChanged();
    return QStringLiteral("A-B 循环已清除");
}
// 默认键位表（action → QML sequence；与 Main.qml 现有 Shortcut 一致）
// R95（O-02）：表本体挪到 HotkeyRules.h，冲突检测与默认值共用同一份真值源
QString PlayerController::hotkeyDefault(const QString& action) const
{
    return wp::hotkeyDefaults().value(action);
}

QString PlayerController::setHotkey(const QString& action, const QString& sequence)
{
    if (hotkeyDefault(action).isEmpty())
        return QStringLiteral("unknown"); // 不存在的 action
    if (sequence.isEmpty()) {
        hotkeys_.remove(action); // 清空 = 恢复默认
    } else {
        // R95（O-02）：冲突检测改查「其他 action 的生效键位（含默认值）+ 固定快捷键」，
        // 不再只查用户改过的 hotkeys_ 表
        const QString conflict =
            wp::hotkeyConflict(action, sequence, wp::hotkeyDefaults(), hotkeys_);
        if (!conflict.isEmpty())
            return conflict; // 返回占用者，QML 提示用户
        hotkeys_.insert(action, sequence);
    }
    saveAllState(); // 键位表随 settings.json 落盘
    emit settingsChanged(); // QML 重新绑定 Shortcut 序列
    bumpHotkeyVersion();    // 第七轮 review：设置页的键位标签是 Q_INVOKABLE 绑定，靠版本号重算
    return QString();
}

void PlayerController::resetHotkeys()
{
    hotkeys_.clear();
    saveAllState();
    emit settingsChanged();
    bumpHotkeyVersion(); // 第七轮 review
}

// 第七轮 review：键位/全局热键变更代数递增。QML 里 `hotkeySequence()` / `globalHotkey()` 都是
// Q_INVOKABLE 无 NOTIFY，绑定在 delegate 建好后不会重算 → 改键/注册后标签停在旧值
void PlayerController::bumpHotkeyVersion()
{
    ++hotkeyVersion_;
    emit hotkeyChanged();
}

// ---- R43：全局热键（RegisterHotKey）----
// key 形如 "Ctrl+Alt+P"；解析出修饰符与 VK 后向主窗口注册。
// WM_HOTKEY(id) 由 main.cpp 的过滤器转发回 onGlobalHotkey(id)。
namespace {
// 解析 "Ctrl+Alt+P" → (modifiers, vk)。返回 false 表示无法解析
bool parseHotkey(const QString& key, UINT& mods, UINT& vk)
{
    mods = 0;
    QString last;
    const QStringList parts = key.split('+', Qt::SkipEmptyParts);
    for (const QString& p : parts) {
        last = p.trimmed();
        if (last.compare("Ctrl", Qt::CaseInsensitive) == 0) mods |= MOD_CONTROL;
        else if (last.compare("Alt", Qt::CaseInsensitive) == 0) mods |= MOD_ALT;
        else if (last.compare("Shift", Qt::CaseInsensitive) == 0) mods |= MOD_SHIFT;
        else if (last.compare("Win", Qt::CaseInsensitive) == 0) mods |= MOD_WIN;
    }
    if (last.isEmpty())
        return false;
    // 主键：单字符用 VkKeyScan；特殊键查表（F1~F12/PgUp/PgDn/Space 等）
    if (last.size() == 1) {
        const SHORT r = VkKeyScanW(last.at(0).unicode());
        vk = r == -1 ? 0 : LOBYTE(r);
        return vk != 0;
    }
    static const QHash<QString, UINT> kSpecial = {
        { "Space", VK_SPACE }, { "PgUp", VK_PRIOR }, { "PgDown", VK_NEXT },
        { "Home", VK_HOME }, { "End", VK_END },
        { "F1", VK_F1 }, { "F2", VK_F1 + 1 }, { "F3", VK_F1 + 2 }, { "F4", VK_F1 + 3 },
        { "F5", VK_F1 + 4 }, { "F6", VK_F1 + 5 }, { "F7", VK_F1 + 6 }, { "F8", VK_F1 + 7 },
        { "F9", VK_F1 + 8 }, { "F10", VK_F1 + 9 }, { "F11", VK_F1 + 10 }, { "F12", VK_F1 + 11 },
    };
    vk = kSpecial.value(last, 0);
    return vk != 0;
}
}

// R95（O-01）：main() 注入主窗口句柄后立刻把 settings.json 里保存的全局热键注册出去。
// 原实现 setHotkeyWindow 只是赋值，globalHotkeys_ 又不落盘 → 重启即丢。
void PlayerController::setHotkeyWindow(HWND hwnd)
{
    hotkeyHwnd_ = hwnd;
    reapplyGlobalHotkeys();
}

// 按 globalHotkeys_ 的期望绑定重新注册（先注销两个 id，避免导入设置/改绑后残留旧键）。
// 某个键被别的程序占用时只打日志、保留期望绑定——设置页仍显示它，用户可改绑或注销。
void PlayerController::reapplyGlobalHotkeys()
{
#ifdef _WIN32
    if (!hotkeyHwnd_)
        return;
    UnregisterHotKey(hotkeyHwnd_, 0);
    UnregisterHotKey(hotkeyHwnd_, 1);
    for (auto it = globalHotkeys_.cbegin(); it != globalHotkeys_.cend(); ++it) {
        const QString& action = it.key();
        const QString& key = it.value();
        const int id = action == "pause" ? 0 : 1;
        UINT mods = 0, vk = 0;
        if (!parseHotkey(key, mods, vk) || !RegisterHotKey(hotkeyHwnd_, id, mods, vk)) {
            fprintf(stderr, "[hotkey] 恢复全局热键失败 action=%s key=%s（可能被其他程序占用）\n",
                    action.toUtf8().constData(), key.toUtf8().constData());
        } else {
            fprintf(stderr, "[hotkey] 已恢复全局热键 action=%s key=%s\n",
                    action.toUtf8().constData(), key.toUtf8().constData());
        }
    }
#endif
}

QString PlayerController::registerGlobalHotkey(const QString& action, const QString& key)
{
#ifdef _WIN32
    if (action != "pause" && action != "next")
        return QStringLiteral("未知的全局热键动作");
    if (!hotkeyHwnd_)
        return QStringLiteral("窗口未就绪");
    const int id = action == "pause" ? 0 : 1;
    if (key.isEmpty()) {
        UnregisterHotKey(hotkeyHwnd_, id);
        globalHotkeys_.remove(action);
        saveAllState();
        bumpHotkeyVersion();
        return QString(); // 清空 = 注销，成功
    }
    UINT mods = 0, vk = 0;
    if (!parseHotkey(key, mods, vk))
        return QStringLiteral("无法识别的按键：%1").arg(key);
    // 第七轮 review：同一 id 重复注册会失败，所以必须先注销旧的；但**注册失败时要把旧键恢复回去**。
    // 原实现先注销、失败直接 return —— 旧热键静默失效，而设置页仍显示旧键（用户无从察觉）
    const QString oldKey = globalHotkeys_.value(action);
    UnregisterHotKey(hotkeyHwnd_, id);
    if (!RegisterHotKey(hotkeyHwnd_, id, mods, vk)) {
        UINT om = 0, ov = 0;
        if (!oldKey.isEmpty() && parseHotkey(oldKey, om, ov))
            RegisterHotKey(hotkeyHwnd_, id, om, ov); // 回滚：保证旧键仍然可用
        return QStringLiteral("注册失败（可能已被其他程序占用）；已保留原快捷键");
    }
    globalHotkeys_.insert(action, key);
    saveAllState();
    bumpHotkeyVersion();
    return QString();
#else
    return QStringLiteral("仅支持 Windows");
#endif
}

void PlayerController::unregisterGlobalHotkey(const QString& action)
{
#ifdef _WIN32
    if (action != "pause" && action != "next")
        return;
    if (hotkeyHwnd_) {
        const int id = action == "pause" ? 0 : 1;
        UnregisterHotKey(hotkeyHwnd_, id);
    }
#endif
    globalHotkeys_.remove(action);
    saveAllState();
    // R95（O-01）：注销后设置页标签也靠 hotkeyVersion 刷新（原先不发信号，标签停在旧键）
    bumpHotkeyVersion();
}

void PlayerController::onGlobalHotkey(int id)
{
    // 全局热键动作只在播放中有效；窗口不可见时也要响应（全局的意义所在）
    if (id == 0)
        togglePause();
    else if (id == 1 && !playlist_.isEmpty() && current_ >= 0)
        playAt((current_ + 1) % playlist_.size());
    // 第六轮 review：current_==-1（单开列表外文件）时不推进——旧式 (-1+1)%n==0 会静默跳到列表第 0 项、
    // 丢弃当前单开的文件；只在确实在列表内（current_>=0）才"下一集"
}

// ---- R36：进度条悬停缩略图预览 ----
// 缓存粒度：5 秒一桶（seekBar 宽度 ~600px 时一桶 ≈ 一屏拖动的最小可辨间隔）。
// 磁盘缓存：AppData/thumbs/preview/<md5(path+bucket)>.png；命中直接返回，未命中异步抽帧。
QString PlayerController::previewCachePath(const QString& path, int bucket) const
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + "/thumbs/preview");
    if (!d.exists())
        d.mkpath(".");
    const QString key = path + "|" + QString::number(bucket);
    return d.filePath(QString::fromUtf8(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Md5).toHex().left(16)) + ".png");
}

QString PlayerController::requestPreview(const QString& path, double sec)
{
    if (path.isEmpty() || sec < 0)
        return QString();
    const int bucket = (int)(sec / 5) * 5 + 2; // 桶中点，视觉上更接近悬停点
    const QString cache = previewCachePath(path, bucket);
    if (QFile::exists(cache))
        return cache; // 命中
    if (!QFile::exists(path))
        return QString();
    const QString key = path + "|" + QString::number(bucket);
    // 只保留最新请求：清掉排队中的旧桶（悬停快速划过时旧请求无意义）
    for (const QString& k : previewQueue_)
        previewPending_.remove(k);
    previewQueue_.clear();
    if (previewPending_.contains(key))
        return QString(); // 正在抽，等 previewTickChanged
    previewPending_.insert(key);
    previewQueue_.append(key);
    pumpPreview();
    // R44：惰性清理——每 50 次新抽帧检查一次缓存上限（写完才可能超限）
    if (++previewTick_ % 50 == 0)
        QTimer::singleShot(0, this, [this] { enforcePreviewCacheLimit(); });
    return QString();
}

// R44：预览缓存上限——超 200MB 按 mtime 淘汰最旧，删到 150MB 以下。
// 调用时机：启动后台 + 抽帧写入后惰性触发（singleShot 排队，不阻塞 UI）。
// 目录枚举 + 删除在 GUI 线程做，但量级小（几百个 png），单次 <50ms。
void PlayerController::enforcePreviewCacheLimit()
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + "/thumbs/preview");
    if (!d.exists())
        return;
    constexpr qint64 kLimit = 200LL * 1024 * 1024;  // 上限 200MB
    constexpr qint64 kTarget = 150LL * 1024 * 1024; // 淘汰到 150MB 以下
    QFileInfoList files = d.entryInfoList(QDir::Files, QDir::Time); // 最旧在前
    qint64 total = 0;
    for (const QFileInfo& fi : files)
        total += fi.size();
    if (total <= kLimit)
        return;
    qint64 freed = 0;
    // 正在抽帧的目标文件不能删：ffmpeg 正在往那个路径写，删掉会让本次预览
    // 白抽（且下次请求因 pending 已清而重新排队，浪费一次子进程）
    const QString inFlight = previewLastPath_;
    for (const QFileInfo& fi : files) { // Time 排序：最旧在前，逐个删
        if (total - freed <= kTarget)
            break;
        if (!inFlight.isEmpty() &&
            QDir::toNativeSeparators(fi.absoluteFilePath()) == QDir::toNativeSeparators(inFlight))
            continue;
        freed += fi.size();
        QFile::remove(fi.absoluteFilePath());
    }
    fprintf(stderr, "[preview] 缓存清理：释放 %.1f MB（%lld -> %lld）\n",
            freed / 1048576.0, (long long)(total / 1048576), (long long)((total - freed) / 1048576));
}

void PlayerController::pumpPreview()
{
    if (!previewProc_) {
        previewProc_ = new QProcess(this);
        previewProc_->setProcessChannelMode(QProcess::MergedChannels);
        // R94（O-07）：经 watchProcess 同时接 errorOccurred——ffmpeg 起不来（FailedToStart）
        // 时旧实现不进 finished 回调：当前 key 永久 pending、previewProc_ 状态也不会
        // 走收尾，整条预览队列卡死。
        wp::watchProcess(previewProc_, this, [this](int, QProcess::ExitStatus, bool failedStart) {
            if (!failedStart && !previewCurKey_.isEmpty() && QFile::exists(previewLastPath_)) {
                // 抽帧成功：缓存文件已落盘，发信号让 QML 重查
                emit previewTickChanged();
                ++previewTick_; // 与信号同发：QML 读到的已是新值
            }
            // 关键：从 pending 集合里摘掉本次的 key。不摘的话这个集合只增不减
            // （浏览媒体库几小时可累积上千项），而且该 key 会被永久标记为
            // "正在抽"——缓存被 R44 淘汰后再也请求不回来，预览永远空白
            if (!previewCurKey_.isEmpty())
                previewPending_.remove(previewCurKey_);
            previewCurKey_.clear();
            previewLastPath_.clear();
            if (failedStart) {
                // ffmpeg 起不来：整条队列再试也不会有结果，一次性清空并摘掉 pending。
                // 不能逐项递归 pumpPreview——start() 若同步报 FailedToStart，递归深度
                // = 队列长度（整页媒体库 delegate 同时可见时可上千项）
                const int dropped = previewQueue_.size();
                for (const QString& k : previewQueue_)
                    previewPending_.remove(k);
                previewQueue_.clear();
                fprintf(stderr, "[preview] 无法启动 ffmpeg，清空预览队列（%d 项）\n", dropped);
                return;
            }
            pumpPreview();
        });
    }
    if (previewProc_->state() != QProcess::NotRunning)
        return;
    if (previewQueue_.isEmpty())
        return;
    const QString key = previewQueue_.takeFirst();
    const int sep = key.lastIndexOf('|');
    const QString path = key.left(sep);
    const int bucket = key.mid(sep + 1).toInt();
    // ffmpeg 定位桶中点抽一帧（-ss 放在 -i 前走关键帧快速定位，预览精度足够）
    previewCurKey_ = key;
    previewLastPath_ = previewCachePath(path, bucket);
    // ffmpeg 定位桶中点抽一帧（-ss 放在 -i 前走关键帧快速定位，预览精度足够）。
    // 路径解析复用 MediaLibrary 的探测顺序（exe 旁 → third_party）；
    // 简化：直接探测这两处（PlayerController 不依赖 MediaLibrary 实例）
    QString ffmpeg = "ffmpeg.exe";
    {
        const QString app = QCoreApplication::applicationDirPath();
        for (const QString& base : { app, QDir::cleanPath(app + "/../../third_party/ffmpeg/bin") }) {
            const QString p = QDir(base).filePath("ffmpeg.exe");
            if (QFileInfo::exists(p)) { ffmpeg = p; break; }
        }
    }
    previewProc_->start(ffmpeg,
        { "-y", "-v", "quiet", "-ss", QString::number(bucket),
          "-i", path, "-frames:v", "1", "-vf", "scale=192:-2",
          previewLastPath_ });
}

void PlayerController::captureHotkey(const QString& action)
{
    captureAction_ = action; // 置捕获态；QML 的 onKeyPressed 转发给 hotkeyCaptured
}

// 第六轮 review：设置页点"改"后直接关窗（未按键）会把捕获态留在 captureAction_。此时对话框已关、
// keysBlocked 为假，下一次视频键（如空格）会被当成"给该 action 改键"静默生效。
// QML 在对话框 onClosed 调它清掉，让未完成的改键作废
void PlayerController::cancelHotkeyCapture()
{
    captureAction_.clear();
    bumpHotkeyVersion(); // 第七轮 review：QML 侧"捕获中"提示据此复位
}

// R35：QML 键事件 → 序列字符串（与 QKeySequence::toString 口径一致的最小实现）
// 返回 true 表示已消费（捕获态完成改键）
bool PlayerController::hotkeyKeyEvent(int key, bool ctrl, bool shift, bool alt)
{
    if (captureAction_.isEmpty())
        return false;
    // 修饰键本身不作为主键——且不能清捕获态：组合键的修饰键 KeyPress
    // 先于主键到达，先清会让任何 Ctrl/Alt/Shift 组合都绑不上（第五轮 review 发现）
    if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt)
        return false;
    const QString act = captureAction_;
    captureAction_.clear();
    QString seq;
    if (ctrl) seq += "Ctrl+";
    if (alt) seq += "Alt+";
    if (shift) seq += "Shift+";
    const QString name = QKeySequence(key).toString(QKeySequence::NativeText);
    if (name.isEmpty())
        return false;
    const QString conflict = setHotkey(act, seq + name);
    emit hotkeyCaptured(act, conflict); // conflict 空 = 成功
    return true;
}

void PlayerController::setHwDecode(bool on)
{
    hwDecode_ = on;
    player_.set_hw_decode(on); // open 前设置生效；换片/重开时应用
    emit settingsChanged();
    saveAllState();
}

void PlayerController::setLoopPlaylist(bool on)
{
    loopPlaylist_ = on;
    emit settingsChanged();
    saveAllState();
}

void PlayerController::setDanmakuEnabled(bool on)
{
    danmakuEnabled_ = on;
    emit settingsChanged();
    saveAllState();
}

// ---- R26：弹幕体验设置 ----
// 滑块类（字号/不透明度/区域/密度）拖动中只发信号、不落盘 —— 拖一次会产生几十次调用，
// 每次都写 settings.json 既浪费也不是用户意图；与 R17 字幕样式同一策略（退出时统一落盘）
void PlayerController::setDanmakuScale(double v)
{
    const double s = std::clamp(v, 0.5, 2.0);
    if (s == dmScale_)
        return;
    dmScale_ = s;
    emit danmakuSettingsChanged();
}

void PlayerController::setDanmakuOpacity(double v)
{
    const double o = std::clamp(v, 0.1, 1.0);
    if (o == dmOpacity_)
        return;
    dmOpacity_ = o;
    emit danmakuSettingsChanged();
}

void PlayerController::setDanmakuAreaPercent(int v)
{
    const int p = std::clamp(v, 10, 100);
    if (p == dmAreaPercent_)
        return;
    dmAreaPercent_ = p;
    emit danmakuSettingsChanged();
}

void PlayerController::setDanmakuMaxOnScreen(int v)
{
    const int m = std::clamp(v, 1, 300);
    if (m == dmMaxOnScreen_)
        return;
    dmMaxOnScreen_ = m;
    emit danmakuSettingsChanged();
}

void PlayerController::setDanmakuAvoidSubtitle(bool on)
{
    if (on == dmAvoidSubtitle_)
        return;
    dmAvoidSubtitle_ = on;
    emit danmakuSettingsChanged();
    saveAllState();
}

void PlayerController::setDanmakuBlockWords(const QString& v)
{
    if (v == dmBlockWords_)
        return;
    dmBlockWords_ = v;
    // 词表在这里解析一次：每 100ms 的弹幕推进循环不该反复解析同一份原文
    dmBlockList_ = core::DanmakuFilter::parseWords(v.toStdString());
    emit danmakuSettingsChanged();
    saveAllState();
}

// ---- R40：界面文案字典（原 QML 单例 Lang.tr）----
// 英文模式下的查找顺序：<exe目录>/lang/en.json（用户可自改自译）→ 内置表 → 原串。
// 外部包在 setLangEn 时重读（语言切换是低频操作；换来"改 json 即时生效"的行为）
namespace {

// R40：内置中→英字典（原 QML 单例 Lang.qml 的 map，迁移到 C++ 侧）。
// 之所以不在 QML：Qt 6.8.3 + 本机构建下 pragma Singleton 的 JS 函数不可用。
// 用户扩充走 <exe目录>/lang/en.json（setLangEn 时重读，改完热切即生效）
const QHash<QString, QString>& langMap()
{
    static const QHash<QString, QString> m = {
        // 通用
        { "确定", "OK" }, { "取消", "Cancel" }, { "关闭", "Close" }, { "清空", "Clear all" },
        { "打开视频开始播放\n拖拽文件进窗口 / Ctrl+O 打开文件",
          "Open a video to start\nDrag files here / Ctrl+O to open" },
        // 控制栏
        { "播放/暂停", "Play/Pause" }, { "上一集", "Previous" }, { "下一集", "Next" },
        { "音轨", "Audio" }, { "字幕轨", "Subtitles" }, { "章节", "Chapters" },
        { "全屏", "Fullscreen" }, { "设置", "Settings" },
        // 设置页
        { "关于", "About" }, { "播放", "Playback" }, { "画面", "Video" }, { "键位", "Hotkeys" },
        { "字幕", "Subtitles" }, { "弹幕显示", "Danmaku" }, { "音频输出", "Audio Output" },
        { "弹弹play（弹幕匹配）", "DanDanPlay (danmaku match)" },
        { "亮色主题", "Light theme" }, { "强调色", "Accent" },
        { "硬件加速解码（D3D11VA，换片后生效）",
          "Hardware decoding (D3D11VA, applies after reopen)" },
        { "播放列表循环", "Loop playlist" },
        { "启动时检查更新", "Check updates at startup" },
        { "亮度", "Brightness" }, { "对比度", "Contrast" },
        { "饱和度", "Saturation" }, { "色温", "Temperature" },
        { "字号", "Size" }, { "延迟", "Delay" },
        { "恢复默认键位", "Reset hotkeys" }, { "改", "Edit" },
        { "windows-player 1.0.0 — 自研内核(C++/FFmpeg/SDL2) + Qt QML 界面",
          "windows-player 1.0.0 — self-built core (C++/FFmpeg/SDL2) + Qt QML UI" },
        // 播放列表/媒体库
        { "清空最近记录", "Clear recent" },
        { "选择视频文件夹", "Choose a video folder" },
        { "已截图：%1", "Screenshot saved: %1" }, { "截图失败", "Screenshot failed" },
        { "字幕已加载", "Subtitle loaded" },
        { "界面语言", "Language" },
    };
    return m;
}

} // namespace

QString PlayerController::langText(const QString& zh) const
{
    if (!langEn_)
        return zh;
    const QString hit = langExternal_.value(zh);
    if (!hit.isEmpty())
        return hit;
    return langMap().value(zh, zh);
}

void PlayerController::setLangEn(bool on)
{
    langEn_ = on;
    // 重读外部语言包：改 json 后热切即生效，无需重启
    langExternal_.clear();
    if (on) {
        QFile f(QCoreApplication::applicationDirPath() + "/lang/en.json");
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            for (auto it = o.begin(); it != o.end(); ++it)
                langExternal_.insert(it.key(), it.value().toString());
        }
    }
    emit langChanged();
    saveAllState();
}

// ---- R27：音频输出（设备选择与热切换 + 重采样参数）----

void PlayerController::syncAudioConfigToPlayer()
{
    core::AudioConfig c;
    c.device = audioDevice_.toStdString();
    c.out_rate = audioOutRate_;
    c.resampler = audioResampler_;
    c.precision = audioPrecision_;
    player_.set_audio_config(c);
}

// 设备列表首项固定是"系统默认"：它不是真实的 SDL 设备项，但用户必须能选回去
//（"拔了耳机想用扬声器"是最常见的诉求），所以显示名与空设备名做一个显式映射
QString PlayerController::currentAudioDevice() const
{
    const QString n = QString::fromStdString(player_.current_audio_device());
    return n.isEmpty() ? QStringLiteral("系统默认") : n;
}

QString PlayerController::audioResampler() const
{
    return QString::fromLatin1(core::resamplerName(audioResampler_));
}

void PlayerController::refreshAudioDevices()
{
    QStringList list;
    list << QStringLiteral("系统默认");
    for (const auto& d : core::VideoPlayer::list_audio_devices())
        list << QString::fromStdString(d);
    if (list == audioDevices_)
        return; // 没变化就不发信号：500ms 轮询下免得 QML 反复重算下拉框
    audioDevices_ = list;
    // 仅在列表真的变化时打一行（含首次）：设备插拔与启动各一次，不会成噪音
    fprintf(stderr, "[audio] 输出设备 %d 个:", (int)list.size() - 1);
    for (int i = 1; i < list.size(); ++i)
        fprintf(stderr, "%s\"%s\"", i > 1 ? " " : " ", list[i].toUtf8().constData());
    fprintf(stderr, "\n");
    emit audioDevicesChanged();
}

void PlayerController::setAudioDevice(const QString& name)
{
    const QString want = (name == QStringLiteral("系统默认")) ? QString() : name;
    if (want == audioDevice_)
        return;
    if (player_.is_open()) {
        // 播放中：热切换。格式一致时 AudioOutput 保留环形缓冲 → 不断播
        std::string err;
        if (!player_.switch_audio_device(want.toStdString(), &err)) {
            audioStatus_ = QStringLiteral("切换失败：%1").arg(QString::fromStdString(err));
            emit audioSettingsChanged();
            return;
        }
        audioStatus_ = QStringLiteral("已切到「%1」，静音 %2 ms（总耗时 %3 ms）")
                           .arg(name)
                           .arg(player_.last_audio_silence_ms(), 0, 'f', 1)
                           .arg(player_.last_audio_switch_ms(), 0, 'f', 0);
    } else {
        audioStatus_ = QStringLiteral("已选「%1」（下次播放时生效）").arg(name);
    }
    audioDevice_ = want;
    syncAudioConfigToPlayer();
    saveAllState();
    emit audioSettingsChanged();
}

void PlayerController::setAudioOutRate(int rate)
{
    // 与 core::resolveOutRate 同口径：0 或超界 = 跟随源采样率
    const int v = (rate < core::kMinOutRate || rate > core::kMaxOutRate) ? 0 : rate;
    if (v == audioOutRate_)
        return;
    audioOutRate_ = v;
    syncAudioConfigToPlayer();
    audioStatus_ = QStringLiteral("输出采样率已改为 %1（下次打开文件生效）")
                       .arg(v == 0 ? QStringLiteral("跟随源") : QString::number(v));
    emit audioSettingsChanged();
    saveAllState();
}

void PlayerController::setAudioResampler(const QString& v)
{
    const core::Resampler r = core::parseResampler(v.toStdString());
    if (r == audioResampler_)
        return;
    audioResampler_ = r;
    syncAudioConfigToPlayer();
    audioStatus_ = QStringLiteral("重采样器已改为 %1（下次打开文件生效）")
                       .arg(QString::fromLatin1(core::resamplerName(r)));
    emit audioSettingsChanged();
    saveAllState();
}

void PlayerController::setAudioSoxrPrecision(double p)
{
    const double v = core::clampPrecision(p);
    if (v == audioPrecision_)
        return;
    audioPrecision_ = v;
    syncAudioConfigToPlayer();
    audioStatus_ = QStringLiteral("soxr 精度已改为 %1（下次打开文件生效）").arg(v, 0, 'f', 0);
    emit audioSettingsChanged();
    saveAllState();
}

void PlayerController::setDanmakuConfig(const QString& id, const QString& secret)
{
    danmaku_.setAppId(id);
    danmaku_.setAppSecret(secret);
    saveAllState();
}

void PlayerController::onEof()
{
    // 读流错误（重试耗尽）不是播完：不跳集，报错暂停等待用户处理
    if (player_.isIoError()) {
        fprintf(stderr, "[playlist] 读流错误（非 EOF）——停止连播\n");
        player_.setPaused(true);
        error_ = QStringLiteral("流读取中断（网络错误或连接超时）");
        emit errorOccurred(error_);
        emit stateChanged();
        return;
    }
    // R34：直播流没有"播完"语义——HLS 列表刷新间隙会报 EOF，连播/暂停都会打断直播
    if (player_.isLive()) {
        fprintf(stderr, "[playlist] EOF（直播流）——忽略\n");
        return;
    }
    // 第七轮 review：current_ == -1 表示"在播的文件不在列表里"，此时没有"下一集"可言——
    // 原判据 ((-1)+1)=0 < size 会跳到列表第 0 项，把正在播的片子莫名换掉
    if (current_ >= 0 && current_ + 1 < playlist_.size()) {
        fprintf(stderr, "[playlist] EOF -> 下一集 %d/%d\n",
                current_ + 2, (int)playlist_.size());
        currentPath_.clear(); // 本集已看完，无需记位置
        playAt(current_ + 1); // 自动连播下一集
    } else if (loopPlaylist_ && !playlist_.isEmpty()) {
        // R18 列表循环：播完回第一集（R16 soak 即此场景）
        fprintf(stderr, "[playlist] EOF -> 循环回第 1 集\n");
        currentPath_.clear();
        playAt(0);
    } else {
        fprintf(stderr, "[playlist] EOF -> 列表播完\n");
        // R16：停在末尾并暂停设备——否则 SDL 回调持续空转 underrun
        //（实测 70s 空转累计 2500+ 次），且时钟停在音频尾造成 sync 日志漂移假象
        player_.setPaused(true);
        // 第八轮 review：**保留 currentPath_**。上面两支清空它是给"紧接着就换片"用的（不必再记位置）；
        // 但本支留在原地，清空后 PlayerController::seek 的"EOF 后重开文件"判据
        // (`player_.finished() && !currentPath_.isEmpty()`) 恒假 → 落到无害的
        // player_.seek()，而解码线程已 join、seek_req_ 无人消费 → 拖进度条静默无效；
        // play() 也只解暂停、线程不会重启。实测：播完后拖进度条无任何反应。
        emit stateChanged();
        // R59：看完关机——仅在"列表真的播完"触发（下一集/循环分支不算看完）
        if (shutdown_mode_ > 0)
            beginShutdownCountdown();
    }
}
