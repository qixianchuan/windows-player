#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>

#include "bridge/PlayerController.h"

int main(int argc, char* argv[])
{
    QGuiApplication app(argc, argv);
    app.setOrganizationName("windows-player");

    PlayerController controller;

    QQmlApplicationEngine engine;
    engine.addImageProvider(QLatin1String("videoframes"), controller.imageProvider());
    engine.rootContext()->setContextProperty(QLatin1String("controller"), &controller);
    // 命令行传视频路径则启动即播放（M1 无人值守验证用；界面仍可 FileDialog 打开）
    engine.rootContext()->setContextProperty(
        QLatin1String("startupFile"),
        argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString());
    engine.loadFromModule("player", "Main");
    if (engine.rootObjects().isEmpty())
        return -1;
    return app.exec();
}
