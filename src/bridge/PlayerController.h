// PlayerController.h — 内核与 QML 之间的薄桥接
// 只做状态转发：QML 调 open/pause/resume，内核的帧/EOF 通过信号回到 QML
// M5：播放列表（文件夹/多选导入，EOF 自动连播下一集）
// R2：持久化真相源在 C++——音量/倍速/最近列表/续播位置由本类持有与落盘，
//     main.cpp 在事件循环结束后调 saveAllState()，不依赖 QML 的窗口关闭时机
#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX // R43：windows.h 的 min/max 宏会打断 std::max/std::min（PITFALLS 同坑再现）
#endif
#include <windows.h> // R43：HWND/RegisterHotKey（仅头文件声明用）
#endif
#include <QQuickImageProvider>
#include <QQuickItem>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QSize>
#include <QObject>
#include <atomic>
#include <mutex>

#include "core/VideoPlayer.h"
#include "core/SrtParser.h"
#include "core/DanmakuFilter.h"
#include "VideoFrameSink.h"
#include "VideoImageProvider.h"
#include "DanmakuClient.h"
#include "VideoRhiItem.h"
#ifdef HAVE_LIBASS
#include "AssRenderer.h"
#include <memory>
#endif

class PlayerController : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool playing READ isPlaying NOTIFY stateChanged)
    Q_PROPERTY(bool paused READ isPaused NOTIFY stateChanged)
    Q_PROPERTY(double duration READ duration NOTIFY stateChanged)
    Q_PROPERTY(double position READ position NOTIFY positionChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorOccurred)
    Q_PROPERTY(int videoWidth READ videoWidth NOTIFY stateChanged)
    Q_PROPERTY(int videoHeight READ videoHeight NOTIFY stateChanged)
    // 播放列表（M5）
    Q_PROPERTY(QStringList playlist READ playlist NOTIFY playlistChanged)
    Q_PROPERTY(int currentIndex READ currentIndex NOTIFY playlistChanged)
    Q_PROPERTY(QString currentTitle READ currentTitle NOTIFY stateChanged)
    // R2：启动初值（settings.json）与最近播放列表
    Q_PROPERTY(float initialVolume READ initialVolume CONSTANT)
    Q_PROPERTY(float initialSpeed READ initialSpeed CONSTANT)
    Q_PROPERTY(int initialWidth READ initialWidth CONSTANT)
    Q_PROPERTY(int initialHeight READ initialHeight CONSTANT)
    Q_PROPERTY(QStringList recent READ recent NOTIFY recentChanged)

