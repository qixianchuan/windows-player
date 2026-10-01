// Theme.h — R39：主题真值源下沉到 C++（亮/暗 + 强调色 + 调色板）
//
// 为什么不用 QML 单例：Qt 6.8.3 + 本机构建下 `pragma Singleton` 的**属性读取**
// 全部返回 undefined（赋值不报错，读取才是 undefined），表现为 QML 里
// `Theme.bg` 等绑定统统报 "Unable to assign [undefined] to QColor"——
// 整个界面配色静默失效（实测 70+ 处）。Lang 单例同样读不到（`tr` 报
// "not a function"）。改为经 engine.rootContext() 注入的 context property，
// 走的是 QObject 属性系统而非 QML 单例注册，可靠。
//
// QML 侧用法不变：Theme.bg / Theme.accent / Theme.light = ...
#pragma once

#include <QObject>
#include <QString>

class Theme : public QObject
{
    Q_OBJECT
    // 单值属性（QML 可读可写），热切即时生效
    Q_PROPERTY(bool light READ light WRITE setLight NOTIFY changed)
    Q_PROPERTY(QString accent READ accent WRITE setAccent NOTIFY changed)
    // 其余为随 light 联动的派生值：QML 侧只读（由 changed 驱动重算）
    Q_PROPERTY(QString bg READ bg NOTIFY changed)
    Q_PROPERTY(QString surface READ surface NOTIFY changed)
    Q_PROPERTY(QString surface2 READ surface2 NOTIFY changed)
    Q_PROPERTY(QString surfaceHi READ surfaceHi NOTIFY changed)
    Q_PROPERTY(QString barBg READ barBg NOTIFY changed)
    Q_PROPERTY(QString text READ text NOTIFY changed)
    Q_PROPERTY(QString textBright READ textBright NOTIFY changed)
    Q_PROPERTY(QString textDim READ textDim NOTIFY changed)
    Q_PROPERTY(QString warn READ warn NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString ok READ ok NOTIFY changed)
    Q_PROPERTY(QString danmakuBg READ danmakuBg NOTIFY changed)

public:
    explicit Theme(QObject* parent = nullptr) : QObject(parent) {}

    bool light() const { return light_; }
    void setLight(bool on)
    {
        if (light_ == on)
            return;
        light_ = on;
        emit changed();
    }
    // 空串 = 用默认强调色（与原 QML 单例语义一致）
    QString accent() const { return accent_.isEmpty() ? defAccent() : accent_; }
    void setAccent(const QString& c)
    {
        if (accent_ == c)
            return;
        accent_ = c;
        emit changed();
    }

    QString bg() const { return light_ ? "#f4f4f4" : "#141414"; }
    QString surface() const { return light_ ? "#ffffff" : "#1a1a1a"; }
    QString surface2() const { return light_ ? "#e8e8e8" : "#242424"; }
    QString surfaceHi() const { return light_ ? "#d0e4f5" : "#2d4a63"; }
    QString barBg() const { return light_ ? "#e6ffffff" : "#c8181818"; }
    QString text() const { return light_ ? "#222222" : "#bbbbbb"; }
    QString textBright() const { return light_ ? "#000000" : "#eeeeee"; }
    QString textDim() const { return QStringLiteral("#888888"); }
    QString warn() const { return QStringLiteral("#ffd479"); }
    QString error() const { return QStringLiteral("#ff6b6b"); }
    QString ok() const { return QStringLiteral("#7ee787"); }
    QString danmakuBg() const { return QStringLiteral("#b0202d4a"); }

signals:
    // 统一通知：QML 侧所有 Theme.xxx 绑定都挂这一个，改任一项整体重算
    void changed();

private:
    QString defAccent() const { return light_ ? "#2a6db5" : "#7ec3f0"; }
    bool light_ = false;
    QString accent_; // 空 = 用默认
};
