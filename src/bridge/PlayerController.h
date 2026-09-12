// PlayerController.h — 内核与 QML 之间的薄桥接
// 只做状态转发：QML 调 open/pause/resume，内核的帧/EOF 通过信号回到 QML
// M5：播放列表（文件夹/多选导入，EOF 自动连播下一集）
#pragma once

#include <QQuickImageProvider>
#include <QString>
#include <QStringList>
#include <QObject>

#include "core/VideoPlayer.h"
#include "VideoImageProvider.h"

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

public:
    explicit PlayerController(QObject* parent = nullptr);

    VideoImageProvider* imageProvider() { return &image_provider_; }

    Q_INVOKABLE bool open(const QString& path);
    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void seek(double sec) { player_.seek(sec); emit positionChanged(); }
    // 音量 0.0~1.0（内核 AudioOutput 软件音量）
    Q_INVOKABLE void setVolume(float v) { player_.set_audio_volume(v); }
    Q_INVOKABLE float volume() const { return player_.audio_volume(); }
    // 倍速（M4）：0.25~4.0，atempo 变速不变调
    Q_INVOKABLE void setSpeed(float s) { player_.set_playback_speed(s); }
    Q_INVOKABLE double audioClock() const { return player_.audio_clock(); } // M3 诊断
    // M3 诊断统计（给 main 的定时打印用）
    uint64_t audioUnderruns() const { return player_.audio_underruns(); }
    uint64_t videoDropped() const { return player_.video_dropped(); }

    // 播放列表（M5）：paths 为本地路径（file:// 前缀由 QML 侧剥掉）
    Q_INVOKABLE void addToPlaylist(const QStringList& paths);
    Q_INVOKABLE void playAt(int index);
    Q_INVOKABLE void clearPlaylist();
    // 目录枚举：返回按名称排序的视频文件（QML FolderDialog 回调用）
    Q_INVOKABLE QStringList lsDir(const QString& dir, const QStringList& exts) const;

    QStringList playlist() const { return playlist_; }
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

signals:
    void stateChanged();
    void positionChanged();
    void errorOccurred(const QString& message);
    void frameReady();          // 新帧已写入 provider，QML 轮换 requestId 重取
    void playbackFinished();
    void playlistChanged();

private slots:
    void onEof();               // EOF → 自动连播下一集

private:
    core::VideoPlayer player_;
    VideoImageProvider image_provider_;
    QString error_;
    QStringList playlist_;
    int current_ = -1;
};
