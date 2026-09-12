#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QtQml/QtQml>
#include <QTimer>

#include "bridge/MediaLibrary.h"
#include "bridge/PlayerController.h"
#include "bridge/VideoRhiItem.h"

int main(int argc, char* argv[])
{
    QGuiApplication app(argc, argv);
    app.setOrganizationName("windows-player");

    qmlRegisterType<VideoRhiItem>("player", 1, 0, "VideoRhiItem"); // R5：GPU 渲染项

    PlayerController controller;
    MediaLibrary library; // R15：媒体库

    QQmlApplicationEngine engine;
    engine.addImageProvider(QLatin1String("videoframes"), controller.imageProvider());
    engine.rootContext()->setContextProperty(QLatin1String("controller"), &controller);
    engine.rootContext()->setContextProperty(QLatin1String("library"), &library);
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
    // WP_SPEED=<倍率>：启动即设定倍速（自动化验证用）
    const QString speedStr = qEnvironmentVariable("WP_SPEED");
    if (!speedStr.isEmpty()) {
        bool ok = false;
        const float s = speedStr.toFloat(&ok);
        if (ok && s > 0) {
            controller.setSpeed(s);
            fprintf(stderr, "[autotest] speed -> %.2fx\n", s);
        }
    }
    // WP_PLAYLIST=<路径1,路径2,...>：启动入列并播第一集（M5 连播验证用）
    const QString playlistStr = qEnvironmentVariable("WP_PLAYLIST");
    if (!playlistStr.isEmpty()) {
        QStringList files = playlistStr.split(',', Qt::SkipEmptyParts);
        for (QString& f : files)
            f = f.trimmed();
        if (!files.isEmpty()) {
            fprintf(stderr, "[autotest] playlist %lld 项\n", (long long)files.size());
            // WP_LOOP=1：列表循环（R16 soak 复现条件——EOF→reopen→atempo 重建反复发生）
            if (qEnvironmentVariable("WP_LOOP") == "1") {
                controller.setLoopPlaylist(true);
                fprintf(stderr, "[autotest] loop on\n");
            }
            controller.addToPlaylist(files);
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

    // WP_SHOT=<秒>[,路径]：N 秒后应用内自截窗口存 PNG（黑屏验证用——
    // 外部 PrintWindow 抓不到 D3D 交换链，只能用 Qt 同管线 grabWindow）
    const QString shotStr = qEnvironmentVariable("WP_SHOT");
    if (!shotStr.isEmpty()) {
        const QStringList sp = shotStr.split(',');
        const int after = sp.value(0).toInt();
        const QString path = sp.value(1, "wp_shot.png");
        if (after > 0 && !engine.rootObjects().isEmpty()) {
            auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
            QTimer::singleShot(after * 1000, win, [win, path] {
                const QImage img = win->grabWindow();
                const bool ok = img.save(path);
                fprintf(stderr, "[autotest] shot %s %dx%d -> %s\n",
                        ok ? "ok" : "FAIL", img.width(), img.height(),
                        path.toUtf8().constData());
            });
        }
    }

    // WP_LIBRARY_SCAN=<目录>：媒体库扫描验证（R15，缩略图/时长管道）
    const QString libScan = qEnvironmentVariable("WP_LIBRARY_SCAN");
    if (!libScan.isEmpty()) {
        library.scan(libScan);
        fprintf(stderr, "[library] 扫描 %s\n", libScan.toUtf8().constData());
    }

    // WP_SEEK_STRESS=<次数>：每 200ms 随机 seek 一次（R8 稳定性压力测试）
    const QString stressStr = qEnvironmentVariable("WP_SEEK_STRESS");
    if (!stressStr.isEmpty() && !engine.rootObjects().isEmpty()) {
        bool okS = false;
        const int stressN = stressStr.toInt(&okS);
        if (okS && stressN > 0) {
            auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
            auto* timer = new QTimer(win);
            auto* done = new int(0); // 引用语义计数（值捕获会让每次回调各拿一份拷贝）
            QObject::connect(timer, &QTimer::timeout, win, [&controller, timer, stressN, done]() {
                if (*done >= stressN || !controller.isPlaying()) {
                    fprintf(stderr, "[stress] 完成 %d 次随机 seek\n", *done);
                    timer->stop();
                    timer->deleteLater();
                    delete done;
                    return;
                }
                const double dur = controller.duration();
                if (dur > 0) {
                    const double target = dur * QRandomGenerator::global()->bounded(1000) / 1000.0;
                    controller.seek(target);
                }
                ++*done;
            });
            timer->start(200);
            fprintf(stderr, "[stress] 随机 seek 压力测试开始：%d 次\n", stressN);
        }
    }

    // WP_QUIT_AFTER=<秒>：N 秒后走窗口 close 流程优雅退出（持久化/soak 验证用，
    // 必须经 close() 触发 QML onClosing——直接 quit() 会绕过保存逻辑）
    const QString quitStr = qEnvironmentVariable("WP_QUIT_AFTER");
    if (!quitStr.isEmpty() && !engine.rootObjects().isEmpty()) {
        bool okQ = false;
        const int qsec = quitStr.toInt(&okQ);
        if (okQ && qsec > 0) {
            auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
            QTimer::singleShot(qsec * 1000, win, [win] { win->close(); });
        }
    }

    // 事件循环结束后统一落盘（R2）：续播位置 + 设置。
    // 不依赖 QML 的 onClosing——Qt 6.8 下 QQuickWindow::close() 触发的
    // closing 信号在 ApplicationWindow handler 上不可靠（实测未回调）
    const int ret = app.exec();
    controller.saveAllState();
    return ret;
}
