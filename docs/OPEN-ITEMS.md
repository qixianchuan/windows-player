# OPEN-ITEMS —— 挂账唯一来源

> **这份文件是全仓"还没关闭的事"的唯一账本。** 各 `REVIEW-R*.md` 里的挂账段是审查当时的
> 现场记录，不再逐处维护；某条缺陷现在是什么状态，只看这里。轮次编号口径见
> [PLAN.md](PLAN.md) §7「轮次索引与台账口径」。
>
> 最近对齐：2026-12-26 R96 关闭 O-33，待实测 16 条。此前记录：2026-12-21（逐条回代码核实，基线 `7a4785c`）；2026-12-22 复核并订正 §五 的汇总口径
> （基线 `6997c60`，逐条回代码核对无偏差）；2026-12-22 **R94** 清偿 O-06（实测后关闭）与
> O-07（已修·待实测）；2026-12-22 **R95** 清偿第五轮挂账剩余 8 条（O-01~O-05、O-10、O-11、
> O-42）：「未动」「部分」两节清零，O-01/O-02/O-03/O-04/O-11/O-42 验证后关闭，
> O-05/O-10 记「已修·待实测」。`scripts/check-ledger.ps1`
> 会校验本文件的编号不重复、状态词合法与「标题条数 = 表格行数」。
>
> 2026-12-22 注：原先的第 7 项「小节内编号连续」已去掉——条目转列状态（未动 → 已修·待实测 →
> 已关闭）时保留原编号，小节里自然会出现 O-20~O-33 后面接 O-07 这样的非连续序列；
> 编号只在入账时分配一次，转列不改号。

## 怎么读

- **一行一条缺陷。** `来源` 指向首次登记它的清单；同一缺陷在这里只有一个编号，
  后续轮次的转列不重复计。
- **状态词只有五个**，对应下面五张表：`未动`（代码未改，缺陷仍在）/ `部分`（修了一半，
  写明残留）/ `已修·待实测`（代码已改，缺端到端验证）/ `观察`（未定论或复核不成立）/
  `已关闭`。
- **证据列**给的是对齐当天的 `文件:行`，代码漂移后以描述为准。

## 一、未动（0 条）

（无）

## 二、部分（0 条）

（无）

## 三、已修·待实测（16 条）

代码已改、门禁全绿，但缺一类自动化给不了的条件（GPU / 真实设备 / 网络阻塞 / GUI 交互）。
**在这张表里的条目不算"已验证"**。

| 编号 | 来源 | 修于 | 修了什么 | 需要什么才能验 |
|---|---|---|---|---|
| O-20 | 第六轮 #1 | 第六轮 | D3D11VA 下载目标缓冲分配 | 带 D3D11 的 GPU，端到端看出画面 |
| O-21 | 第六轮 #2 | 第六轮 | 1x 开新片时 loudnorm / EQ 失效 | 真实音频设备听感 + 频谱 |
| O-22 | 第七轮 #2 | 第七轮 | 10bit（P010）硬解下载格式动态取 | D3D11 GPU + 10bit HEVC 片源 |
| O-23 | 第七轮 #3 | 第七轮 | 热切换改采样率后重建 swr / atempo | 两台默认采样率不同的设备（44.1k + 48k） |
| O-24 | 第七轮 #14~#18 | 第七轮 批次 2 | 弹幕回退重扫 / 热键回滚 / 悬停缩略图 / 时长列刷新 | GUI 交互回归；热键回滚需一个已被占用的组合键 |
| O-25 | 第七轮 K2（残留） | R92 | `.ts` 起点归一化只验了视频轨 PTS | 带内挂字幕 / 章节的 `.ts` 素材 |
| O-26 | 第七轮 K3 | R92 | seek 打断阻塞读包（`io_wake_`） | 会长时间阻塞的网络源（本机无稳定复现） |
| O-27 | 第七轮 K6 | R92 | EOF 通知与"EOF 后 seek 重开"的世代防护 | GUI 级竞态复现（EOF 瞬间拖回） |
| O-28 | 第七轮 K7 | R92 | 黑帧预扫进程随换片回收 | 连按 PgDown 做进程计数 |
| O-29 | 第五轮 挂账 1 → 第七轮 K8 | R92 | 音频主时钟按一个 SDL 回调块（≈46ms）建模扣减 | 扬声器→麦克风环录校准绝对值（SDL 查不到在途量，见 [PITFALLS §15.3](PITFALLS.md)） |
| O-30 | 第七轮 B1 / B2 | R93 | 内外字幕叠画判据 / 双语样式即时重建 | 同时带内挂字幕与外挂 `.ass` 的片源 + 播放中拖间距 |
| O-31 | 第七轮 B3 | R93 | 暂停时画面调参的 uniform 更新 | GPU 环境暂停拖滑杆 |
| O-32 | 第七轮 U1 / U2 | R93 | 章节 / 统计 / EQ / 星标 / 键位标签的绑定刷新 | GUI 交互逐项确认 |
| O-07 | 2026-12-21 对齐入账（[PITFALLS §14.3](PITFALLS.md)） | R94 | 9 处异步 `QProcess` 经 `wp::watchProcess`（`src/bridge/ProcessWatch.h`）接 `errorOccurred`：`FailedToStart` 以 `failedStart=true` 回调恰好一次——导出 / 连拍 / 离线包出明确失败提示，媒体信息落空占位并推进代数，黑帧预扫 head 直接收尾、tail 不写缓存，预览清空队列并摘 pending；新增 `wp-process-tests` 用真 QProcess 验「回调恰好一次」 | 把 `ffmpeg.exe` 临时改名后走一遍动图 / 精确导出、连拍、崩溃包、悬停预览、黑帧预扫的 GUI 入口，确认失败提示取代「…中」 |
| O-05 | 第五轮 挂账 13（第六轮定位根因） | R95 | `scripts/installer.iss` 两条 `[Icons]`（开始菜单 / 桌面）写 `AppUserModelID: "Qixianchuan.WindowsPlayer"`（与 `main.cpp` `JumpList::kAppId` 同值）；`ensureShortcut()` 先查当前用户开始菜单，再查全机开始菜单（`CSIDL_COMMON_PROGRAMS`）：全机已有带正确 AppID 的快捷方式就收工，旧版全机快捷方式就地补写 AppID，无权限则不再自装第二份（避免管理员安装时出现「双快捷方式」）；`package_checks.tests.ps1` 加断言锁 `installer.iss` ↔ `main.cpp` AppID 一致 | 用新安装器在真机装一次（管理员 / 非管理员各一）：开始菜单只有一份快捷方式、`.lnk` 带 AppUserModelID、任务栏跳列表分类正常 |
| O-10 | 第五轮 挂账 9 | R95 | ① `ClipExporter.cpp`：入点 seek 失败不再从文件头拷——关输出、删空文件、报「跳转到入点失败」；入点为负 / 超出时长（`avformat_seek_file` 对超界会 clamp 成功）在 seek 前拒绝；写尾 / 写包失败与 0 包也清残缺产物。② `PlayerController::clipExport()` 改 `QtConcurrent::run` + `QFutureWatcher` 后台流拷贝（`clipExporting_` 防重入），完成后经新信号 `clipExported` 通知 QML `resumeTip`；新增 `wp-clip-tests`（9 项） | GUI 里标记长片段导出，确认导出期间界面不卡、完成提示「已导出 / 导出失败」出现 |

