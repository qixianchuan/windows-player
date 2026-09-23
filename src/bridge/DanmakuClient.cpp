#include "DanmakuClient.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace {

// 弹弹play 签名与请求头（开放平台 v2 规范）
constexpr int kHashBytes = 16 * 1024 * 1024; // 文件前 16MB 参与匹配

} // namespace

DanmakuClient::DanmakuClient(QObject* parent)
    : QObject(parent)
{
}

void DanmakuClient::setAppId(const QString& v) { appId_ = v.trimmed(); emit configChanged(); }
void DanmakuClient::setAppSecret(const QString& v) { appSecret_ = v.trimmed(); emit configChanged(); }
void DanmakuClient::setBaseUrl(const QString& v) { baseUrl_ = v.trimmed(); emit configChanged(); }

QString DanmakuClient::signHeaders(const QString& ts) const
{
    // Base64(SHA256(AppId + Timestamp + Secret))
    const QByteArray seed = (appId_ + ts + appSecret_).toUtf8();
    return QString::fromLatin1(
        QCryptographicHash::hash(seed, QCryptographicHash::Sha256).toBase64());
}

void DanmakuClient::sendRequest(const QString& method, const QString& path,
                                const QByteArray& body)
{
    const QString ts = QString::number(QDateTime::currentSecsSinceEpoch());
    QNetworkRequest req{ QUrl(baseUrl_ + path) };
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setRawHeader("X-AppId", appId_.toUtf8());
    req.setRawHeader("X-Timestamp", ts.toUtf8());
    req.setRawHeader("X-Signature", signHeaders(ts).toUtf8());
    req.setRawHeader("User-Agent", "windows-player/0.9");

    QNetworkReply* reply = (method == "POST")
        ? nam_.post(req, body)
        : nam_.get(req, body); // GET with body：弹弹play 部分接口用 GET+body
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            fprintf(stderr, "[danmaku] 请求失败: %s\n",
                    reply->errorString().toUtf8().constData());
            emit matchResult(QString(), QString(), false);
            return;
        }
        const auto doc = QJsonDocument::fromJson(reply->readAll());
        const auto obj = doc.object();
        const bool ok = obj.value("success").toBool(false);
        fprintf(stderr, "[danmaku] 响应 success=%d\n", (int)ok);

        // match 响应：matches[] 含 episodeId/animeTitle/episodeTitle
        if (obj.contains("matches")) {
            const auto matches = obj.value("matches").toArray();
            if (ok && !matches.isEmpty()) {
                const auto m = matches.first().toObject();
                const int epId = m.value("episodeId").toInt();
                emit matchResult(m.value("animeTitle").toString(),
                                 m.value("episodeTitle").toString(), true);
                sendRequest("GET", QString("/api/v2/comment/%1?withRelated=true&chConvert=1")
                                       .arg(epId), {});
                return;
            }
            emit matchResult(QString(), QString(), false);
            return;
        }

        // comment 响应：comments[] {cid, p:"时间,模式,颜色,用户", m:"文本"}
        if (obj.contains("comments")) {
            danmaku_.clear();
            for (const auto& v : obj.value("comments").toArray()) {
                const auto c = v.toObject();
                const QStringList p = c.value("p").toString().split(',');
                if (p.size() < 3)
                    continue;
                Danmaku d;
                d.t = p[0].toDouble();
                d.text = c.value("m").toString();
                d.color = p[2].toInt();
                // R26：p[1] 是模式（1-3 滚动 / 4 底部 / 5 顶部 / 6 逆向 / 7-8 高级）
                if (p.size() >= 2)
                    d.mode = p[1].toInt();
                if (!d.text.isEmpty())
                    danmaku_.append(d);
            }
            fprintf(stderr, "[danmaku] 弹幕 %lld 条\n", (long long)danmaku_.size());
            emit danmakuReady(danmaku_.size());
        }
    });
}

QString DanmakuClient::fileHash16M(const QString& path, QString* err)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = "文件打不开";
        return {};
    }
    QCryptographicHash h(QCryptographicHash::Md5);
    const QByteArray data = f.read(kHashBytes);
    if (data.isEmpty()) {
        if (err) *err = "读不到数据";
        return {};
    }
    h.addData(data);
    return QString::fromLatin1(h.result().toHex());
}

void DanmakuClient::matchAndFetch(const QString& videoPath)
{
    if (!configured()) {
        fprintf(stderr, "[danmaku] 未配置 AppId/Secret，跳过匹配\n");
        return;
    }
    QString err;
    const QString hash = fileHash16M(videoPath, &err);
    if (hash.isEmpty()) {
        fprintf(stderr, "[danmaku] %s\n", err.toUtf8().constData());
        return;
    }
    const QFileInfo fi(videoPath);
    const QJsonObject body{
        { "fileName", fi.fileName() },
        { "fileHash", hash },
        { "fileSize", (double)fi.size() },
        { "matchMode", "hashAndFileName" },
    };
    fprintf(stderr, "[danmaku] match: %s hash=%s size=%lld\n",
            fi.fileName().toUtf8().constData(), hash.toUtf8().constData(),
            (long long)fi.size());
    sendRequest("POST", "/api/v2/match",
                QJsonDocument(body).toJson(QJsonDocument::Compact));
}
