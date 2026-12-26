// ProcessWatch.h — 异步子进程统一看门狗（R94 / O-07）
//
// 由来：QProcess 在「程序根本起不来」时（ffmpeg.exe 缺失 / 被杀软隔离 / 路径被删）
// 只发 errorOccurred(FailedToStart)，**不会发 finished**。R94 之前 PlayerController
// 的 9 处 QProcess 都只接 finished：完成回调永不触发——导出提示永远停在「导出中…」、
// mediaInfoCache_ 的占位永不落地、黑帧预扫卡在 head 阶段、预览队列的 key 永久 pending。
// 本看门狗同时接 finished 与 errorOccurred，handler 保证**恰好调用一次**：
//   - 正常退出（含 Crashed / Timedout 等其余 error 之后 QProcess 仍会发的 finished）：
//     沿用 finished 的 (code, status)，failedStart=false；
//   - FailedToStart：以 (-1, QProcess::CrashExit, failedStart=true) 调 handler。
// 其余 error（Crashed / ReadError / WriteError 等）忽略——它们之后还有 finished，
// 在这里也调一次的话 handler 就跑两遍了。
//
// 实现注记：去重标志用 shared_ptr<bool>——两份 lambda 各持一份拷贝但指向同一个 bool
// （connect 的 lambda 必须可拷贝，不能捕获 unique_ptr）。
// 回归测试：tests/test_process_watch.cpp（wp-process-tests，用真 QProcess 跑
//   正常退出 / 不存在程序 FailedToStart / 非零退出 三种情形，断言回调恰好一次）。
#pragma once

#include <QObject>
#include <QProcess>

#include <memory>
#include <utility>

namespace wp {

template <typename Handler>
void watchProcess(QProcess* proc, QObject* ctx, Handler&& handler)
{
    auto fired = std::make_shared<bool>(false);
    auto fire = [fired, h = std::forward<Handler>(handler)](int code, QProcess::ExitStatus status,
                                                            bool failedStart) {
        if (*fired)
            return;
        *fired = true;
        h(code, status, failedStart);
    };
    QObject::connect(proc, &QProcess::finished, ctx,
                     [fire](int code, QProcess::ExitStatus status) { fire(code, status, false); });
    QObject::connect(proc, &QProcess::errorOccurred, ctx, [fire](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart)
            fire(-1, QProcess::CrashExit, true);
    });
}

// 预扫只接受完整结果；进程能启动不代表执行成功。
inline bool scanSucceeded(int code, QProcess::ExitStatus status, bool failedStart)
{
    return !failedStart && status == QProcess::NormalExit && code == 0;
}

// 同线程调用，进程由控制器持有。先拆掉业务回调，退出后再释放，避免析构同步等待。
inline void cancelScan(QProcess* proc, QObject* owner)
{
    if (!proc) return;
    proc->disconnect(owner);
    if (proc->state() == QProcess::NotRunning) {
        proc->deleteLater();
        return;
    }
    watchProcess(proc, proc, [proc](int, QProcess::ExitStatus, bool) { proc->deleteLater(); });
    if (proc->state() == QProcess::Starting) {
        QObject::connect(proc, &QProcess::started, proc, [proc] { proc->kill(); });
    } else {
        proc->kill();
    }
}

} // namespace wp