## 四、观察（2 条）

| 编号 | 来源 | 内容 | 为什么是"观察" |
|---|---|---|---|
| O-40 | 第七轮 B4 | 解码线程 emit 的 `frameSizeChanged` 等信号驱动 QML 改几何 | 复核不成立：跨线程信号自动排队、getter 读 atomic。留作长跑观察 |
| O-41 | 第六轮 新发现 | `MediaLibrary` 对 ffmpeg 外部崩溃的假设（`crashed` 之后仍发 `finished`） | Qt 文档口径下成立、代码也如此假设（`MediaLibrary.cpp:63`），但没用故意崩溃的 ffmpeg 实证过 |

## 五、发版

- **1.7.2（2026-10-05）之后进主干但未发版**：主干领先 **78 条修复 + 5 项门禁**。账目：
  - 第六~八轮 review 登记 **71 条**（第六轮 12 = 8 项 + 4 条新发现；第七轮 32；第八轮 27）——
    第八轮 #14 就是第六轮新发现里的 `std::stoi`，**去重 70 条 = 已修 68 + 仍开 1 + 复核不成立 1**：
    - 已修 **68**：第六轮 11（8 项 + 3 条新发现，其中 O-06 由 R94 清偿）、第七轮 31
      （批次 1/2 共 21 + R92/R93 清偿 10）、第八轮 26（27 条减去与第六轮重复的 #14）；
    - 仍开 **1**：O-41（观察）；
    - 复核不成立 **1**：第七轮 B4（记在 O-40 观察）。
  - 第七轮挂账由 R92 / R93 清偿（含从第五 / 六轮转列的 5 行与 B5 前半，归属原轮、不重复计）。
  - R90 的 1 条修复（第五轮挂账 2）+ R94 的 1 条修复（O-07，对齐入账的那条）
    + **R95 的 8 条修复**（第五轮挂账剩余清零：O-01~O-05 五条未动 + O-10 / O-11 两条「部分」残余
    + O-42 抽屉双标题——删掉实测确有其题的第二个 Label）。
  - 合计 68 + 1 + 1 + 8 = **78 条修复**（2026-12-22 R95 复核：第五轮 13 条挂账至此全部有处置——
    12 条已修/关闭 + O-29 补偿后待环录校准仍在「已修·待实测」）。
  - 门禁 **5 项**：R91 的 `wp-color-tests`、`check-ledger.ps1` + R94 的 `wp-process-tests`
    + R95 的 `wp-bridge-tests`（O-02 热键冲突 / O-03 原子写回归网）、`wp-clip-tests`（O-10 片段导出回归网）；
    另在既有 `package_checks.tests.ps1` 里加了一条「installer.iss 快捷方式 AppUserModelID == main.cpp kAppId」断言。
