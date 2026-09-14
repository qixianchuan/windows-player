# R23 — soak 长跑 + 泄漏体检报告（2026-09-13）

## 结论

1. **1 小时循环 soak 通过**：0 崩溃、drift 稳态、句柄无增长，R22 发布清单的稳定性债清偿完毕。
2. **泄漏体检通过**：200 次 open/close 循环后句柄数持平，无资源泄漏。
3. **发现并修复一个真问题**：解码线程直接调用 `QQuickItem::update()`（跨线程 UI 调用）——
   soak 中刷了 79,054 条警告，体检中实测恶化为一次 `0xc0000005` 崩溃。已改 `QueuedConnection`
   投递修复，冒烟验证警告归零。

## 1. 1h 循环 soak（WP_LOOP=1，2x 速，3 集循环）

环境：`WP_LOOP=1 WP_SPEED=2.0`（配 `WP_PLAYLIST` 指定 3 集），3×1.5s 短片循环，60 分钟后被 runner 强杀收尾。

> 注：早期这行还写了 `WP_TEST=1`，但该环境变量在代码里从未被解析（2026-09-13 核对 `app/main.cpp` 后删除）。
> 自动化钩子全集见 [DEBUGGING.md](DEBUGGING.md) §3。

| 指标 | 值 | 评价 |
|---|---|---|
| EOF 换片次数 | 1086 | 高频 reopen/atempo 重建路径全覆盖 |
| 崩溃/异常记录 | **0** | R22 根因修复后长跑稳定 ✅ |
| A/V drift | avg **-0.063s**（718 次 `[sync]` 采样均值），min -1.188s，max +0.071s | 稳态，偶发瞬时抖动后自愈 |
| 音频 underruns | 2424 次 | 全部集中在换片瞬时（切集必清缓冲），稳态播放为 0 |
| 视频丢帧 dropped | 9 | 可忽略 |
| 工作集内存 | 163.7 → 184.8 MB（+21MB 后趋平） | 前期预热（字体/纹理缓存），后半段曲线平坦，非无界增长 |
| 句柄数 | 1862 → 1547 | 不增反降，无句柄泄漏 |

已知噪音（非阻塞）：QML `Rectangle` 自定义 background 的样式警告（native style 限制），
与 `Updates can only be scheduled` 警告（本次已修复）同刷于 stderr。

**复核（2026-09-14）**：`bash scripts/soak-analyze.sh <stderr日志> <采样CSV>` 可复算本表全部指标——
实测复算值 EOF 1086 / 崩溃 0 / 跨线程警告 79054 / drift avg **-0.063**（718 采样）/ 句柄 1862→1547 /
工作集 163.7→184.8 MB，与原表一致（avg drift 已按复算值由 -0.069 修正）。

## 2. 泄漏体检（200 次 open/close）

新增 `WP_OPENCLOSE=<N>` 钩子（main.cpp）：定时器驱动连续 `controller.open()`，
利用其内部"先 stop/close 上一个文件"反复压全路径；`WP_QUIT_AFTER` 联动优雅退出。
外部 runner（PowerShell + WMI 脱离会话启动）每 10s 采样工作集/句柄数。

| 阶段 | 工作集 | 句柄 |
|---|---|---|
| 循环开始（前 5 样本均值） | 174.7 MB | 1865 |
| 200 次循环结束（末样本） | 185.1 MB | **1866** |

句柄零增长；工作集前半段缓升（185MB 附近走平，与 soak 曲线一致，属缓存预热）。
**判定：open/close 全路径无资源泄漏。**

## 3. 体检中发现的崩溃 → 已修复

体检收尾时记录一次访问违例，栈顶 `QQuickItem::update + 0xa7`，异常码 `0xc0000005`。

- **根因**：`VideoRhiItem::presentYuv()` 由视频解码线程调用，却直接调 `update()`；
  `QQuickItem::update()` 仅允许 GUI 线程。soak 中 79,054 条
  "Updates can only be scheduled from GUI thread" 警告即此，长期运行可恶化为崩溃。
- **修复**（VideoRhiItem.cpp）：改为
  `QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection)`。
- **验证**：修复后 25s 循环冒烟（WP_QUIT_AFTER）：警告 0 条、崩溃 0 条、
  正常开文件/换片/保存状态退出。

## 4. R23 清单核对

- [x] 1h soak：drift/underruns/内存句柄基线 → 本报告
- [x] 泄漏体检：200 次开/关循环，私有字节与句柄首尾对比 → 无泄漏
- [x] 发现问题即修复：跨线程 update() 崩溃（顺带消灭 soak 最大的日志噪音源）
