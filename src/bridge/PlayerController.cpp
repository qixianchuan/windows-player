#include "PlayerController.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QTimer>

PlayerController::PlayerController(QObject* parent)
    : QObject(parent)
{
    player_.set_frame_callback([this](const uint8_t* rgb, int w, int h, double /*pts*/) {
        image_provider_.updateFrame(rgb, w, h);
        emit frameReady();
        emit positionChanged();
    });
    player_.set_eof_callback([this] {
        // 本回调跑在音频解码线程上，必须排队切回主线程再换片（变异验证 M3：
        // 直接换片会让音频线程 join 自己 → std::system_error，进程 abort）
        QMetaObject::invokeMethod(this, [this] {
            emit playbackFinished();
            onEof(); // M5：播放列表连播
        }, Qt::QueuedConnection);
    });
}

bool PlayerController::open(const QString& path)
{
    std::string err;
    if (!player_.open(path.toStdString(), &err)) {
        error_ = QString::fromStdString(err);
        emit errorOccurred(error_);
        emit stateChanged();
        return false;
    }
    player_.start();
    emit stateChanged();
    return true;
}

void PlayerController::play() { player_.setPaused(false); emit stateChanged(); }
void PlayerController::pause() { player_.setPaused(true); emit stateChanged(); }
void PlayerController::togglePause()
{
    player_.setPaused(!player_.is_paused());
    emit stateChanged();
}

// ---- 播放列表（M5）----

void PlayerController::addToPlaylist(const QStringList& paths)
{
    for (const QString& p : paths) {
        const QString local = p.startsWith("file://") ? QUrl(p).toLocalFile() : p;
        if (!local.isEmpty() && !playlist_.contains(local))
            playlist_.append(local);
    }
    emit playlistChanged();
    // 尚未在播：列表来文件就直接开第一集
    if (current_ < 0 && !playlist_.isEmpty())
        playAt(0);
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

void PlayerController::onEof()
{
    if (current_ + 1 < playlist_.size()) {
        fprintf(stderr, "[playlist] EOF -> 下一集 %d/%d\n",
                current_ + 2, (int)playlist_.size());
        playAt(current_ + 1); // 自动连播下一集
    } else {
        fprintf(stderr, "[playlist] EOF -> 列表播完\n");
    }
}
