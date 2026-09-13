#pragma once
// R24：更新检查——启动时异步 GET Gitee Release latest，比较版本号后仅提示。
// 任何网络失败/404（仓库尚未发过 Release）/被用户关闭都静默跳过，绝不阻塞启动。
#include <QObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>

class UpdateChecker : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)

public:
    explicit UpdateChecker(QObject* parent = nullptr);

    bool enabled() const { return enabled_; }
    void setEnabled(bool on);

    // 当前版本（构建期由 CMake 注入 APP_VERSION，如 "1.0.0"）
    static QString currentVersion();

    Q_INVOKABLE void check(); // 启动后由 main() 延迟调用一次

signals:
    void enabledChanged();
    // 仅提示，不做自动下载；latest形如 "1.1.0"，url 为 Release 页面
    void updateAvailable(const QString& latest, const QString& url);

private:
    static int versionNum(const QString& v); // "v1.2.3" -> 102003 便于比较
    void loadEnabled();
    void saveEnabled();

    QNetworkAccessManager nam_;
    bool enabled_ = true;
};