- 发 1.7.3 还是直接 1.8.0 由所有者拍板；发版前建议先把 §三里本机条件能验的条目过一遍。

## 已关闭（8 条）

| 编号 | 关闭轮次 | 验证方式 |
|---|---|---|
| O-33 | R96 | 第七轮 B5 后半，归属原修复不重复计数。临时目录运行真实 MediaLibrary：截断库备份逐字节一致、重建后重开、结构异常保留历次备份、备份目标为目录时保存不覆盖原件、旧数组兼容。 |
| O-06 | R94 | 实测双进程：首实例载入 `t3.mp4` 运行中，二实例 600ms 后携 `t1.mp4` 启动 → 二实例 exit 0（无「未找到 / 未确认接收」日志），首实例日志 `[single] 收到转发文件 1 个: third_party\testmedia\t1.mp4`——等窗口与回执重发两条新路径都实际走过；窗口身份校验由 `isOwnMainWindow`（窗口级 AppID / 同 exe 兜底）承担 |
| O-01 | R95 | 临时把 `settings.json` 的 `globalHotkeys` 写成 `{"pause":"Ctrl+Alt+F10"}` 启动 `player-app`（`WP_QUIT_AFTER=4`）：stderr 打 `[hotkey] 已恢复全局热键 action=pause key=Ctrl+Alt+F10`，退出后重读 `settings.json` 该键仍在；`reapplyGlobalHotkeys()` 在 `setHotkeyWindow` 与 `loadState` 末尾调用（导入设置后立即重注册），注销补 `bumpHotkeyVersion()` |
| O-02 | R95 | `wp-bridge-tests` 18 项：撞其他 action 默认键位（pause→F 撞 fullscreen）、用户改键后的生效键位（mute→J）、固定快捷键（Ctrl+L/B/P、F1/F4、Alt+Left/Right、Esc）均判冲突；自身原键 / 空串恢复默认 / 未占用键放行；`setHotkey` 改走 `wp::hotkeyConflict` |
| O-03 | R95 | `wp::writeJsonFile`（`QSaveFile`）替换 `writeJson` / `writeBookmarks` / `MediaLibrary::save` 的 remove+rename；`wp-bridge-tests` 覆盖写读回环、覆盖已有文件、无 `.tmp` 残留、目标为目录时失败且不改动 |
| O-04 | R95 | `-DFFMPEG_ROOT=C:/no_such_ffmpeg` 全新临时目录配置 exit 0（输出 `FFmpeg 缺失，跳过 player-app`），`wp-packet-tests` / `wp-tempo-tests` 已包进 `if(TARGET ffmpeg::ffmpeg)`；windeployqt 改 `$<IF:$<CONFIG:Debug>,--debug,--release>`，Release 构建通过 |
| O-11 | R95 | `describeChannelLayout` 两段式取所需长度并按需扩容；`wp-tempo-tests` 用 8 声道自定义名布局（`need=117 > 64`）验证完整描述（len=116）且可被 `av_channel_layout_from_string` 还原；`abuffer` / `aformat` 两处参数改动态 `std::string` 不再截断 |
| O-42 | R95 | 实测 `Main.qml` 的 `playlistDrawer` 确有第二个「播放列表 (N)」标题 Label（与顶部带清空按钮的标题重复）；删除该 Label 只留顶部一份，过滤框保留占位提示；QML 资源编译 + 启动通过 |

本文件建立之前的清偿不在此逐条补录，对账口径如下：

- **第五轮 13 条挂账**：5 条已清偿（挂账 2 → R90；3 / 4 / 5 / 6 → R92、R93），1 条补偿后
  待校准（挂账 1 → O-29），3 条部分或待复现（挂账 9 / 10 / 13 → O-10 / O-11 / O-42），
  4 条仍未动（挂账 7 / 8 / 11 / 12 → O-01 ~ O-04）。挂账 13 的前两项（QML 重复 `id: ma`、
  性能面板死 Timer）已在第八轮 #22 / #23 修掉。
- **第六轮 4 条新发现**：2 条已清偿（`is_open_` 等原子化 → R92 K5；裸 `std::stoi` →
  第八轮 #14），2 条见 O-06、O-41。
- **第七轮 16 行挂账**：R92 / R93 全部有处置（15 条代码清偿 + 1 条复核不成立）。其中
  5 行是第五 / 六轮已登记条目的转列（`loop_a_/loop_b_`、音频时钟、状态字段原子化、EOF 世代、
  黑帧预扫、Danmaku UAF），不重复计入第七轮的新发现。
- **第八轮 27 条**：全部当轮修复，无挂账。

之后的关闭记录追加在这里，格式：`编号 | 关闭轮次 | 验证方式`。
