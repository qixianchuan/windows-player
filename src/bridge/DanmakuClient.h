// DanmakuClient.h — R19：弹弹play 开放 API 对接（匹配/弹幕/字幕）
// 签名：X-Signature = Base64(SHA256(AppId + Timestamp + Secret))
// baseUrl 可配置（默认 api.dandanplay.net；本地 mock server 用于验收）
#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <QVariantList>

#include <condition_variable>
#include <mutex>

class DanmakuClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool configured READ configured NOTIFY configChanged)
    Q_PROPERTY(QString appId READ appId WRITE setAppId NOTIFY configChanged)
    Q_PROPERTY(QString appSecret READ appSecret WRITE setAppSecret NOTIFY configChanged)
    Q_PROPERTY(QString baseUrl READ baseUrl WRITE setBaseUrl NOTIFY configChanged)

public:
    struct Danmaku {
        double t = 0;     // 秒
        QString text;
        int color = 0xFFFFFF; // RGB
        // R26：弹幕模式（bilibili / 弹弹play 的 p 字段第 2 段）。此前解析时被丢弃，
        // 导致顶部/底部固定弹幕没法分流，全部被当成滚动弹幕画出来
        int mode = 1;
    };

    explicit DanmakuClient(QObject* parent = nullptr);
    ~DanmakuClient() override; // R93：等哈希任务退出，避免退出期 UAF

    bool configured() const { return !appId_.isEmpty() && !appSecret_.isEmpty(); }
    QString appId() const { return appId_; }
    QString appSecret() const { return appSecret_; }
    QString baseUrl() const { return baseUrl_; }
    void setAppId(const QString& v);
    void setAppSecret(const QString& v);
    void setBaseUrl(const QString& v);

    // 弹幕时间轴（匹配成功后由 fetchComments 填充）
    const QList<Danmaku>& danmaku() const { return danmaku_; }

    // R19 主流程：hash 文件前 16MB → match → 自动拉弹幕
    void matchAndFetch(const QString& videoPath);

signals:
    void configChanged();
    void matchResult(const QString& anime, const QString& episode, bool ok);
    void danmakuReady(int count);

private:
    void sendRequest(const QString& method, const QString& path,
                     const QByteArray& body, quint64 gen);
    QString signHeaders(const QString& ts) const;
    // 异步算文件哈希：同步读 16MB 会在 GUI 线程卡住一帧以上（大文件走网络盘
    // 更久），表现为"打开文件后界面顿一下"。走 QThreadPool 跑，世代号保证
    // 换片后旧结果自动作废
    void matchAsync(const QString& videoPath, const QString& fileName,
                    qint64 fileSize, quint64 gen);
    static QString fileHash16M(const QString& path, QString* err);
    void taskDone(); // 哈希任务收尾（计数 + 唤醒析构等待）

    QNetworkAccessManager nam_;
    QString appId_, appSecret_;
    QString baseUrl_ = QStringLiteral("https://api.dandanplay.net");
    QList<Danmaku> danmaku_;
    // 世代号：每次 matchAndFetch 自增。在途请求的回调拿发起时的世代比对，
    // 过期就丢弃——否则连播快进时上一集的弹幕响应会覆盖当前集的 danmaku_，
    // 表现为"播 A 的片子显示 B 的弹幕"
    quint64 generation_ = 0;
    // R93（第七轮 review 挂账）：QThreadPool 任务捕获 this 的退出期 UAF 防护。
    // 析构置 shuttingDown_ 并等待 tasks_ 归零；任务体不再碰 QObject 成员，
    // 只把结果排队回 GUI（队列事件随 QObject 析构自动丢弃）。
    std::mutex taskMu_;
    std::condition_variable taskCv_;
    int tasks_ = 0;
    bool shuttingDown_ = false;
};
