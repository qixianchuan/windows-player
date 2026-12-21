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

// R93：哈希任务跑在全局线程池，捕获 this。若客户端先析构、任务后跑，
// 任务里的 generation_ 读取和 invokeMethod(this) 都是 UAF（第五轮 review 挂账）。
// 析构时先禁新任务，再等已投递任务收尾——任务只读文件/局部变量，
// 不依赖 GUI 事件循环，等待是毫秒级；队列回调随 QObject 析构自动丢弃。
DanmakuClient::~DanmakuClient()
{
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        shuttingDown_ = true;
    }
    std::unique_lock<std::mutex> lk(taskMu_);
    taskCv_.wait(lk, [this] { return tasks_ == 0; });
}

void DanmakuClient::taskDone()
{
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        if (tasks_ > 0)
            --tasks_;
    }
    taskCv_.notify_all();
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
                                const QByteArray& body, quint64 gen)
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
    connect(reply, &QNetworkReply::finished, this, [this, reply, gen] {
        reply->deleteLater();
        // 换片后旧请求的迟到响应必须丢弃：连播/快速切片的场景下，
        // 上一集的弹幕会覆盖当前集的 danmaku_（用户看到"播 A 显示 B"）
        if (gen != generation_) {
            fprintf(stderr, "[danmaku] 丢弃过期响应（gen %llu，当前 %llu）\n",
                    (unsigned long long)gen, (unsigned long long)generation_);
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            fprintf(stderr, "[danmaku] 请求失败: %s\n",
                    reply->errorString().toUtf8().constData());
            emit matchResult(QString(), QString(), false);
            return;
        }
        const auto doc = QJsonDocument::fromJson(reply->readAll());
        const auto obj = doc.object();
        const bool ok = obj.value("success").toBool(false);

        // match 响应：matches[] 含 episodeId/animeTitle/episodeTitle
        if (obj.contains("matches")) {
            const auto matches = obj.value("matches").toArray();
            if (ok && !matches.isEmpty()) {
                const auto m = matches.first().toObject();
                const int epId = m.value("episodeId").toInt();
                emit matchResult(m.value("animeTitle").toString(),
                                 m.value("episodeTitle").toString(), true);
                sendRequest("GET", QString("/api/v2/comment/%1?withRelated=true&chConvert=1")
                                       .arg(epId), {}, gen);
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
                // R26：p[1] 是模式（1-3 滚动 / 4 底部 / 5 顶部 / 6 逆向 / 7-8 高级）。
                // 上面已保证 p.size() >= 3，p[1] 必然存在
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

void DanmakuClient::matchAsync(const QString& videoPath, const QString& fileName,
                                qint64 fileSize, quint64 gen)
{
    // 哈希计算放到线程池：同步读 16MB 阻塞 GUI 线程（本地 SSD ~30ms，
    // 机械盘/网络盘可达数百 ms），表现为打开文件瞬间的界面卡顿
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        if (shuttingDown_)
            return; // 析构已开始，不再投递新任务
        ++tasks_;
    }
    auto* task = QRunnable::create([this, videoPath, fileName, fileSize, gen] {
        // 无论从哪个提前返回口退出都要减计数，析构才不会永久等待
        struct TaskDone {
            DanmakuClient* c;
            ~TaskDone() { c->taskDone(); }
        } done{this};
        QString err;
        const QString hash = fileHash16M(videoPath, &err);
        if (hash.isEmpty()) {
            fprintf(stderr, "[danmaku] %s\n", err.toUtf8().constData());
            return;
        }
        // 换片后算完的哈希直接丢弃（世代号已变），不发请求
        if (gen != generation_)
            return;
        const QJsonObject body{
            { "fileName", fileName },
            { "fileHash", hash },
            { "fileSize", (double)fileSize },
            { "matchMode", "hashAndFileName" },
        };
        fprintf(stderr, "[danmaku] match: %s hash=%s size=%lld\n",
                fileName.toUtf8().constData(), hash.toUtf8().constData(),
                (long long)fileSize);
        // sendRequest 会碰 nam_（QObject，非线程安全），必须回主线程发起
        QMetaObject::invokeMethod(this, [this, gen, body] {
            if (gen != generation_)
                return;
            sendRequest("POST", "/api/v2/match",
                        QJsonDocument(body).toJson(QJsonDocument::Compact), gen);
        }, Qt::QueuedConnection);
    });
    QThreadPool::globalInstance()->start(task);
}

void DanmakuClient::matchAndFetch(const QString& videoPath)
{
    // 换片即作废旧链路的在途请求（世代号自增）；同时清空旧片弹幕——
    // 否则新片匹配失败（无网络/匹配不到）时，时间轴推进器会把旧片弹幕
    // 从 t=0 整轴重放到新片上（第五轮 review 发现）
    ++generation_;
    danmaku_.clear();
    emit danmakuReady(0);
    if (!configured()) {
        fprintf(stderr, "[danmaku] 未配置 AppId/Secret，跳过匹配\n");
        return;
    }
    const QFileInfo fi(videoPath);
    matchAsync(videoPath, fi.fileName(), fi.size(), generation_);
}
