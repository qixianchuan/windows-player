#include "UpdateChecker.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <cstdio>

// 版本号由 CMake 编译期注入（见 CMakeLists.txt target_compile_definitions）
#ifndef APP_VERSION
#define APP_VERSION "0.0.0"
#endif

QString UpdateChecker::currentVersion()
{
    return QStringLiteral(APP_VERSION);
}

UpdateChecker::UpdateChecker(QObject* parent)
    : QObject(parent)
{
    loadEnabled();
}

void UpdateChecker::setEnabled(bool on)
{
    if (enabled_ == on)
        return;
    enabled_ = on;
    saveEnabled();
    emit enabledChanged();
}

void UpdateChecker::check()
{
    if (!enabled_)
        return;
    // 仓库尚未发过 Release 时 API 返回 404，属正常情况：静默忽略
    const QUrl url(QStringLiteral(
        "https://gitee.com/api/v5/repos/qixianchuan/windows-player/releases/latest"));
    QNetworkRequest req{ url };
    req.setTransferTimeout(8000); // 无网/慢网不阻塞启动体验（异步本身不阻塞，8s 放弃）
    QNetworkReply* reply = nam_.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return; // 404/无网：静默，不打扰
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        const QString latest = doc.object().value("tag_name").toString();
        const QString url2 = doc.object().value("html_url").toString();
        if (latest.isEmpty())
            return;
        if (versionNum(latest) > versionNum(currentVersion()))
            emit updateAvailable(latest, url2);
    });
}

// "v1.2.3" -> 102003：段位×100000/×100，兼容前缀 v
int UpdateChecker::versionNum(const QString& v)
{
    QString s = v;
    if (s.startsWith(QLatin1Char('v')))
        s.remove(0, 1);
    const QStringList parts = s.split('.');
    if (parts.size() < 3)
        return 0;
    return parts[0].toInt() * 100000 + parts[1].toInt() * 100 + parts[2].toInt();
}

void UpdateChecker::loadEnabled()
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    QFile f(d.filePath("update.json"));
    if (f.open(QIODevice::ReadOnly))
        enabled_ = QJsonDocument::fromJson(f.readAll()).object().value("checkEnabled").toBool(true);
}

void UpdateChecker::saveEnabled()
{
    QDir d(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    if (!d.exists())
        QDir().mkpath(d.absolutePath());
    QFile f(d.filePath("update.json"));
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(QJsonObject{ { "checkEnabled", enabled_ } }).toJson());
}