public:
    explicit PlayerController(QObject* parent = nullptr);

    // R5：RGB 帧交接状态。provider 实例由 Qt 引擎持有（addImageProvider 视重载
    // 而接管指针或内部复制），provider 自身无状态；帧数据统一经此 sink 传递，
    // 生命周期与 controller 一致且早于 engine —— 见 VideoImageProvider.h 的注释
    VideoFrameSink& videoFrameSink() { return video_sink_; }

    Q_INVOKABLE bool open(const QString& path);
    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void seek(double sec);
    // 音量 0.0~1.0（内核 AudioOutput 软件音量）；R2 起由本类记忆
    Q_INVOKABLE void setVolume(float v);
    Q_INVOKABLE float volume() const { return volume_; }
    // 倍速（M4）：0.25~4.0，atempo 变速不变调；R2 起由本类记忆
    Q_INVOKABLE void setSpeed(float s);
    // R46：响度归一化（loudnorm）——开关 + 目标响度（EBU R128 LUFS），随 settings 持久化
    Q_PROPERTY(bool loudnorm READ loudnorm WRITE setLoudnorm NOTIFY settingsChanged)
    Q_PROPERTY(int loudnormI READ loudnormI WRITE setLoudnormI NOTIFY settingsChanged)
    bool loudnorm() const { return player_.loudnorm(); }
    void setLoudnorm(bool on) { player_.setLoudnorm(on); saveAllState(); emit settingsChanged(); }
    int loudnormI() const { return player_.loudnormI(); }
    void setLoudnormI(int i) { player_.setLoudnormI(i); saveAllState(); emit settingsChanged(); }
    // R46：均衡器——0=关 1=人声 2=音乐 3=电影 4=自定义；eqBand(i) 读段增益
    Q_PROPERTY(int eqPreset READ eqPreset WRITE setEqPreset NOTIFY settingsChanged)
    // R93：eqBand(i) 是无 NOTIFY 的 Q_INVOKABLE，10 根滑杆绑在它上面；
    // 换预设/导入设置后不会重算。读一次版本号即可在每次增益变化时刷新。
    Q_PROPERTY(int eqVersion READ eqVersion NOTIFY eqChanged)
    Q_INVOKABLE int eqBand(int i) const { return player_.eqBand(i); }
    Q_INVOKABLE void setEqBand(int i, int db)
    {
        player_.setEqBand(i, db);
        ++eqVersion_;
        emit eqChanged();
        saveAllState();
        emit settingsChanged();
    }
    int eqVersion() const { return eqVersion_; }
    int eqPreset() const { return player_.eqPreset(); }
    void setEqPreset(int p)
    {
        player_.setEqPreset(p);
        ++eqVersion_;
        emit eqChanged();
        saveAllState();
        emit settingsChanged();
    }
    Q_INVOKABLE double audioClock() const { return player_.audio_clock(); } // M3 诊断
    // R20：性能面板多行文本（等宽字体直接展示）
    Q_INVOKABLE QString perfText() const
    {
        // R34：网络流附加码率/直播标记（fmt bit_rate；本地文件该项通常为 0 不展示）
        const int64_t br = player_.streamBitRate();
        QString net;
        if (br > 0)
            net += QString("码率      %1 kbps\n").arg(br / 1000);
        if (player_.isLive())
            net += "直播      是（拖动已禁用）\n";
        return QString("FPS       %1\n"
                       "解码    %2 ms/帧\n"
                       "丢帧      %3\n"
                       "视频队列  %4   音频队列 %5\n"
                       "音频缓冲  %6 s\n"
                       "underrun  %7\n"
                       "解码      %8\n")
                   .arg(player_.real_fps(), 0, 'f', 1)
                   .arg(player_.decode_ms(), 0, 'f', 1)
                   .arg(player_.video_dropped())
                   .arg(player_.vq_size())
                   .arg(player_.aq_size())
                   .arg(player_.audio_buffered(), 0, 'f', 2)
                   .arg(player_.audio_underruns())
                   .arg(hwDecode_ ? "硬解 D3D11VA" : "软解")
             + net;
    }
    // R61：exe 目录（QML 定位外部语言包 lang/en.json 用）
    Q_INVOKABLE QString appDir() const { return QCoreApplication::applicationDirPath(); }
    // R48：视频信息面板（F4）——容器/流/渲染三层结构化信息，等宽展示
    Q_INVOKABLE QString infoText() const
    {
        if (currentPath_.isEmpty())
            return QStringLiteral("未打开文件");
        QFileInfo fi(currentPath_);
        QString s = QStringLiteral("文件      %1\n").arg(fi.fileName());
        // 容器层
        const int64_t br = player_.streamBitRate();
        if (br > 0)
            s += QStringLiteral("容器码率  %1 kbps\n").arg(br / 1000);
        // 视频流
        s += QStringLiteral("视频      %1 %2x%3@%4fps %5\n")
                 .arg(QString::fromStdString(player_.videoCodecName()))
                 .arg(player_.width()).arg(player_.height())
                 .arg(player_.real_fps(), 0, 'f', 2)
                 .arg(QString::fromStdString(player_.videoPixFmtName()));
        // HDR 元数据（R28 判定结果）
        const int hdr = player_.hdrMode();
        s += QStringLiteral("传递函数  %1\n")
                 .arg(hdr == 1 ? "PQ (HDR10)" : hdr == 2 ? "HLG" : "SDR");
        // 音频流
        s += QStringLiteral("音频      %1 %2Hz\n")
                 .arg(QString::fromStdString(player_.audioCodecName()))
                 .arg(player_.audio_sample_rate());
        // 直播语义（R34）
        if (player_.isLive())
            s += "直播      是（拖动已禁用）\n";
        // 轨道数
        s += QStringLiteral("轨道      音频 %1 / 字幕 %2 / 章节 %3\n")
                 .arg(player_.audioTracks().size())
                 .arg(player_.subtitleTracks().size())
                 .arg(player_.chapters().size());
        return s;
    }
    // M3 诊断统计（给 main 的定时打印用）
    uint64_t audioUnderruns() const { return player_.audio_underruns(); }
    uint64_t videoDropped() const { return player_.video_dropped(); }

    // 播放列表（M5）：paths 为本地路径（file:// 前缀由 QML 侧剥掉）
    Q_INVOKABLE void addToPlaylist(const QStringList& paths);
    Q_INVOKABLE void playAt(int index);
    Q_INVOKABLE void clearPlaylist();
    // R32：列表内拖拽排序——把 from 位置的条目移到 to；返回是否成功
    Q_INVOKABLE bool moveInPlaylist(int from, int to);
    // 第八轮 review：目录监视用——把已从磁盘消失的条目从列表移除（内部辅助，不暴露给 QML）
    void removeFromPlaylist(const QString& path);
    // R32：收藏——置顶分组（QSet 持久化到 settings.json）；返回切换后的收藏状态
    Q_INVOKABLE bool toggleFavorite(const QString& path);
    Q_INVOKABLE bool isFavorite(const QString& path) const { return favorites_.contains(path); }
    // R93（第七轮 review UI 挂账）：isFavorite(path) 是 Q_INVOKABLE 无 NOTIFY，星标绑在它上面
    // 建好就不再重算。QML 读一次版本号把绑定接到 favoritesChanged。
    Q_PROPERTY(int favoritesVersion READ favoritesVersion NOTIFY favoritesChanged)
    int favoritesVersion() const { return favoritesVersion_; }
    // R32：文件夹模式监视——整目录入列时调用；新视频文件落盘自动追加进列表
    Q_INVOKABLE void watchFolder(const QString& dir);
    // R49：播放历史统计（全本地 stats.json）——TopN 按累计观看秒排序
    Q_INVOKABLE QVariantList statsTop(int n) const;
    // R93：statsTop(n) 同样是无 NOTIFY 的函数；统计随打开/心跳变化，QML 靠版本号重算
    Q_PROPERTY(int statsVersion READ statsVersion NOTIFY statsChanged)
    int statsVersion() const { return statsVersion_; }
    // ---- R35：键位自定义 ----
    Q_INVOKABLE QString hotkeySequence(const QString& action) const
    {
        return hotkeys_.value(action, hotkeyDefault(action));
    }
    // 返回空串表示改键成功；否则返回冲突的 action 名（冲突检测）
    Q_INVOKABLE QString setHotkey(const QString& action, const QString& sequence);
    Q_INVOKABLE void resetHotkeys();
    // 第七轮 review：键位 / 全局热键的变更代数。QML 侧 `hotkeySequence(x)` / `globalHotkey(x)` 都是
    // Q_INVOKABLE 且没有 NOTIFY，绑定在 delegate 建好后不会重算 → 改键/注册后标签仍是旧值。
    // 让绑定读一次这个版本号即可接上通知
    Q_PROPERTY(int hotkeyVersion READ hotkeyVersion NOTIFY hotkeyChanged)
    int hotkeyVersion() const { return hotkeyVersion_; }
    void bumpHotkeyVersion(); // 递增并发 hotkeyChanged
    Q_INVOKABLE void captureHotkey(const QString& action); // 下一次按键捕获给 action（QML 侧 KeyEvent 转发）
    Q_INVOKABLE void cancelHotkeyCapture(); // 第六轮 review：关窗未完成改键时清捕获态（QML settingsDialog onClosed 调）
    Q_INVOKABLE QString hotkeyDefault(const QString& action) const;
    // R35：QML Keys.onPressed 转发；返回 true=捕获态已消费。完成后发 hotkeyCaptured
    Q_INVOKABLE bool hotkeyKeyEvent(int key, bool ctrl, bool shift, bool alt);
    // ---- R37：A-B 循环 ----
    // markABLoop()：无 A → 记 A；有 A 无 B → 记 B 并启用；全齐 → 清除。返回当前状态文案
    Q_INVOKABLE QString markABLoop();
    Q_PROPERTY(double loopA READ loopA NOTIFY loopChanged)
    Q_PROPERTY(double loopB READ loopB NOTIFY loopChanged)
    double loopA() const { return loopA_; }
    double loopB() const { return loopB_; }
    // ---- R37：书签（按文件存 bookmarks.json）----
    Q_INVOKABLE void bookmarkAdd();                    // 当前位置加书签
    Q_INVOKABLE void bookmarkRemove(int index);        // 删第 index 个
    Q_INVOKABLE void bookmarkJump(int index);          // 跳第 index 个
    Q_INVOKABLE QVariantList bookmarks() const { return bookmarks_; } // 当前文件的书签列表
    Q_PROPERTY(int bookmarkCount READ bookmarkCount NOTIFY bookmarksChanged)
    int bookmarkCount() const { return bookmarks_.size(); }
    // R37 内部：open 时按文件恢复书签列表
    void loadBookmarksFor(const QString& path);
    // ---- R39：主题（亮/暗 + 强调色；settings.json 持久化，Theme 单例 QML 侧读）----
    Q_PROPERTY(bool themeLight READ themeLight WRITE setThemeLight NOTIFY themeChanged)
    Q_PROPERTY(QString accentColor READ accentColor WRITE setAccentColor NOTIFY themeChanged)
    bool themeLight() const { return themeLight_; }
    void setThemeLight(bool on) { themeLight_ = on; emit themeChanged(); saveAllState(); }
    QString accentColor() const { return accentColor_; }
    void setAccentColor(const QString& c) { accentColor_ = c; emit themeChanged(); saveAllState(); }
    // ---- R40：语言（false=中文 true=英文；settings.json 持久化）----
    Q_PROPERTY(bool langEn READ langEn WRITE setLangEn NOTIFY langChanged)
    bool langEn() const { return langEn_; }
    void setLangEn(bool on);
    // R40：界面文案字典查表。原先是 QML 单例 Lang.tr()，但 Qt 6.8.3 + 本机构建下
    // pragma Singleton 的 JS 函数不可用（"Property 'tr' of object Lang is not a
    // function"），下沉到 C++ 后走 Q_INVOKABLE 通道，不受该限制。
    // 未收录的串原样返回（渐进翻译）；英文模式下额外读 <exe目录>/lang/en.json
    Q_INVOKABLE QString langText(const QString& zh) const;

    // ---- R43：全局热键（RegisterHotKey；仅"暂停/下一集"两动作）----
    // 返回空串=注册成功；否则返回失败原因（冲突/系统保留）。key 格式 "Ctrl+Alt+P" 等
    Q_INVOKABLE QString registerGlobalHotkey(const QString& action, const QString& key);
    Q_INVOKABLE void unregisterGlobalHotkey(const QString& action);
    Q_INVOKABLE QString globalHotkey(const QString& action) const
    {
        return globalHotkeys_.value(action);
    }
    // main() 注入主窗口句柄（RegisterHotKey 的目标）；WM_HOTKEY 由过滤器转发到 onGlobalHotkey。
    // R95（O-01）：注入时立即把 settings.json 里保存的全局热键重新注册出去
    void setHotkeyWindow(HWND hwnd);
    void reapplyGlobalHotkeys(); // 按 globalHotkeys_ 重注册（启动 / 导入设置后）
    void onGlobalHotkey(int id); // id: 0=pause 1=next
    // ---- R37：章节（内核 fmt_->chapters；codec 字段挪作起始秒字符串）----
    Q_INVOKABLE QVariantList chaptersList() const;
    Q_PROPERTY(int chapterCount READ chapterCount NOTIFY tracksChanged)
    int chapterCount() const;
    // R86：章节导航——currentChapterIndex 供菜单高亮当前位置；chapterStep(±1) 上/下一章
    // （prev 在章内 >3s 时先回本章开头，再按一次才跳上一章——标准播放器语义）
    Q_INVOKABLE int currentChapterIndex() const;
    Q_INVOKABLE void chapterStep(int dir);
    // ---- R36：进度条悬停缩略图预览 ----
    // 请求某时间点的预览帧（5s 桶粒度磁盘缓存；命中立即返回路径，未命中异步抽帧后发 previewReady）
    Q_INVOKABLE QString requestPreview(const QString& path, double sec);
    Q_PROPERTY(int previewTick READ previewTick NOTIFY previewTickChanged) // 预览完成信号的时间戳
    int previewTick() const { return previewTick_; }
    // R36 内部：缓存路径与抽帧泵
    QString previewCachePath(const QString& path, int bucket) const;
    void pumpPreview();
    // R44：预览缓存上限清理——超 200MB 按 mtime 淘汰最旧，直到 150MB 以下
    void enforcePreviewCacheLimit();
    // 目录枚举：返回按名称排序的视频文件（QML FolderDialog 回调用）
    Q_INVOKABLE QStringList lsDir(const QString& dir, const QStringList& exts) const;

    // R2：最近播放
    Q_INVOKABLE void clearRecent();
    // R24 收尾：媒体库续播进度联动用——当前正在播的文件（EOF/stop 后会清空，空串即无效）。
    // 返回的路径与媒体库条目同口径（绝对路径 + 反斜杠），可直接喂 MediaLibrary::updatePosition。
    // R82：QML 也要调它（换片恢复旋转记忆），补 Q_INVOKABLE
    Q_INVOKABLE QString currentFilePath() const { return currentPath_; }
    // H4：退出前显式停内核——在 engine/VideoRhiItem 析构前 join 视频线程，
    // 避免其窗口期内音频/视频线程仍回调已释放的 rhiItem_（presentYuv UAF）
    void shutdown() { player_.stop(); }
    // teardown 标志：main 在 app.exec() 返回后、销毁 QQmlApplicationEngine 之前
    // 置位。QML 侧的弹幕 item 在 Component.onDestruction 里回写父对象计数，
    // 引擎销毁期间父对象可能已释放 → use-after-free（退出期堆损坏）。
    // C++ 侧置位比 QML 的 onClosing 可靠：后者只在窗口 close 时触发，
    // 而引擎也可能在其他退出路径被销毁
    Q_PROPERTY(bool tearingDown READ tearingDown WRITE setTearingDown NOTIFY tearingDownChanged)
    bool tearingDown() const { return tearing_down_; }
    void setTearingDown(bool on)
    {
        if (tearing_down_ == on)
            return;
        tearing_down_ = on;
        emit tearingDownChanged();
    }
    // R2：窗口尺寸由 QML 变化时同步进来（落盘推迟到 saveAllState）
    Q_INVOKABLE void setWindowSize(int w, int h);
    // R88：窗口位置按屏记忆——savedWinPos 返回 NaN 表示不设置（QML 判 isNaN）；
    // saveWinPos 在关窗时记 x/y + 屏 displayName
    Q_INVOKABLE QPointF savedWinPos() const;
    Q_INVOKABLE void saveWinPos(qreal x, qreal y, const QString& screenName);

    // ---- R6：逐帧与截图 ----
    // 暂停态前进一帧（非暂停返回 false）
    Q_INVOKABLE bool stepFrame() { return player_.stepForward(); }
    // 后退一帧：seek 回上一帧位置（关键帧粒度近似，与 ffplay 同款）
    Q_INVOKABLE void stepBack()
    {
        player_.seek(std::max(0.0, player_.position() - 1.0 / std::max(1.0, player_.fps())));
    }
    // 截图保存目录（图片库/windows-player，QML grabToImage 后 saveToFile 用）
    Q_INVOKABLE QString snapshotsDir() const;
    // R68：截图格式选项——QML grabToImage 的 QImage 交来，按持久化格式/质量落盘
    //（grabToImage 的 saveToFile 无质量参数，JPEG 质量必须走 QImage::save）
    Q_INVOKABLE QString saveSnapshotImage(const QImage& img);
    // R69：频谱带查询（0~1 × 16，QML Canvas 50ms 轮询；越界索引由内核侧挡回 0）
    Q_INVOKABLE QVariantList spectrumBands() const
    {
        QVariantList out;
        for (int i = 0; i < core::VideoPlayer::kSpectrumBands; ++i)
            out.append(player_.spectrum_band(i));
        return out;
    }
    // R69：频谱可视化开关（装饰性功能默认关；持久化）
    Q_PROPERTY(bool spectrumEnabled READ spectrumEnabled WRITE setSpectrumEnabled NOTIFY settingsChanged)
    bool spectrumEnabled() const { return spectrum_enabled_; }
    void setSpectrumEnabled(bool on);
    Q_PROPERTY(QString snapshotFormat READ snapshotFormat WRITE setSnapshotFormat NOTIFY settingsChanged) // "png"/"jpg"
    Q_PROPERTY(int snapshotQuality READ snapshotQuality WRITE setSnapshotQuality NOTIFY settingsChanged)   // 仅 JPEG 生效
    QString snapshotFormat() const { return snapshot_format_; }
    void setSnapshotFormat(const QString& f);
    int snapshotQuality() const { return snapshot_quality_; }
    void setSnapshotQuality(int q);
    // R72：显示比例——0=适应源 1=16:9 2=4:3 3=填满拉伸（几何绑定层实现，与 R50 手势 transform 分层）
    Q_PROPERTY(int aspectMode READ aspectMode WRITE setAspectMode NOTIFY settingsChanged)
    int aspectMode() const { return aspect_mode_; }
    void setAspectMode(int m);
    // R73：播放防休眠——真在播时保持系统/屏幕常亮（SetThreadExecutionState，默认开+持久化）
    Q_PROPERTY(bool preventSleep READ preventSleep WRITE setPreventSleep NOTIFY settingsChanged)
    bool preventSleep() const { return prevent_sleep_; }
    void setPreventSleep(bool on);
    // ---- R30：片段截取 v1（流拷贝，切点对齐关键帧）----
    Q_INVOKABLE void clipMarkStart();  // 标记入点（当前播放位置）
    Q_INVOKABLE void clipMarkEnd();    // 标记出点
    Q_INVOKABLE QString clipExport();  // 导出 [入点,出点) 到同目录 <原名>_clip_<起>-<止>.mp4；立即返回提示文案，完成经 clipExported 通知
    // R47：动图导出——复用片段起止点，ffmpeg 子进程重编码（fmt "gif"/"apng"，质量档 0/1/2）。
    // 异步执行（GUI 不阻塞），完成后发 animationExported(msg)
    Q_INVOKABLE void exportAnimation(const QString& fmt, int quality);
    QString ffmpegExe() const; // R36/R47 共用：exe 旁 → third_party 逐处探测
    // R53：精确剪辑导出——-ss 前置 + 逐帧解码到精确点 + CRF 重编码（帧精确，慢于流拷贝）。
    // 异步子进程，结果走 animationExported（复用 R47 提示通道）
    Q_INVOKABLE void exportClipPrecise();
    QString pickVideoEncoder() const; // R53：硬件编码器探测（nvenc>qsv>amf>libx264，一次缓存）
    // R56：崩溃离线包一键打 zip（dmp + 版本/环境说明 → 桌面 crash-bundle-<时间>.zip）
    Q_INVOKABLE void exportCrashBundle();
    // R60：截图连拍——当前时刻起 N 帧导出 PNG 序列（帧率可选），ffmpeg image2 输出
    Q_INVOKABLE void burstScreenshot(int frames, double fps);
    // R74：连拍最近参数（记忆上次值，settings.json 持久化；clamp 域与内核一致）
    Q_PROPERTY(int burstFrames READ burstFrames WRITE setBurstFrames NOTIFY settingsChanged)
    Q_PROPERTY(double burstFps READ burstFps WRITE setBurstFps NOTIFY settingsChanged)
    int burstFrames() const { return burst_frames_; }
    double burstFps() const { return burst_fps_; }
    void setBurstFrames(int n);
    void setBurstFps(double f);
    // R75：章节标记（EDL 简版）——会话级标记列表 + OBS/YouTube 兼容文本导出。
    // 标记不持久化：章节编辑是显式操作，换片（open）即清空
    Q_INVOKABLE void markChapter();             // 当前位置追加一章（自动命名"章节 N"）
    Q_INVOKABLE void clearChapterMarks();       // 清空本片所有标记
    Q_INVOKABLE QString exportChapterText();    // 导出 <M:SS> 标题 行到视频同目录 .txt
    Q_INVOKABLE QVariantList chapterMarks() const; // QML 列表展示 [{pos,title}]
    // R82：视频旋转按片记忆（rotation.json，复用 readJson/writeJson 原子模式）——
    // 竖拍片转一次以后自动记得；QML 换片（stateChanged）恢复、手势结束保存
    Q_INVOKABLE double rotFor(const QString& path) const;
    Q_INVOKABLE void saveRot(const QString& path, double deg);
    // R85：字幕样式预设——四参数（字号/边距/双语间距/次行颜色）打包存 presets.json；
    // 应用链写回既有 setter（单一真值源仍是各参数本身，预设只是快照）
    Q_PROPERTY(QVariantList subtitlePresets READ subtitlePresets NOTIFY settingsChanged)
    Q_PROPERTY(QString activeSubtitlePreset READ activeSubtitlePreset NOTIFY settingsChanged)
    QVariantList subtitlePresets() const;
    QString activeSubtitlePreset() const { return active_preset_; }
    Q_INVOKABLE void saveSubtitlePreset(const QString& name);  // 当前四参数存为命名预设
    Q_INVOKABLE QString applySubtitlePreset(const QString& name); // 返回提示文案
    Q_INVOKABLE void deleteSubtitlePreset(const QString& name);
    // R76：设置导出/导入（settings.json 迁移）——导出补 schemaVersion，导入校验后热应用
    Q_INVOKABLE QString exportSettings();       // 返回提示文案（成功含路径）
    Q_INVOKABLE QString importSettings(const QString& path); // 校验失败返回原因；成功热应用
    // R79：自动跳过片头/片尾——open 后台 blackdetect 预扫（前 90s/后 60s 窗口），
    // 结果 md5 缓存；片头黑段内自动 seek 越过，片尾黑段起点提示。默认关（预扫有 IO 成本）
    Q_PROPERTY(bool skipIntroOutro READ skipIntroOutro WRITE setSkipIntroOutro NOTIFY settingsChanged)
    bool skipIntroOutro() const { return skip_intro_outro_; }
    void setSkipIntroOutro(bool on);
    // R67：字幕偏移导出（R57 挂账）——当前外挂 srt 按 subDelay_ 平移重写落盘
    Q_INVOKABLE QString exportShiftedSrt();
    Q_PROPERTY(double clipStart READ clipStart NOTIFY clipChanged)
    Q_PROPERTY(double clipEnd READ clipEnd NOTIFY clipChanged)
    double clipStart() const { return clipStart_; }
    double clipEnd() const { return clipEnd_; }

    // ---- 字幕（R3）----
    Q_PROPERTY(QString subtitleText READ subtitleText NOTIFY subtitleTextChanged)
    Q_PROPERTY(bool subtitleEnabled READ subtitleEnabled WRITE setSubtitleEnabled NOTIFY subtitleChanged)
    Q_PROPERTY(double subtitleDelay READ subtitleDelay WRITE setSubtitleDelay NOTIFY subtitleChanged)
    Q_PROPERTY(double subtitleScale READ subtitleScale WRITE setSubtitleScale NOTIFY subtitleChanged)
    Q_PROPERTY(int subtitleOffsetY READ subtitleOffsetY WRITE setSubtitleOffsetY NOTIFY subtitleChanged)
    // R58：音轨延迟（秒，-5~5）——音画不同步补偿（正=音频推迟/画面提前）；实时生效 + 持久化
    Q_PROPERTY(double audioDelay READ audioDelay WRITE setAudioDelay NOTIFY settingsChanged)
    double audioDelay() const { return player_.audio_delay(); }
    void setAudioDelay(double d) { player_.set_audio_delay(d); saveAllState(); emit settingsChanged(); }
    // R59：看完关机模式——0=无 1=睡眠 2=关机；列表播完（onEof 末支）触发 60s 倒数，可取消
    Q_PROPERTY(int afterPlayShutdown READ afterPlayShutdown WRITE setAfterPlayShutdown NOTIFY settingsChanged)
    int afterPlayShutdown() const { return shutdown_mode_; }
    void setAfterPlayShutdown(int m);
    Q_INVOKABLE void cancelShutdownCountdown(); // 倒数期间用户操作（开新片/改设置）可取消
    // R65：媒体信息惰性探测（播放列表列显示用）——异步 ffprobe + 进程内缓存，结果经 mediaInfoReady 刷 QML
    Q_INVOKABLE void mediaInfoBrief(const QString& path);
    Q_INVOKABLE QString mediaInfoCached(const QString& path) const; // delegate 渲染时取缓存
    Q_PROPERTY(QString playlistModelVersion READ playlistModelVersion NOTIFY mediaInfoReady) // 触发 ListView 重查
    QString playlistModelVersion() const { return QString::number(mediaInfoGen_); }
    // 加载 srt；文件不存在/无有效条目返回 false（并清空当前字幕）
    Q_INVOKABLE bool loadSubtitle(const QString& path);
    Q_INVOKABLE void setSubtitleEnabled(bool on);
    Q_INVOKABLE void setSubtitleDelay(double sec); // 秒，可负
    Q_INVOKABLE void setSubtitleScale(double s);   // R17：字号缩放 0.5~3.0
    // R45：双语叠放（间距 0~60 PlayRes 像素，0=关；次行颜色 #RRGGBB）。随 settings 持久化
    Q_PROPERTY(int subBilingualGap READ subBilingualGap WRITE setSubBilingualGap NOTIFY settingsChanged)
    Q_PROPERTY(QString subSecondColor READ subSecondColor WRITE setSubSecondColor NOTIFY settingsChanged)
    int subBilingualGap() const { return subBilingualGap_; }
    void setSubBilingualGap(int g);
    QString subSecondColor() const { return subSecondColor_; }
    void setSubSecondColor(const QString& c);
    // R45 内部：#RRGGBB → ASS &H00BBGGRR（libass 文本色序，见 AssCompose.h 注释）
    std::string subSecondColorAss() const;
    Q_INVOKABLE void setSubtitleOffsetY(int px);   // R17：垂直位置偏移（±，px）
    // R45：字幕全文搜索——返回 [{start, text}, ...]（大小写不敏感，空关键词 = 空列表）
    Q_INVOKABLE QVariantList searchSubtitles(const QString& keyword);
    // R25：特效字幕（libass）是否接管了字幕绘制。为 true 时 QML 必须隐藏纯文本字幕层，
    // 否则同一句话会被画两遍（QML Text 一层 + GPU 字幕一层）。
    // 只有 GPU(YUV) 渲染路径 + libass 可用时才为 true；RGB 回退路径下仍走 QML 文本层。
    Q_PROPERTY(bool subtitleGpuActive READ subtitleGpuActive NOTIFY subtitleGpuActiveChanged)
    bool subtitleGpuActive() const { return subtitleGpuActive_.load(); }
    // R18：设置页
    Q_PROPERTY(bool hwDecode READ hwDecode WRITE setHwDecode NOTIFY settingsChanged)
    Q_PROPERTY(bool loopPlaylist READ loopPlaylist WRITE setLoopPlaylist NOTIFY settingsChanged)
    // R29：画面调节（0 值/1 值即原样；随 settings 持久化，换片后仍生效）
    Q_PROPERTY(double videoBrightness READ videoBrightness WRITE setVideoBrightness NOTIFY settingsChanged)
    Q_PROPERTY(double videoContrast READ videoContrast WRITE setVideoContrast NOTIFY settingsChanged)
    Q_PROPERTY(double videoSaturation READ videoSaturation WRITE setVideoSaturation NOTIFY settingsChanged)
    Q_PROPERTY(double videoTemp READ videoTemp WRITE setVideoTemp NOTIFY settingsChanged)
    bool hwDecode() const { return hwDecode_; }
    void setHwDecode(bool on);
    bool loopPlaylist() const { return loopPlaylist_; }
    void setLoopPlaylist(bool on);
    double videoBrightness() const { return videoBrightness_; }
    double videoContrast() const { return videoContrast_; }
    double videoSaturation() const { return videoSaturation_; }
    double videoTemp() const { return videoTemp_; }
    // 统一入口：把四参数应用到 rhiItem_（setVideoXxx 内部调用）
    void applyVideoAdjust();
    void setVideoBrightness(double v) { videoBrightness_ = std::clamp(v, -1.0, 1.0); applyVideoAdjust(); emit settingsChanged(); }
    void setVideoContrast(double v) { videoContrast_ = std::clamp(v, 0.0, 2.0); applyVideoAdjust(); emit settingsChanged(); }
    void setVideoSaturation(double v) { videoSaturation_ = std::clamp(v, 0.0, 2.0); applyVideoAdjust(); emit settingsChanged(); }
    void setVideoTemp(double v) { videoTemp_ = std::clamp(v, -1.0, 1.0); applyVideoAdjust(); emit settingsChanged(); }
    // R19：弹幕开关（时间轴由内部 100ms 定时器对照 position 推进）
    Q_PROPERTY(bool danmakuEnabled READ danmakuEnabled WRITE setDanmakuEnabled NOTIFY settingsChanged)
    bool danmakuEnabled() const { return danmakuEnabled_; }
    void setDanmakuEnabled(bool on);
    Q_INVOKABLE void setDanmakuConfig(const QString& id, const QString& secret);
    Q_INVOKABLE QString danmakuAppId() const { return danmaku_.appId(); }
    Q_INVOKABLE QString danmakuSecret() const { return danmaku_.appSecret(); }

    // ---- R26：弹幕体验（字号/不透明度/显示区域/密度/屏蔽词/与字幕避让）----
    // 统一用一根 danmakuSettingsChanged 通知，QML 侧全部即时生效（不需要重开文件）。
    // 持久化走 settings.json —— 项目从 R2 起就是 JSON 落盘，没有用 QSettings。
    Q_PROPERTY(double danmakuScale READ danmakuScale WRITE setDanmakuScale NOTIFY danmakuSettingsChanged)
    Q_PROPERTY(double danmakuOpacity READ danmakuOpacity WRITE setDanmakuOpacity NOTIFY danmakuSettingsChanged)
    Q_PROPERTY(int danmakuAreaPercent READ danmakuAreaPercent WRITE setDanmakuAreaPercent NOTIFY danmakuSettingsChanged)
    Q_PROPERTY(int danmakuMaxOnScreen READ danmakuMaxOnScreen WRITE setDanmakuMaxOnScreen NOTIFY danmakuSettingsChanged)
    Q_PROPERTY(bool danmakuAvoidSubtitle READ danmakuAvoidSubtitle WRITE setDanmakuAvoidSubtitle NOTIFY danmakuSettingsChanged)
    Q_PROPERTY(QString danmakuBlockWords READ danmakuBlockWords WRITE setDanmakuBlockWords NOTIFY danmakuSettingsChanged)
    double danmakuScale() const { return dmScale_; }
    double danmakuOpacity() const { return dmOpacity_; }
    int danmakuAreaPercent() const { return dmAreaPercent_; }
    int danmakuMaxOnScreen() const { return dmMaxOnScreen_; }
    bool danmakuAvoidSubtitle() const { return dmAvoidSubtitle_; }
    QString danmakuBlockWords() const { return dmBlockWords_; }
    void setDanmakuScale(double v);          // 0.5 ~ 2.0
    void setDanmakuOpacity(double v);        // 0.1 ~ 1.0
    void setDanmakuAreaPercent(int v);       // 10 ~ 100（占视频区高度百分比）
    void setDanmakuMaxOnScreen(int v);       // 1 ~ 300（同屏最大条数 = 密度）
    void setDanmakuAvoidSubtitle(bool on);   // 弹幕区给字幕让位
    void setDanmakuBlockWords(const QString& v); // 原文；词表在 setter 里解析一次

    // ---- R27：音频输出（设备选择与热切换 + 重采样参数）----
    // 设备切换**立即生效且不断播**（环形缓冲保留）；采样率/重采样器改动在下次打开
    // 文件时生效——重建重采样器会丢掉内部延迟样本并让时钟跳变，代价大于收益。
    // 持久化同样走 settings.json（项目自 R2 起统一 JSON，不用 QSettings）
    Q_PROPERTY(QStringList audioDevices READ audioDevices NOTIFY audioDevicesChanged)
    Q_PROPERTY(QString currentAudioDevice READ currentAudioDevice WRITE setAudioDevice NOTIFY audioSettingsChanged)
    Q_PROPERTY(int audioOutRate READ audioOutRate WRITE setAudioOutRate NOTIFY audioSettingsChanged)
    Q_PROPERTY(QString audioResampler READ audioResampler WRITE setAudioResampler NOTIFY audioSettingsChanged)
    Q_PROPERTY(double audioSoxrPrecision READ audioSoxrPrecision WRITE setAudioSoxrPrecision NOTIFY audioSettingsChanged)
    // 当前链路是否真的在做重采样。为 false 时重采样器设置**不参与**（同率直通），
    // 设置页据此给出提示，避免把"配了没生效"误判成 bug
    Q_PROPERTY(bool audioResamplingActive READ audioResamplingActive NOTIFY audioSettingsChanged)
    // 最近一次设备操作结果（"已切换，耗时 38 ms" / 失败原因），设置页直接显示
    Q_PROPERTY(QString audioStatus READ audioStatus NOTIFY audioSettingsChanged)
    QStringList audioDevices() const { return audioDevices_; }
    QString currentAudioDevice() const;
    int audioOutRate() const { return audioOutRate_; }
    QString audioResampler() const;
    double audioSoxrPrecision() const { return audioPrecision_; }
    bool audioResamplingActive() const { return player_.audio_resampling_active(); }
    QString audioStatus() const { return audioStatus_; }
    Q_INVOKABLE void refreshAudioDevices();
    void setAudioDevice(const QString& name);
    void setAudioOutRate(int rate);             // 0 = 跟随源；否则视为 Hz
    void setAudioResampler(const QString& v);   // "swr" / "soxr"
    void setAudioSoxrPrecision(double p);       // 15 ~ 33

    QString subtitleText() const { std::lock_guard<std::mutex> lk(subMu_); return subtitleText_; }
    bool subtitleEnabled() const { return subEnabled_; }
    double subtitleDelay() const { return subDelay_; }
    double subtitleScale() const { return subScale_; }
    int subtitleOffsetY() const { return subOffsetY_; }

    // ---- 轨道（R4）：换轨用"记录位置后换流重开"实现 ----
    Q_PROPERTY(QVariantList audioTracks READ audioTracksQ NOTIFY tracksChanged)
    Q_PROPERTY(QVariantList subtitleTracks READ subtitleTracksQ NOTIFY tracksChanged)
    Q_PROPERTY(int currentAudioTrack READ currentAudioTrack NOTIFY tracksChanged)
    Q_PROPERTY(int currentSubtitleTrack READ currentSubtitleTrack NOTIFY tracksChanged)
    Q_INVOKABLE void switchAudioTrack(int streamIndex);
    Q_INVOKABLE void switchSubtitleTrack(int streamIndex); // -1 = 关闭内挂字幕
    QVariantList audioTracksQ() const;
    QVariantList subtitleTracksQ() const;
    int currentAudioTrack() const { return player_.audioStream(); }
    int currentSubtitleTrack() const { return player_.subtitleStream(); }

    // ---- R5：GPU YUV 渲染 ----
    // 0 = RGB 路径（QML Image），1 = YUV GPU 路径（VideoRhiItem）；视频线程按帧能力切换
    Q_PROPERTY(int renderMode READ renderMode NOTIFY renderModeChanged)
    Q_INVOKABLE void attachRhiItem(QQuickItem* item);
    int renderMode() const { return renderMode_.load(); }

    // R2：落盘全部状态（续播位置 + 设置）。main.cpp 在 app.exec() 返回后调用
    void saveAllState();

    QStringList playlist() const { return playlist_; }
    // R55：智能排序开关（剧名-季-集自然排序；settings.json 持久化，即时重排）
    Q_PROPERTY(bool smartSort READ smartSort WRITE setSmartSort NOTIFY settingsChanged)
    bool smartSort() const { return smart_sort_; }
    void setSmartSort(bool on);
    int currentIndex() const { return current_; }
    QString currentTitle() const
    {
        return current_ >= 0 && current_ < playlist_.size()
            ? playlist_[current_].section('/', -1) : QString();
    }

    bool isPlaying() const { return player_.is_open(); }
    bool isPaused() const { return player_.is_paused(); }
    double duration() const { return player_.duration(); }
    double position() const { return player_.position(); }
    QString error() const { return error_; }
    int videoWidth() const { return player_.width(); }
    int videoHeight() const { return player_.height(); }

    float initialVolume() const { return volume_; }
    float initialSpeed() const { return speed_; }
    int initialWidth() const { return winW_; }
    int initialHeight() const { return winH_; }
    QStringList recent() const { return recent_; }

