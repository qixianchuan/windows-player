#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QTimer>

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

    // M3 同步诊断：每 5s 打印视频 pts / 音频时钟 / 偏差（stderr）
    QTimer sync_timer;
    QObject::connect(&sync_timer, &QTimer::timeout, [&controller] {
        if (controller.isPlaying())
            fprintf(stderr, "[sync] video=%.3fs audio=%.3fs drift=%.3fs underruns=%llu dropped=%llu\n",
                    controller.position(), controller.audioClock(),
                    controller.position() - controller.audioClock(),
                    (unsigned long long)controller.audioUnderruns(),
                    (unsigned long long)controller.videoDropped());
    });
    sync_timer.start(5000);

    // 自动化验证钩子：WP_SEEK_AT=<秒> 时在播放 WP_SEEK_AT 秒后跳到 WP_SEEK_TO 秒；
    // WP_VOLUME=<0~1> 设置软件音量（WP_AUTOTEST 用，正常使用不受影响）
    const QString seekAt = qEnvironmentVariable("WP_SEEK_AT");
    const QString seekTo = qEnvironmentVariable("WP_SEEK_TO");
    const QString volStr = qEnvironmentVariable("WP_VOLUME");
    if (!volStr.isEmpty()) {
        bool ok = false;
        const float v = volStr.toFloat(&ok);
        if (ok) {
            controller.setVolume(v);
            fprintf(stderr, "[autotest] volume -> %.2f\n", v);
        }
    }
    if (!seekAt.isEmpty() && !seekTo.isEmpty()) {
        bool okA = false, okT = false;
        const int at = seekAt.toInt(&okA);
        const double to = seekTo.toDouble(&okT);
        if (okA && okT && at > 0) {
            QTimer::singleShot(at * 1000, [&controller, to] {
                fprintf(stderr, "[autotest] seek -> %.1fs\n", to);
                controller.seek(to);
            });
        }
    }

    return app.exec();
}
