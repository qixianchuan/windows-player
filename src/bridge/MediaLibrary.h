// MediaLibrary.h — R15：媒体库（扫描/时长/缩略图/持久化）
// 缩略图与时长经子进程调用随包分发的 ffmpeg/ffprobe（零新内核代码）；
// 库数据即时落盘 %APPDATA%/<org>/library.json
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QVariantList>
#include <QVariantMap>

class MediaLibrary : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList entries READ entries NOTIFY entriesChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanningChanged)
    Q_PROPERTY(QString lastDir READ lastDir WRITE setLastDir NOTIFY lastDirChanged)

public:
    explicit MediaLibrary(QObject* parent = nullptr, const QString& libraryPath = {});

    Q_INVOKABLE void scan(const QString& dir);           // 增量扫描（已有条目跳过）
    Q_INVOKABLE void removeEntry(const QString& path);
    Q_INVOKABLE void updatePosition(const QString& path, double pos); // 续播联动
    QVariantList entries() const;
    bool scanning() const { return scanning_; }
    QString lastDir() const { return lastDir_; }
    void setLastDir(const QString& d);

signals:
    void entriesChanged();
    void scanningChanged();
    void lastDirChanged();

private:
    void load();
    void save();
    const QString libraryPath_;
    bool saveBlocked_ = false; // 读取或备份失败时，本次会话绝不覆盖原库
    QString lastDir_;
    void pumpNext();                       // 缩略图/时长补全队列（串行异步）
    void onProcFinished();                 // 子进程完成（状态机推进）
    void startOne(const QString& path);
    QString toolPath(const char* exe) const;
    // 第八轮 review：返回**下标**而不是内部 QVariantMap 指针。entries_ 是 QList，append/移除都会
    // 搬移元素，裸指针在 scan() 之后即可能悬垂（埋雷，触发面取决于扩容时机）。
    // 返回 -1 表示未找到；调用方拿到下标后立刻取用、不跨修改点持有。
    int findIndex(const QString& path) const;
    QVariantMap* at(int idx) {
        return (idx >= 0 && idx < entries_.size()) ? &entries_[idx] : nullptr;
    }
    static QString titleOf(const QString& path);

    QList<QVariantMap> entries_;           // path,title,duration,thumb,pos
    QStringList pending_;                  // 待补全（时长/缩略图）的路径队列
    QProcess* proc_ = nullptr;             // 串行子进程
    // 状态机：一个条目两步（ffprobe 时长 → ffmpeg 抽帧）
    enum class Stage { Idle, Duration, Thumb };
    Stage stage_ = Stage::Idle;
    QString curPath_;
    QString curThumb_;
    QString ffmpeg_, ffprobe_;
    bool scanning_ = false;
};