signals:
    void clipChanged(); // R30：片段起止点变化
    void loopChanged(); // R37：A-B 循环状态变化
    void bookmarksChanged(); // R37：书签变化
    void themeChanged(); // R39：主题变化
    void langChanged(); // R40：语言变化
    void hotkeyCaptured(const QString& action, const QString& conflict); // R35：捕获完成（conflict 空=成功）
    void previewTickChanged(); // R36：一张预览图抽好了（QML 重查 previewTick）
    void animationExported(const QString& msg); // R47：动图导出完成（msg 含结果路径或失败原因）
    void clipExported(const QString& msg);      // R95（O-10）：流拷贝片段导出完成（异步，主线程发）
    void mediaInfoReady(); // R65：一条播放列表媒体信息探测完成（QML 借 playlistModelVersion 重查缓存）
    // R93：无 NOTIFY 的 Q_INVOKABLE 绑定源专用（收藏星标 / 统计榜 / EQ 滑杆）
    void favoritesChanged();
    void statsChanged();
    void eqChanged();
    void stateChanged();
    void positionChanged();
    void errorOccurred(const QString& message);
    void frameReady();          // 新帧已写入 provider，QML 轮换 requestId 重取
    void playbackFinished();
    void playlistChanged();
    void recentChanged();
    void resumedAt(double sec); // R2：从续播位置接着播（QML 显示提示）
    void subtitleTextChanged();
    void subtitleChanged();
    void subtitleGpuActiveChanged();
    void tracksChanged();
    void settingsChanged();
    void tearingDownChanged(); // teardown 标志变化（QML 销毁期行为守卫）
    void danmakuLine(const QString& text, int color, int mode); // R19/R26：到期弹幕（主线程发，带模式）
    void danmakuStatus(const QString& text);
    void danmakuSettingsChanged(); // R26：弹幕体验设置变更（字号/不透明度/区域/密度/屏蔽词/避让）
    void audioDevicesChanged();    // R27：输出设备列表变化（插拔/刷新）
    void audioSettingsChanged();   // R27：音频输出设置或设备状态变更
    void hotkeyChanged();          // 第七轮 review：键位/全局热键变更（QML 靠 hotkeyVersion 刷新标签）
    void renderModeChanged();

