#include "MediaLibrary.h"
#include "JsonFile.h" // R95（O-03）：QSaveFile 原子落盘

#include <QDir>
#include <QDebug>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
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

// 路径比较口径：同一个文件可能以 "C:\a\b.mp4"（扫描/媒体库落盘）与
// "C:/a/b.mp4"（FileDialog 的 QUrl::toString）两种形态出现，Windows 还大小写不敏感。
// 显示与存储仍用原生分隔符，只在比较时归一——否则"打开文件"播的片子续播进度挂不上。
QString normPath(const QString& p)
{
    return QDir::toNativeSeparators(p);
}

bool samePath(const QString& a, const QString& b)
{
    return QString::compare(normPath(a), normPath(b), Qt::CaseInsensitive) == 0;
}

} // namespace

MediaLibrary::MediaLibrary(QObject* parent, const QString& libraryPath)
    : QObject(parent), libraryPath_(libraryPath.isEmpty() ? dataDir().filePath("library.json") : libraryPath)
{
    proc_ = new QProcess(this);
    proc_->setProcessChannelMode(QProcess::MergedChannels);
    connect(proc_, &QProcess::finished, this, &MediaLibrary::onProcFinished);
    // FailedToStart（ffmpeg 被杀软隔离/缺失）不发 finished——不接这个信号
    // 状态机会永久卡死（scanning_ 常真、pending_ 永不排空）（第五轮 review 发现）
    connect(proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return; // Crashed/Timeout 等仍会伴随 finished
        fprintf(stderr, "[library] 子进程启动失败（ffmpeg/ffprobe 缺失?），条目跳过\n");
        stage_ = Stage::Idle;
        emit entriesChanged();
        pumpNext();
    });
    ffmpeg_ = toolPath("ffmpeg.exe");
    ffprobe_ = toolPath("ffprobe.exe");
    load();
}

QString MediaLibrary::toolPath(const char* exe) const
{
    // 便携包：exe 同目录；开发环境：exe 在 build/<cfg>/ 下，上跳两级即仓库根。
    // 可用 WP_FFMPEG_DIR 显式覆盖（第三方包换位置时用）——不再写死开发机绝对路径
    const QString app = QCoreApplication::applicationDirPath();
    const QString name = QString::fromUtf8(exe);
    QStringList bases = {
        app,
        QDir::cleanPath(app + "/../../third_party/ffmpeg/bin")
    };
    const QString envDir = qEnvironmentVariable("WP_FFMPEG_DIR");
    if (!envDir.isEmpty())
        bases.prepend(envDir);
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

int MediaLibrary::findIndex(const QString& path) const
{
    for (int i = 0; i < entries_.size(); ++i)
        if (samePath(entries_[i].value("path").toString(), path))
            return i;
    return -1;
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
    const QString& path = libraryPath_;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        // 首次运行没有库文件是正常情况；已有库打不开时不能按空库写回。
        saveBlocked_ = f.exists();
        if (saveBlocked_) qWarning() << "[library] 无法打开原库，本次禁止保存" << f.errorString();
        return;
    }
    const auto bytes = f.readAll();
    if (f.error() != QFileDevice::NoError) {
        saveBlocked_ = true;
        qWarning() << "[library] 原库读取失败，本次禁止保存" << f.errorString();
        return;
    }
    QJsonParseError pe{};
    const auto doc = QJsonDocument::fromJson(bytes, &pe);
    // R93（第七轮 review 挂账）：损坏 JSON 原先被当成"旧格式空数组"，静默得到空库；
    // 下一次 save() 会把空库写回去，用户的条目就真没了。
    // 这里先把原文件改名备份（Windows 上 rename 前必须关句柄），再按空库启动。
    auto backupCorrupt = [&](const QString& why) {
        f.close();
        const QString base = path + QStringLiteral(".corrupt");
        QString bak = base;
        // 保留历次损坏现场；同名目录或改名失败时停止写回，不能覆盖唯一原件。
        for (int n = 1; QFileInfo(bak).isFile(); ++n)
            bak = base + '.' + QString::number(n);
        saveBlocked_ = !QFile::rename(path, bak);
        if (!saveBlocked_)
            qWarning("[library] library.json 损坏（%s），已备份到 %s，本次按空库启动",
                     qUtf8Printable(why), qUtf8Printable(bak));
        else
            qWarning("[library] library.json 损坏（%s），且备份失败；保留原文件不加载",
                     qUtf8Printable(why));
        emit entriesChanged();
        emit lastDirChanged();
    };
    if (doc.isNull()) {
        backupCorrupt(QStringLiteral("%1 @%2").arg(pe.errorString()).arg(pe.offset));
        return;
    }
    if (!doc.isObject() && !doc.isArray()) { // 合法 JSON 但不是库格式（字符串/数字等）
        backupCorrupt(QStringLiteral("顶层不是对象/数组"));
        return;
    }
    // Qt 的 toArray() 在字段缺失或类型错误时返回空数组，不能据此判断为空库。
    const auto root = doc.object();
    if (doc.isObject() && !root.value("entries").isArray()) {
        backupCorrupt(QStringLiteral("entries 缺失或不是数组"));
        return;
    }
    const auto rows = doc.isArray() ? doc.array() : root.value("entries").toArray();
    for (const auto& row : rows) {
        if (row.toObject().value("path").toString().trimmed().isEmpty()) {
            backupCorrupt(QStringLiteral("条目缺少有效路径"));
            return;
        }
    }
    lastDir_ = root.value("lastDir").toString();
    for (const auto& row : rows)
        entries_.append(row.toObject().toVariantMap());
    emit entriesChanged();
    emit lastDirChanged();
}

