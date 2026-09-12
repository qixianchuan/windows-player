#include "PlayerController.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QStandardPaths>
#include <QFile>
#include <QTimer>
#include <algorithm>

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

void writeJson(const QString& name, const QJsonObject& o)
{
    QFile f(dataDir().filePath(name));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(o).toJson());
}

} // namespace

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
    loadState(); // R2：启动恢复设置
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
}

bool PlayerController::open(const QString& path)
{
    stashPosition(); // R2：换片前记住上一个文件的位置
    std::string err;
    if (!player_.open(path.toStdString(), &err)) {
        error_ = QString::fromStdString(err);
        emit errorOccurred(error_);
        emit stateChanged();
        return false;
    }
    player_.start();
    currentPath_ = path;
    pushRecent(path);
    // R2：续播——上次位置在有效区间内就接着播
    const double rp = resumePosition(path);
    if (rp > 5.0 && player_.duration() > 0 && rp < player_.duration() - 5.0) {
        player_.seek(rp);
        emit resumedAt(rp);
    }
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

void PlayerController::stashPosition()
{
    if (currentPath_.isEmpty() || !player_.is_open())
        return;
    rememberPosition(currentPath_, player_.position(), player_.duration());
    currentPath_.clear(); // 该文件已记录，避免同一位置重复落盘
}

double PlayerController::resumePosition(const QString& path) const
{
    return readJson("resume.json").value(path).toDouble();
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
    writeJson("settings.json", QJsonObject::fromVariantMap(s));
    fprintf(stderr, "[r2] saveAllState: recent=%d volume=%.2f speed=%.2f\n",
            recent_.size(), volume_, speed_);
}

void PlayerController::onEof()
{
    if (current_ + 1 < playlist_.size()) {
        fprintf(stderr, "[playlist] EOF -> 下一集 %d/%d\n",
                current_ + 2, (int)playlist_.size());
        currentPath_.clear(); // 本集已看完，无需记位置
        playAt(current_ + 1); // 自动连播下一集
    } else {
        fprintf(stderr, "[playlist] EOF -> 列表播完\n");
    }
}
