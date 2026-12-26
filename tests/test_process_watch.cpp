// test_process_watch.cpp — wp::watchProcess 行为回归（R94 / O-07）
//
// 用真 QProcess 驱动三种结局，断言 handler 恰好被调一次（次数 / 参数）：
//   1. 程序正常退出（exit 0）      → failedStart=false, code=0, NormalExit
//   2. 程序不存在（FailedToStart）  → failedStart=true,  code=-1, CrashExit
//      ← 旧实现只接 finished：此场景回调永远不来，导出/预扫/预览全部卡死（O-07 故障形态）
//   3. 程序非零退出（exit 7）      → failedStart=false, code=7
// 每个场景在 handler 触发后再空转 150ms 事件循环：若 finished 与 errorOccurred 两路
// 都触发了 handler（去重标志失效），调用次数会变成 2，这里立刻变红。
//
// 为何要 Qt 单测：watchProcess 是模板，行为完全由 QProcess 的信号时序决定；只有真起
// 子进程才能验证 FailedToStart 确实只发 errorOccurred 不发 finished。

#include "bridge/ProcessWatch.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QProcess>
#include <QTimer>

#include <cstdio>

static int fails = 0;

#define CHECK(cond, msg) do { \
    if (cond) std::printf("  [PASS] %s\n", msg); \
    else { std::printf("  [FAIL] %s\n", msg); ++fails; } \
} while (0)

struct Outcome {
    int calls = 0;
    int code = 0;
    QProcess::ExitStatus status = QProcess::NormalExit;
    bool failedStart = false;
    bool timedOut = false;
};

// 起一个子进程，等 handler 触发（最多 8s），之后再空转 150ms 看有无重复回调
static Outcome runCase(const QString& program, const QStringList& args)
{
    Outcome o;
    QProcess proc;
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);

    wp::watchProcess(&proc, &loop, [&](int code, QProcess::ExitStatus status, bool failedStart) {
        ++o.calls;
        o.code = code;
        o.status = status;
        o.failedStart = failedStart;
        loop.quit();
    });
    proc.start(program, args);
    if (o.calls == 0) { // FailedToStart 可能同步回调，已经回过就不再进事件循环
        guard.start(8000);
        loop.exec();
        if (o.calls == 0)
            o.timedOut = true;
    }

    QEventLoop spin; // 空转 150ms：给"第二次回调"留出路面
    QTimer::singleShot(150, &spin, &QEventLoop::quit);
    spin.exec();
    return o;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--scan-child")) {
        QTimer::singleShot(15000, &app, &QCoreApplication::quit);
        return app.exec();
    }
    std::printf("== wp-process-tests（wp::watchProcess 恰好一次语义）==\n");

#ifdef Q_OS_WIN
    const QString shell = QStringLiteral("cmd.exe");
    const QStringList argsOk = { QStringLiteral("/c"), QStringLiteral("exit 0") };
    const QStringList argsFail = { QStringLiteral("/c"), QStringLiteral("exit 7") };
#else
    const QString shell = QStringLiteral("/bin/sh");
    const QStringList argsOk = { QStringLiteral("-c"), QStringLiteral("exit 0") };
    const QStringList argsFail = { QStringLiteral("-c"), QStringLiteral("exit 7") };
#endif

    {
        std::printf("[1] 正常退出（exit 0）\n");
        const Outcome o = runCase(shell, argsOk);
        CHECK(!o.timedOut, "回调在 8s 内触发");
        CHECK(o.calls == 1, "handler 恰好调用一次");
        CHECK(!o.failedStart, "failedStart=false");
        CHECK(o.code == 0, "code=0");
        CHECK(o.status == QProcess::NormalExit, "status=NormalExit");
    }
    {
        std::printf("[2] 程序不存在（FailedToStart）\n");
        const Outcome o = runCase(QStringLiteral("wp_no_such_program_xyz_r94"), {});
        CHECK(!o.timedOut, "回调在 8s 内触发（旧实现这里是超时）");
        CHECK(o.calls == 1, "handler 恰好调用一次");
        CHECK(o.failedStart, "failedStart=true");
        CHECK(o.code == -1, "code=-1");
        CHECK(o.status == QProcess::CrashExit, "status=CrashExit");
    }
    {
        std::printf("[3] 非零退出（exit 7）\n");
        const Outcome o = runCase(shell, argsFail);
        CHECK(!o.timedOut, "回调在 8s 内触发");
        CHECK(o.calls == 1, "handler 恰好调用一次");
        CHECK(!o.failedStart, "failedStart=false");
        CHECK(o.code == 7, "code=7");
    }

    CHECK(wp::scanSucceeded(0, QProcess::NormalExit, false), "正常结束允许使用预扫结果");
    CHECK(!wp::scanSucceeded(7, QProcess::NormalExit, false), "非零退出拒绝缓存");
    CHECK(!wp::scanSucceeded(0, QProcess::CrashExit, false), "异常退出拒绝缓存");
    CHECK(!wp::scanSucceeded(0, QProcess::NormalExit, true), "启动失败拒绝缓存");

    // 连续取消自启动的长任务。业务回调不能收到取消信号，也不能启动下一阶段。
    {
        int stale = 0, finished = 0, destroyed = 0, started = 0;
        constexpr int count = 8;
        QObject owner;
        QEventLoop drain;
        for (int i = 0; i < count; ++i) {
            auto* p = new QProcess(&owner);
            wp::watchProcess(p, &owner, [&](int, QProcess::ExitStatus, bool) { ++stale; });
            QObject::connect(p, &QProcess::started, &drain, [&] { ++started; });
            QObject::connect(p, &QProcess::finished, &drain, [&] { ++finished; });
            QObject::connect(p, &QObject::destroyed, &drain, [&] {
                if (++destroyed == count) drain.quit();
            });
            p->start(app.applicationFilePath(), {"--scan-child"});
            if (i % 2) CHECK(p->waitForStarted(3000), "子进程已启动");
            wp::cancelScan(p, &owner);
        }
        CHECK(finished == 0, "取消返回时未同步等待子进程退出");
        QTimer::singleShot(8000, &drain, &QEventLoop::quit);
        drain.exec();
        CHECK(started == count && finished == count, "8 个真实子进程均已启动并退出");
        CHECK(destroyed == count, "8 个进程对象均由事件循环回收");
        CHECK(stale == 0, "旧任务回调次数为零");
    }
    if (fails == 0) {
        std::printf("== 全部通过 ==\n");
        return 0;
    }
    std::printf("== 失败 %d 项 ==\n", fails);
    return 1;
}