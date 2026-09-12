#include "MediaLibrary.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QTimer>

namespace {

QDir dataDir()
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    if (!d.exists())
        d.mkpath(".");
    return d;
}

QString thumbsDir()
{
    QDir d(dataDir().filePath("thumbs"));
    if (!d.exists())
        d.mkpath(".");
    return d.absolutePath();
}

QStringList videoExts()
{
    return {".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".ts"};
}

} // namespace

MediaLibrary::MediaLibrary(QObject* parent)
    : QObject(parent)
{
    proc_ = new QProcess(this);
    proc_->setProcessChannelMode(QProcess::MergedChannels);
    connect(proc_, &QProcess::finished, this, &MediaLibrary::onProcFinished);
    ffmpeg_ = toolPath("ffmpeg.exe");
    ffprobe_ = toolPath("ffprobe.exe");
    load();
}

QString MediaLibrary::toolPath(const char* exe) const
{
    // 便携包：exe 同目录；开发环境：third_party
    const QString app = QCoreApplication::applicationDirPath();
    const QString name = QString::fromUtf8(exe);
    const QStringList bases = {
        app,
        app + "/../../third_party/ffmpeg/bin",
        QStringLiteral("C:/Users/ASUS/Desktop/code/windows-player/third_party/ffmpeg/bin")
    };
    for (const QString& base : bases) {
        const QString p = QDir(base).filePath(name);
        if (QFileInfo::exists(p))
            return p;
    }
    return name;
}

QString MediaLibrary::titleOf(const QString& path)
{
    return QFileInfo(path).fileName();
}

QVariantMap* MediaLibrary::find(const QString& path)
{
    for (auto& e : entries_)
        if (e.value("path").toString() == path)
            return &e;
    return nullptr;
}

QVariantList MediaLibrary::entries() const
{
    QVariantList out;
    for (const auto& e : entries_)
        out.append(e);
    return out;
}

void MediaLibrary::load()
{
    QFile f(dataDir().filePath("library.json"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    const auto doc = QJsonDocument::fromJson(f.readAll());
    if (doc.isObject()) { // 新格式：{lastDir, entries}
        const auto o = doc.object();
        lastDir_ = o.value("lastDir").toString();
        for (const auto& v : o.value("entries").toArray())
            entries_.append(v.toObject().toVariantMap());
    } else { // 旧格式：纯数组
        for (const auto& v : doc.array())
            entries_.append(v.toObject().toVariantMap());
    }
    emit entriesChanged();
    emit lastDirChanged();
}

void MediaLibrary::save()
{
    QJsonArray arr;
    for (const auto& e : entries_)
        arr.append(QJsonObject::fromVariantMap(e));
    QJsonObject root;
    root.insert("lastDir", lastDir_);
    root.insert("entries", arr);
    QFile f(dataDir().filePath("library.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(root).toJson());
}

void MediaLibrary::setLastDir(const QString& d)
{
    if (lastDir_ == d)
        return;
    lastDir_ = d;
    save();
    emit lastDirChanged();
}

void MediaLibrary::scan(const QString& dir)
{
    setLastDir(dir);
    const QStringList files =
        QDir(dir).entryList(QStringList() << "*"
                                          << "*",
                             QDir::Files);
    Q_UNUSED(files);
    // 用通配会带出非视频文件，改为枚举后按扩展名过滤
    QStringList added;
    for (const QFileInfo& fi :
         QDir(dir).entryInfoList(QDir::Files, QDir::Name)) {
        if (!videoExts().contains(fi.suffix().toLower().prepend('.')))
            continue;
        const QString p = QDir::toNativeSeparators(fi.absoluteFilePath());
        if (!find(p)) {
            QVariantMap e;
            e.insert("path", p);
            e.insert("title", titleOf(p));
            e.insert("duration", 0.0);
            e.insert("thumb", QString());
            e.insert("pos", 0.0);
            entries_.append(e);
            added << p;
        }
    }
    if (!added.isEmpty()) {
        save();
        emit entriesChanged();
        pending_ << added;
        if (!scanning_) {
            scanning_ = true;
            emit scanningChanged();
        }
        pumpNext();
    }
}

void MediaLibrary::removeEntry(const QString& path)
{
    for (int i = 0; i < entries_.size(); ++i) {
        if (entries_[i].value("path").toString() == path) {
            const QString thumb = entries_[i].value("thumb").toString();
            if (!thumb.isEmpty())
                QFile::remove(thumb);
            entries_.removeAt(i);
            break;
        }
    }
    save();
    emit entriesChanged();
}

void MediaLibrary::updatePosition(const QString& path, double pos)
{
    if (auto* e = find(path)) {
        e->insert("pos", pos);
        save();
        emit entriesChanged();
    }
}

// 串行异步泵：一个条目两步（ffprobe 时长 → ffmpeg 抽帧缩略图），
// 状态机推进；connect 只在构造时做一次（重复 connect 会让旧回调操作过期条目）
void MediaLibrary::pumpNext()
{
    if (proc_->state() != QProcess::NotRunning)
        return; // 上一子进程仍在跑
    if (pending_.isEmpty()) {
        if (scanning_) {
            scanning_ = false;
            emit scanningChanged();
        }
        return;
    }
    startOne(pending_.takeFirst());
}

void MediaLibrary::startOne(const QString& path)
{
    if (!find(path)) { // 条目已被移除，跳过
        pumpNext();
        return;
    }
    curPath_ = path;
    curThumb_ = thumbsDir() + QString("/%1.png").arg(
        QString::fromUtf8(QCryptographicHash::hash(path.toUtf8(),
            QCryptographicHash::Md5).toHex().left(12)));
    stage_ = Stage::Duration;
    proc_->start(ffprobe_, { "-v", "quiet", "-show_entries", "format=duration",
        "-of", "json", path });
}

void MediaLibrary::onProcFinished()
{
    const QByteArray out = proc_->readAllStandardOutput();
    if (stage_ == Stage::Duration) {
        if (auto* e = find(curPath_)) {
            const auto o = QJsonDocument::fromJson(out).object()["format"].toObject();
            if (o.contains("duration"))
                e->insert("duration", o["duration"].toString().toDouble());
            emit entriesChanged();
        }
        stage_ = Stage::Thumb;
        const double at = find(curPath_)
            ? find(curPath_)->value("duration").toDouble() * 0.3 : 0;
        proc_->start(ffmpeg_, { "-y", "-v", "quiet",
            "-ss", QString::number(at), "-i", curPath_,
            "-frames:v", "1", "-vf", "scale=320:-2", curThumb_ });
        return;
    }
    // Stage::Thumb
    if (auto* e = find(curPath_); e && QFile::exists(curThumb_))
        e->insert("thumb", curThumb_);
    emit entriesChanged();
    save();
    pumpNext();
}