private slots:
    void onEof();               // EOF → 自动连播下一集

private:
    void loadState();           // 构造时从 settings.json 恢复
    // R27：把当前音频设置灌进播放内核（open() 前取用）。所有 setter 与 loadState 都调它，
    // 这样三条 open 路径（打开文件/换轨重开/重开当前文件）自动带上正确配置，无需逐处插桩
    void syncAudioConfigToPlayer();
    // R27：open 之后通知音频相关属性变化。设备实际采样率（决定 audioResamplingActive）
    // 与当前设备名（可能因配置设备不存在而回退默认）都只有 open 之后才知道，
    // 不显式发信号的话 QML 会一直显示打开文件前的旧值
    void notifyAudioStateAfterOpen();
    void pushRecent(const QString& path);
    // 切走当前文件前记录续播位置（playAt/open 复用）
    void stashPosition();
    // 续播位置读写（resume.json，仅 C++ 内部使用）
    double resumePosition(const QString& path) const;
    void rememberPosition(const QString& path, double pos, double duration);
    // 视频线程每帧调用：按 pos+delay 换当前字幕行（subs_ 与主线程互斥）
    void updateSubtitle(double pos);
#ifdef HAVE_LIBASS
    // R25：视频线程每帧调用——驱动 libass 渲染并把位图喂给渲染件（assMu_ 保护 AssRenderer）
    void updateAssSubtitle(double pos);
    // R25：把内挂字幕块喂给 libass（demux 逐块到达，走"空 track + 增量追加事件"）
    void feedInternalSubToAss(double start, double end, const std::string& text);