void MediaLibrary::save()
{
    if (saveBlocked_)
        return;
    QJsonArray arr;
    for (const auto& e : entries_)
        arr.append(QJsonObject::fromVariantMap(e));
    QJsonObject root;
    root.insert("lastDir", lastDir_);
    root.insert("entries", arr);
    // 原子写：R95（O-03）改用 wp::writeJsonFile（QSaveFile）——旧实现 remove+rename
    // 两步之间崩溃会把整个媒体库丢掉；QSaveFile 在 commit() 才替换目标文件
    const QString& path = libraryPath_;
    wp::writeJsonFile(path, root);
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
    // 用通配会带出非视频文件，改为枚举后按扩展名过滤
    QStringList added, changed;
    for (const QFileInfo& fi :
         QDir(dir).entryInfoList(QDir::Files, QDir::Name)) {
        if (!videoExts().contains(fi.suffix().toLower().prepend('.')))
            continue;
        const QString p = QDir::toNativeSeparators(fi.absoluteFilePath());
        if (auto* e = at(findIndex(p))) {
            // R33 增量扫描：mtime 与缩略图都齐 → 跳过；文件被替换（mtime 变）→ 重新补全
            const qint64 diskM = fi.lastModified().toMSecsSinceEpoch();
            if (e->value("mtime").toLongLong() == diskM
                && !e->value("thumb").toString().isEmpty())
                continue;
            e->insert("mtime", diskM);
            changed << p;
        } else {
            QVariantMap ne;
            ne.insert("path", p);
            ne.insert("title", titleOf(p));
            ne.insert("duration", 0.0);
            ne.insert("thumb", QString());
            ne.insert("pos", 0.0);
            ne.insert("mtime", fi.lastModified().toMSecsSinceEpoch()); // R33
            entries_.append(ne);
            added << p;
        }
    }
    const QStringList todo = added + changed;
    if (!todo.isEmpty()) {
        save();
        emit entriesChanged();
        pending_ << todo;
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
        // 必须用 samePath 而非 ==：条目存的是原生分隔符（"C:\a\b.mp4"），
        // 而调用方（QML 网格/播放器）可能传 FileDialog 风格的 "C:/a/b.mp4"，
        // Windows 上还可能大小写不同。用 == 会导致"找得到（find 归一了）却删不掉"
        if (samePath(entries_[i].value("path").toString(), path)) {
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
    auto* e = at(findIndex(path));
    if (!e)
        return;
    // 位置无实质变化则不写盘（暂停挂机时 5s 定时器仍会 tick）
    if (qAbs(e->value("pos").toDouble() - pos) < 1.0)
        return;
    e->insert("pos", pos);
    save();
    // 故意不 emit entriesChanged()：媒体库用裸数组当 model，每次 NOTIFY 会整体重建 delegate、
    // 导致播放中每 5 秒网格弹回顶部+缩略图重载闪屏。进度角标改由下次 scan/开库刷新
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
    if (findIndex(path) < 0) { // 条目已被移除，跳过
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
        if (auto* e = at(findIndex(curPath_))) {
            const auto o = QJsonDocument::fromJson(out).object()["format"].toObject();
            if (o.contains("duration"))
                e->insert("duration", o["duration"].toString().toDouble());
            emit entriesChanged();
        }
        stage_ = Stage::Thumb;
        // 一次查找复用：既取回条目算 -ss 位置，又避免重复 O(n) 线性扫描
        auto* e = at(findIndex(curPath_));
        const double at = e ? e->value("duration").toDouble() * 0.3 : 0;
        proc_->start(ffmpeg_, { "-y", "-v", "quiet",
            "-ss", QString::number(at), "-i", curPath_,
            "-frames:v", "1", "-vf", "scale=320:-2", curThumb_ });
        return;
    }
    // Stage::Thumb
    if (auto* e = at(findIndex(curPath_)); e && QFile::exists(curThumb_))
        e->insert("thumb", curThumb_);
    emit entriesChanged();
    save();
    pumpNext();
}
