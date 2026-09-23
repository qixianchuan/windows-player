// DanmakuClient.h — R19：弹弹play 开放 API 对接（匹配/弹幕/字幕）
// 签名：X-Signature = Base64(SHA256(AppId + Timestamp + Secret))
// baseUrl 可配置（默认 api.dandanplay.net；本地 mock server 用于验收）
#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QVariantList>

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
                     const QByteArray& body);
    QString signHeaders(const QString& ts) const;
    static QString fileHash16M(const QString& path, QString* err);

    QNetworkAccessManager nam_;
    QString appId_, appSecret_;
    QString baseUrl_ = QStringLiteral("https://api.dandanplay.net");
    QList<Danmaku> danmaku_;
};