#endif
    // R25：清空内挂字幕缓存；若 libass 当前内容正是内挂字幕喂进去的，一并卸载
    void clearInternalSubs();
    // R4：换轨重开（绕过 open() 的续播/最近列表逻辑），pos 为回跳位置
    void reopenAt(double pos, int audioPref, int subPref);

    // R4：内挂字幕流式缓存（demux 线程回调经 Queued 投递，视频线程读）
    struct InternalSub { double start = 0, end = 0; QString text; };

    core::VideoPlayer player_;
    // R5：RGB 帧交接状态（provider 实例本身由 Qt 引擎持有，此处只留数据状态）
    VideoFrameSink video_sink_;
    QString error_;
    // teardown 守卫（见 setTearingDown 注释）：false=正常运行，true=QML 树正在销毁
    bool tearing_down_ = false;
    QStringList playlist_;
    bool smart_sort_ = false; // R55：智能排序开关（剧名-季-集自然排序）
    int shutdown_mode_ = 0;   // R59：看完关机模式 0=无 1=睡眠 2=关机（不持久化——每次会话重新决定，误触发代价高）
    QTimer* shutdownTimer_ = nullptr; // R59：60s 倒数（期间可取消）
    void beginShutdownCountdown(); // R59：列表播完 → 启动倒数
    void fireShutdownAction();     // R59：倒数到点 → 睡眠/关机
    int current_ = -1;

    // R2 持久化真相源
    QString currentPath_;       // 正在播的文件（列表内外都追踪）
    float volume_ = 1.0f;
    float speed_ = 1.0f;
    int winW_ = 0, winH_ = 0;
    QStringList recent_;

    // R3 字幕（subs_ 视频线程读/主线程写，subMu_ 保护）
    std::vector<core::SubtitleEntry> subs_;
    // R93（第七轮 review 桥接挂账）：是否存在**已生效**的外挂字幕。不能再用 subs_.empty() 判断——
    // 外挂 .ass 走 libass 原生路径、不进 subs_，旧判据会让内挂流同时喂进 libass 造成叠字，
    // 并把 assFedInternal_ 置真，换轨时 clear() 连外挂 track 一起清掉。
    bool extSubActive_ = false;
    QString subPath_; // R67：当前外挂字幕源路径（偏移导出用；空=无外挂或内挂）
    QString snapshot_format_ = "png"; // R68：截图格式（png/jpg）
    int snapshot_quality_ = 90;       // R68：JPEG 质量（1~99，PNG 忽略）
    bool spectrum_enabled_ = false;   // R69：频谱可视化（默认关）
    int aspect_mode_ = 0;             // R72：显示比例（0=适应源）
    bool prevent_sleep_ = true;       // R73：播放防休眠（默认开；后台听歌用户可关）
    int burst_frames_ = 8;            // R74：连拍最近帧数（记忆上次值）
    double burst_fps_ = 6.0;          // R74：连拍最近采样率
    // R75：章节标记（会话级，按时间升序；换片清空）
    std::vector<std::pair<double, QString>> chapter_marks_;
    // R79：黑帧预扫（片头/片尾跳过）——blackScanPath_ 守护换片竞态（结果只对当前片生效）
    bool skip_intro_outro_ = false;
    QProcess* blackProc_ = nullptr;
    QString blackScanPath_;
    double introEnd_ = -1.0, outroStart_ = -1.0; // <0 = 无黑段/未扫
    bool outroNotified_ = false;
    void startBlackScan(const QString& path); // 预扫两窗口（头/尾链式），完成落缓存+应用
    // R92：换片/关闭时强杀预扫进程（第五轮 review 挂账：连按 PgDown 会堆积解码进程，
    // 且尾窗口进程从未记入 blackProc_，换片后仍在后台扫旧文件）
    void stopBlackScan();
    void applyBlackResult();                 // 预扫结果应用（片头黑段内自动 seek 越过）
    void checkOutroNotice(); // positionChanged 一次性提示"实质播完"
    void updateSleepPrevention();     // R73：stateChanged → 单点重算电源请求
    mutable std::mutex subMu_;
    QString subtitleText_;
    bool subEnabled_ = true;
    double subDelay_ = 0.0;
    double subScale_ = 1.0;
    // R45：双语叠放（间距 0=关；次行颜色空=默认浅灰）
    int subBilingualGap_ = 0;
    QString subSecondColor_;
    QString active_preset_; // R85：当前字幕样式预设名（纯显示；参数真值仍是各成员）
    // R30：片段截取起止点（<0 = 未标记）
    double clipStart_ = -1.0, clipEnd_ = -1.0;
    bool clipExporting_ = false; // R95（O-10）：流拷贝导出后台任务进行中（防重入）
    // R37：A-B 循环（<0 = 未标记；B> A 时内核门卫启用）
    double loopA_ = -1.0, loopB_ = -1.0;
    // R37：当前文件的书签（秒数组；bookmarks.json 持久化）
    QVariantList bookmarks_;
    // R32：收藏集合（置顶分组；settings.json 持久化）
    QSet<QString> favorites_;
    // R49：播放历史统计（stats.json 全本地，无网络上报）
    QTimer* statsTimer_ = nullptr; // 10s 心跳：播放中累积观看秒
    QJsonObject stats_;            // path -> {count, seconds, maxPos, duration, last, finished}
    int statsVersion_ = 0;         // R93：statsChanged 代数（QML 重算 statsTop）
    int favoritesVersion_ = 0;     // R93：收藏变化代数（QML 重算 isFavorite）
    int eqVersion_ = 0;            // R93：EQ 增益变化代数（QML 重算 eqBand）
    void statsHeartbeat(); // 心跳：播放中累积 10s 观看时长 + 更新位置/完成度
    void saveStats();      // stats.json 原子落盘（readJson/writeJson 同模式）
    // R35：键位表（action→sequence；空 = 用默认）与捕获态
    QHash<QString, QString> hotkeys_;
    QString captureAction_; // 非空 = 正在为该 action 捕获下一个按键
    // R39：主题（settings.json 持久化；Theme 单例 QML 侧经 Connections 同步）
    bool themeLight_ = false;
    QString accentColor_; // 空 = 用 Theme 默认
    // R40：语言（false=中文 true=英文）
    bool langEn_ = false;
    // R40：英文界面字典。内置表见 .cpp 的 kLangMap，外部包 lang/en.json 合并于此
    QHash<QString, QString> langExternal_;
    // R43：全局热键（RegisterHotKey；action→"Ctrl+Alt+X"；注册表持久化到 settings.json）
    QHash<QString, QString> globalHotkeys_;
    int hotkeyVersion_ = 0; // 第七轮 review：键位/全局热键变更代数（见 hotkeyVersion 属性）
    HWND hotkeyHwnd_ = nullptr; // main() 注入；0=不可注册（如未初始化）
    // R36：预览抽帧（ffmpeg 子进程串行；最后请求优先，悬停快速划过不排队旧请求）
    QProcess* previewProc_ = nullptr;
    QString previewCurKey_;   // 正在抽的桶 key（"path|bucket"）
    QString previewLastPath_; // 抽好后写回的图片路径
    int previewTick_ = 0;
    QStringList previewQueue_; // 待抽桶 key
    QSet<QString> previewPending_; // 已入队/在抽的桶（去重）
    // R32：文件夹监视（目录变更 → 新视频文件自动追加）
    QFileSystemWatcher* watcher_ = nullptr;
    int subOffsetY_ = 0;
    bool hwDecode_ = true;
    bool loopPlaylist_ = false;
    // R29：画面调节（默认即原样：亮度 0、对比度/饱和度 1、色温 0）
    double videoBrightness_ = 0.0, videoContrast_ = 1.0, videoSaturation_ = 1.0, videoTemp_ = 0.0;
    DanmakuClient danmaku_;            // R19
    bool danmakuEnabled_ = true;
    // R26：弹幕体验设置。dmBlockList_ 是 dmBlockWords_ 的解析结果，只在 setter 里重算一次 ——
    // 每 100ms 的弹幕推进循环不该反复解析同一份原文（两者都只被主线程访问，无需加锁）
    double dmScale_ = 1.0;
    double dmOpacity_ = 0.9;
    int dmAreaPercent_ = 45;
    int dmMaxOnScreen_ = 60;
    bool dmAvoidSubtitle_ = true;
    QString dmBlockWords_;
    std::vector<std::string> dmBlockList_;
    // R65：播放列表媒体信息惰性探测缓存（path → "24:31 · 1920x1080"）
    QHash<QString, QString> mediaInfoCache_;
    mutable std::mutex mediaInfoMu_; // mediaInfoCached 为 const，锁需 mutable
    std::atomic<int> mediaInfoGen_{0}; // 缓存变化代数（QML playlistModelVersion 触发重查）
    QTimer* dmTimer_ = nullptr;        // 弹幕时间轴推进
    int dmIdx_ = 0;
    std::vector<InternalSub> internalSubs_; // R4 内挂字幕（同一把锁保护）
    int audioPref_ = -1;  // R4 用户选定的流偏好（重开时保持）
    int subPref_ = -1;

    // R27 音频输出设置
    QStringList audioDevices_;     // 首项固定为"系统默认"（对应空设备名）
    QString audioDevice_;          // 空 = 系统默认
    int audioOutRate_ = 0;         // 0 = 跟随源采样率
    core::Resampler audioResampler_ = core::Resampler::Swr;
    double audioPrecision_ = core::kDefaultPrecision;
    QString audioStatus_;          // 最近一次设备操作结果（设置页显示，不落盘）
    QTimer* audioDevTimer_ = nullptr; // 设备热插拔轮询（SDL 事件只在主线程 poll）

    // R5 GPU 渲染接线
    VideoRhiItem* rhiItem_ = nullptr;
    std::atomic<int> renderMode_{0};
    // R25：字幕是否走 GPU 叠加层。声明在无条件区，因为 subtitleGpuActive() 的
    // inline getter 在任何编译配置下都要能编过（没有 libass 时恒为 false）
    std::atomic<bool> subtitleGpuActive_{false};
    // R25：视频显示区在窗口里的高度。字幕垂直偏移要做量纲换算
    // （QML 的 offsetY 是窗口像素，libass 的平移是视频帧像素），存 atomic 是为了
    // 让视频线程不必去读 QQuickItem 的属性（GUI 对象不该跨线程碰）
    std::atomic<double> videoAreaH_{0.0};
#ifdef HAVE_LIBASS
    // R25 特效字幕：assRen_ 由视频线程 render、主线程装载与改样式，assMu_ 保护
    std::unique_ptr<AssRenderer> assRen_;
    std::mutex assMu_;
    // 已经向渲染件下发过"无字幕"，避免每帧重复下发（关闭字幕/离开字幕区时用）
    bool assSubSuppressed_ = false;
    // libass 当前 track 的内容是否来自内挂字幕流（用来判断"关掉内挂字幕"时要不要卸载）。
    // 只在主线程访问（装载/清空/切轨都在主线程），故用普通 bool。
    bool assFedInternal_ = false;
#endif
};
