# Changelog

本文件记录 windows-player 的版本演进。格式参考 Keep a Changelog；
版本号遵循语义化版本（MAJOR.MINOR.PATCH）。

## [Unreleased]

### R100 — 起播时序质量复核（2026-12-26）

- 续播、读包结束后回拖、切轨恢复位置统一在启动读包线程前登记跳转，避免短片已经读完却仍从头播放。
- 提前拒绝非有限跳转，避免无效操作重开文件；不足 0.1 秒的片段不再出现上下界倒置。

### R99 — 跳转请求按播放会话隔离（2026-12-26）

- 修复上次未执行的跳转在重新打开文件后生效的问题。正常续播设置不变。
- 跳转目标与读包中断共用一个原子状态；拒绝非有限目标，避免覆盖有效请求。读包返回片尾时若已有待处理跳转，优先执行跳转。

### R98 — 换片时异步取消黑帧预扫（2026-12-26）

- 去掉换片时对旧预扫进程最多 1 秒的同步等待。关闭开关（含导入设置）时立即取消并清除旧结果。
- 片头扫描失败不再启动片尾扫描；片尾失败仅应用成功的片头结果，不写缓存。O-28 仍需播放器连续换片实测。

### R97 — 快速导出文件保护（2026-12-26）

- 流拷贝改为同目录临时文件，写完并关闭后才改名；重名、同源和并发冲突不覆盖既有文件。
- 拒绝非有限时间，读取或写入错误不发布成品。测试使用独立中文目录。此项属于 O-10 加固，不代表长片段界面实测已完成。

### R96 — 媒体库损坏保护（2026-12-26）

- O-33：损坏原件保留为 `library.json.corrupt`，重名时追加 `.1`、`.2` 等。不会自动修复原条目。
- 已有库读取或备份失败时，本次会话中的媒体库变更不落盘；排除占用或权限问题后重启。旧版数组仍可加载。
- 桥接测试直接运行 MediaLibrary，在临时目录验证备份、重新打开、异常结构与写回保护。

### 修复 + 回归网 —— 第五轮挂账清零（R95，2026-12-22）

清 [OPEN-ITEMS](docs/OPEN-ITEMS.md) 剩余的第五轮挂账 8 条：**O-01~O-05、O-10、O-11、O-42**；
「未动」「部分」两节清零，并新增 `wp-bridge-tests` / `wp-clip-tests`（套件 10 → 12）。

- **O-01 全局热键持久化**：`globalHotkeys_` 随 `settings.json` 落盘（`loadState` / `saveAllState`，
  只认 `pause` / `next`）；`setHotkeyWindow` 改 out-of-line 并在注入句柄时调 `reapplyGlobalHotkeys()`
  （`loadState` 末尾也调，导入设置后立即重注册，先注销两个 id 再按期望绑定注册；失败只打日志、
  保留期望绑定）；`unregisterGlobalHotkey` 补 `bumpHotkeyVersion()`（原先注销后设置页标签不刷新）。
- **O-02 改键冲突检测**：新增 [src/bridge/HotkeyRules.h](src/bridge/HotkeyRules.h)——
  `wp::hotkeyDefaults()`（23 个 action 默认键位，与 `Main.qml` 一致）+ `wp::hotkeyConflict()`：
  检查其他 action 的**生效键位**（用户改过的优先，否则取默认值；旧实现只查改过的 `hotkeys_`，
  撞默认键位漏报）以及 Main.qml 固定快捷键（Ctrl+L/B/P、F1/F4、Alt+Left/Right、Esc）；
  `setHotkey` 改走它。
- **O-03 原子写 JSON**：新增 [src/bridge/JsonFile.h](src/bridge/JsonFile.h) 的 `wp::writeJsonFile`
  （`QSaveFile`，`commit()` 才原子替换）；`PlayerController::writeJson` / `writeBookmarks`、
  `MediaLibrary::save` 全部替换原来的 remove+rename（两步之间崩溃会连旧文件一起丢）。
- **O-04 构建加固**：`wp-packet-tests` / `wp-tempo-tests` 包进 `if(TARGET ffmpeg::ffmpeg)`
  （无 FFmpeg 环境配置期不再硬失败）；`windeployqt` 的 `--release` 改
  `$<IF:$<CONFIG:Debug>,--debug,--release>`（Debug 构建不再部署 Release 版 Qt DLL）。
- **O-05 安装器快捷方式 AppUserModelID**：`scripts/installer.iss` 两条 `[Icons]` 写
  `AppUserModelID: "Qixianchuan.WindowsPlayer"`（与 `JumpList::kAppId` 同值）；
  `ensureShortcut()` 先查当前用户开始菜单、再查全机开始菜单（`CSIDL_COMMON_PROGRAMS`）：全机已有
  带正确 AppID 的快捷方式就收工，旧版全机快捷方式就地补写 AppID，无权限则不再自装第二份；
  `package_checks.tests.ps1` 加断言锁 `installer.iss` ↔ `main.cpp` AppID 一致。
- **O-10 片段流拷贝导出**：`ClipExporter.cpp` 入点 seek 失败不再从文件头拷——关输出、删空文件、
  报「跳转到入点失败」；入点为负 / 超出时长在 seek 前直接拒绝（实测 `avformat_seek_file` 对超界会
  clamp 成功并吐出尾段包）；写尾 / 写包失败与 0 包也清残缺产物。`PlayerController::clipExport()`
  改 `QtConcurrent::run` + `QFutureWatcher`（`clipExporting_` 防重入）后台执行，完成后经新信号
  `clipExported` 通知 QML `resumeTip`；CMake 链接 `Qt6::Concurrent`。
- **O-11 长声道布局描述**：`AudioTempo.cpp` 抽 `core::describeChannelLayout` 两段式取所需长度并
  按需扩容（旧 64 字节缓冲截断）；`abuffer` / `aformat` 两处参数改动态 `std::string` 不再截断；
  `wp-tempo-tests` 用 8 声道自定义名布局（`need=117 > 64`）验证完整描述并可还原。
- **O-42 播放列表抽屉双标题**：`Main.qml` 的 `playlistDrawer` 确有第二个「播放列表 (N)」Label
  （与顶部带清空按钮的标题重复），删除该 Label 只留顶部一份。
- **新增 `wp-bridge-tests`（28 项）与 `wp-clip-tests`（9 项）**：`tests/test_bridge.cpp` 覆盖
  热键冲突 18 项 + JSON 原子写 10 项；`tests/test_clip_export.cpp` 覆盖非法区间、输入缺失、真实
  `t3.mp4` 0→2s 与 1→2s 导出、入点越界报错且不留残缺输出。测试套件 10 → 12；`ci-check.ps1` /
  `package.ps1` / `run_tests.sh` / README / PACKAGING 五处清单同步。
- **实测**：`ci-check.ps1 -Fast`（台账 + package 14 项 + 编译 + 12 套单测）全绿；`-Only smoke`
  5 场景通过；`package.ps1 -SkipBuild -NoZip` 12 套通过；`-DFFMPEG_ROOT=C:/no_such_ffmpeg` 全新
  临时目录配置 exit 0；临时 `settings.json` 写 `globalHotkeys={"pause":"Ctrl+Alt+F10"}` 启动日志
  `[hotkey] 已恢复全局热键 action=pause key=Ctrl+Alt+F10`、退出后该键仍在。
- **未实测**：O-05 新安装器真机安装（管理员 / 非管理员各一，确认开始菜单只有一份快捷方式且带
  AppID）、O-10 GUI 里长片段导出不卡界面与完成提示 → 两条记「已修·待实测」。

### 修复 + 回归网 —— 异步子进程看门狗与单实例转发身份校验（R94，2026-12-22）

清 [OPEN-ITEMS](docs/OPEN-ITEMS.md) 未动表里的 **O-07** 与 **O-06**（第十二批首轮），并新增 `wp-process-tests`。

- **O-07 异步 QProcess 接 `errorOccurred`**：新增 [src/bridge/ProcessWatch.h](src/bridge/ProcessWatch.h)
  的 `wp::watchProcess(proc, ctx, handler)`——同时接 `finished` 与 `errorOccurred`，`shared_ptr<bool>`
  去重保证 handler **恰好一次**；`FailedToStart` 以 `(-1, CrashExit, failedStart=true)` 回调，其余
  error 忽略（其后 QProcess 仍会发 `finished`）。`PlayerController` 的 9 处 `new QProcess`
  （10 个回调注册：动图导出共用的 proc 在 APNG / GIF 两分支各注册一次；另含 GIF 上色 p2、精确剪辑、
  崩溃包、连拍、媒体信息、黑帧 head/tail、悬停预览）全部改走它：
  - 导出 / 连拍 / 离线包：ffmpeg 或 PowerShell 起不来时给明确失败提示（不再永远停在「导出中…」）；
    GIF 上色失败也清调色板；崩溃包失败仍清暂存目录；
  - 四处「导出中… / 精确导出中… / 正在打包… / 连拍中…」改在 `start()` **之前**发出——
    `FailedToStart` 若同步回调，顺序不会倒挂成「失败」后跟「导出中…」；
  - 媒体信息：ffprobe 起不来也落空占位并推进 `mediaInfoGen_` / `mediaInfoReady`；
  - 黑帧预扫：head 起不来直接收尾（不写缓存、不起尾窗口）；tail 起不来不写缓存（不把
    `outroStart_=-1` 永久落盘），仍应用片头结论；
  - 悬停预览：失败时摘掉当前 key 的 pending 并一次性清空队列与剩余 pending（不逐项递归
    `pumpPreview`——同步回调下递归深度 = 队列长度）。
- **O-06 单实例转发只认自己的窗口**：`app/main.cpp` 的 `FindWindowByQtClassFamily`（按
  `Qt<digits>QWindowIcon` 类名族枚举后再 `FindWindowW` 二次查找）换成 `findOwnMainWindow`：
  候选窗口须可见 + Qt 类名族 + **属于本应用**——窗口级 AppUserModelID == `JumpList::kAppId`
  （首实例主窗口启动时经 `SHGetPropertyStoreForWindow` 显式写入 `markWindowAppId`；
  `SHGetPropertyStoreForWindow` 只读窗口级属性、不回退进程级），读不到时兜底比对窗口所属进程
  exe 路径与本进程相同；枚举到直接返回该 HWND。另修启动竞态：二实例不再"找不到窗口就放弃转发"
  ——每 100ms 枚举、最多等 8s 等首实例窗口出现；`WM_COPYDATA` 改 `SendMessageTimeoutW` 并看回执
  （接收端处理成功回 TRUE），回 0（过滤器还没装好）隔 50ms 重发、最多 3s；超时才「放弃转发」。
- **新增 `wp-process-tests`（测试套件 9 → 10）**：`tests/test_process_watch.cpp` 真起 QProcess 验
  「handler 恰好一次」——正常退出 exit 0 / 程序不存在（FailedToStart → failedStart=true, code=-1,
  CrashExit）/ 非零退出 exit 7，且每个场景回调后再空转 150ms 断言没有第二次调用。
  `ci-check.ps1`、`package.ps1`（帮助与运行清单）、`run_tests.sh` 三处清单同步；README / PACKAGING
  的套件数与目录注释同步。
- **台账守卫**：O-07 从「未动」转列「已修·待实测」后编号不再小节内连续——`check-ledger.ps1` 第 7 项
  去掉「小节内连续」，保留「全文不重复 / 状态词合法 / 标题条数 = 表格行数」（转列保留原编号）。
- **实测**：单实例真实双进程——首实例载入 `t3.mp4` 运行中，600ms 后二实例携 `t1.mp4` 启动 → 二实例
  exit 0（无「未找到 / 未确认接收」日志），首实例日志
  `[single] 收到转发文件 1 个: third_party\testmedia\t1.mp4`（等窗口 + 回执重发两条路径实际走过）；
  `ci-check.ps1 -Only build,test`（10 套全绿）、`-Only smoke`（5 场景退出码 0、日志干净）通过。
- **未实测**：O-07 的 9 处交互入口（把 `ffmpeg.exe` 临时改名后点动图 / 精确导出、连拍、崩溃包、
  悬停预览、黑帧预扫）未逐一点击，记 O-07「已修·待实测」；O-06 按实测关闭。

### 文档 —— 汇总口径复核（2026-12-22）

拉取后复核上一轮对齐的汇总数，抓出两处"汇总数对不上逐条表"：

- **「主干领先 72 条修复」/「第六~八轮 review 共 71 条修复」→ 68 条修复**。第六~八轮登记
  71 条（第六轮 12 = 8 项 + 4 条新发现；第七轮 32；第八轮 27），第八轮 #14 就是第六轮新发现
  里的 `std::stoi`，去重 **70 条 = 已修 67 + 仍开 2（O-06、O-41）+ 复核不成立 1（第七轮 B4）**；
  再加 R90 的 1 条修复（第五轮挂账 2）= **68 条修复** + R91 的 2 项门禁。原数把 3 条没修的
  算成修复、且 #14 重复计了一次。README 状态行 / 路线图、[OPEN-ITEMS](docs/OPEN-ITEMS.md) §五同步。
- **「第六轮仍开清单里 6 条已被 R92 / R93 清偿」→ 4 条已关闭、1 条已补偿、1 条部分清偿、
  6 条仍开**：逐条数那份 12 条清单——已关闭 4（挂账 3/4/5/6 → R92/R93）、补偿待环录 1（挂账 1
  → O-29）、部分清偿 1（QML，第八轮清掉两项）、仍开 6（O-01~O-05、O-10）。
  [REVIEW-R6](docs/REVIEW-R6.md) 挂账段、[PITFALLS](docs/PITFALLS.md) §21 同步。
- 复核无偏差：OPEN-ITEMS 26 个编号与全部 `文件:行` 引用逐条回代码核对仍准确；
  `check-ledger.ps1` 全绿、`ci-check.ps1 -Fast` 全绿。

### 文档 —— 台账颗粒度对齐（2026-12-21）

拉取对表后做的一次台账对齐：不改代码行为，只让"同一个数"在所有文档里是同一个意思。

- **挂账唯一来源**：新增 [docs/OPEN-ITEMS.md](docs/OPEN-ITEMS.md)，一行一条、五个状态词
  （未动 / 部分 / 已修·待实测 / 观察 / 已关闭），每行带对齐当天的 `文件:行`。四份 REVIEW 的
  挂账段此前各记各的——第六轮那份"仍开"清单里 12 条有 4 条已被 R92 / R93 关闭、1 条已补偿、
  1 条部分清偿却没更新（原文写"6 条"，2026-12-22 按清单逐条复核订正）。
  对账结果：未动 7、部分 2、已修·待实测 14、观察 3；第五~八轮的挂账去向在文末逐轮对平。
- **入账一条漏记的开项**：PITFALLS §14.3 写"把其余子进程使用点标进挂账"，但从没登记。
  核实后补为 O-07——`PlayerController` 里 9 处异步 `QProcess` 至今只接 `finished`、没接
  `errorOccurred`，ffmpeg 缺失时导出 / 预览 / 黑帧扫描的完成回调永不触发。
- **工作轮编号消歧**：2026-12-18 的三个清偿 / 加固轮原名 R9 / R10 / R11，与路线图的
  R9（打包分发）~ R11（async_lock）撞号，现改为 **R91 / R92 / R93**（接在 R90 之后）。
  口径写进 [PLAN.md](docs/PLAN.md) §7：`R#` 只用于工作轮且全局不复用；review 轮写"第 N 轮
  review"、不写成 `R#`；审查批次与规划批次分层；纯文档维护不占轮号。
- **计数口径统一为"按表格行"**：第五轮 30 条 = 13 P1 + 17 P2（原表头写 31 P2、CHANGELOG
  写 12 P1 + 5 P2，均与表格对不上）；第七轮批次 1 = 8 P1 + 5 P2（原各处写 9 P1 + 4 P2，
  与原作者的逐条标签不符），REVIEW-R7 的批次 1 表格补上级别列。
- **现状页压成「阶段 / 当前批次 / 下一步」**：README 顶部加状态行；「迭代进度」的 37 行批次表换成
  四段路线图（阶段、当前批次、下一步、仍待主人），批次表在订正计数与轮号后归档为
  [PLAN.md](docs/PLAN.md) §7「批次年表」；PLAN §7 开头同样压成四段，逐批流水只留在下文各节与年表里。
  文档导航加 OPEN-ITEMS 入口。
- **PITFALLS**：§9（轮次索引）从 §13 之后挪回 §10 之前并补第五~八轮；§14 的 `H5` 标签、
  §17~§20 的 R8 / R9 / R10 / R11 同步改写；新增 §21。
- **门禁**：`check-ledger.ps1` 新增三项——PLAN 的工作轮标题不撞号、OPEN-ITEMS 编号连续且
  状态词合法、"标题条数 = 表格行数"；变异验证过（制造撞号与条数不符都会变红）。
- **代码注释的轮次标签跟进**：收尾轮的 `R10` / `R11` 跟文档一起改成 `R92` / `R93`，把 review 轮
  写成裸 `R5` / `R7` / `H5 批次2` 的统一为"第 N 轮 review"。判定要求"内容特征 + git blame 日期
  落在 review 提交日"同时成立（挡掉了两处按内容会误判的功能轮注释）；33 个文件 190 行，全部只动注释。

### 修复 —— 桥接 / UI 挂账清偿（R93，2026-12-18）

第七轮挂账的最后 8 条（桥接 5 + UI 3）。其中 1 条复核后确认不成立，其余全部落到代码。

- **内外字幕叠画**：外挂 `.ass` 走 libass 原生路径、不进 `subs_`，旧判据 `subs_.empty()`
  会让内挂流也喂进同一条 track。新增 `extSubActive_`（按实际装载结果置位），
  `feedInternalSubToAss` 与 `appendEvent` 双重门禁：非流式 track 不允许追加事件。
- **双语样式立即生效**：`AssRenderer` 记录当前 track 来源（ASS 原文 / srt 条目 / 流式事件）。
  `setBilingual` 对 srt 与流式 track 立即重建，播放中拖间距/改颜色不再需要重载字幕。
- **暂停时画面调节**：uniform 更新从 `!framesUploaded_` 里拆出来，新增 `uniformDirty_`；
  暂停没有新帧时拖亮度/对比度/饱和度/色温也会重传 48B。
- **退出期 UAF**：`DanmakuClient` 析构先置停机位，再等线程池里的哈希任务计数归零
  （RAII 收尾覆盖所有提前返回）；任务不再可能在对象释放后读 `generation_`。
- **损坏媒体库不再静默清空**：`library.json` 解析失败或顶层不是对象/数组时，先改名
  `.corrupt` 备份，再按空库启动；避免下一次 `save()` 把空库写回去。
- **绑定源刷新**：章节菜单改读 `chapterCount`（NOTIFY=tracksChanged）；新增 `statsVersion`/
  `eqVersion`/`favoritesVersion` 与对应信号，统计榜、EQ 滑杆、收藏星标、设置页键位标签
  在数据变化后立即重算。
- **打包脚本**：`package.ps1 -Version` 现在真的优先于 CMake 版本（原分支不可达）；
  版本解析/DLL 匹配/iss 预处理抽到 `scripts/lib/package-lib.ps1`，回归测试直接
  dot-source 真实实现并接入 `ci-check` —— 不再"测试抄一份逻辑自己绿"。
- **复核不成立**：解码线程 emit 的 `renderModeChanged` 等信号由 Qt 自动排队到 GUI 线程，
  QML 绑定不在解码线程执行；getter 读 atomic。保留长跑观察，不算缺陷。

### 修复 —— 内核挂账清偿（R92，2026-12-18）

把第七轮内核表压着的 8 条"自动化覆盖不到"的问题逐条处理，并把时间轴部分固化成回归网。

- **片尾不再丢帧**：`video_loop` 增加 `draining` 态。队列出现 EOF 哨兵后不再直接退出，
  而是 `avcodec_send_packet(vcodec_, nullptr)` 进入冲刷态，把解码线程/重排缓存里的尾帧
  全部上屏；drain 帧跳过音频节拍等待、落后丢帧和 A-B 回跳。B 帧素材实测 150 帧、末帧 5.96s
  （修复前 134 帧、5.32s）。
- **`.ts` 时间轴归一化**：`open()` 记录容器 `start_time`，视频/音频/内挂字幕 PTS 与章节秒
  统一减去；对外 API 一律是"文件内时间"。关键结论：`avformat_seek_file(..., -1, ...)`
  的 `-1` 通道本就是 0 基（FFmpeg 内部自动加 `start_time`），seek 目标再加一次会让
  4.0s 的拖动越过 6s 片尾而失败——这条已写进 PITFALLS §19。
- **seek 可打断阻塞读包**：新增 `io_wake_` 原子标志，`io_interrupt()` 同时看 `io_abort_`
  与 `io_wake_`；读包循环把"自己人 seek"导致的 `AVERROR_EXIT` 与真断流区分开，不再误记
  `io_error_`，拖动不必等满 15s 的 `rw_timeout`。
- **A-B 循环与状态字段原子化**：`loop_a_/loop_b_`、`is_open_/width_/height_/fps_/duration_sec_`
  全部改原子；回跳前各取一次快照，`close()` 分开 store。
- **EOF 世代竞态**：`generation_` 随每次 `open()` 递增。桥接层在解码线程取世代号随队列
  回调携带，GUI 执行前比对，过期通知直接丢弃——EOF 后立刻 seek 重开，不会再被旧通知
  误判"播完"而跳下一集。
- **黑帧预扫进程随换片终止**：新增 `stopBlackScan()`（断连接 → kill → 回收），`open()` 与
  `startBlackScan()` 入口都先收旧进程；尾窗口链式进程也记入 `blackProc_`，连按 PgDown
  不再堆积 ffmpeg。
- **音频时钟扣在途延迟**：`clock()` 播放时减去一个 SDL 回调块（2048 帧 / 设备率 × 倍速，
  44.1kHz 约 46ms）；暂停不扣，切倍速时基准同步换算。绝对值仍待环录校准。
- **新增 `wp-timeline-tests`（9 项）**：素材 `t_ts_offset.ts`（6s / 25fps / B 帧 / MPEG-TS /
  `start_time=1.44s`），覆盖起点归一化、首帧 pts、drain 到尾、0 基 seek。测试套件 8 → 9。

### 新增 —— 门禁加固（R91，2026-12-18）

- **新增 `wp-color-tests`：把第八轮的 HDR P0 变成回归网**。此前 shader 的传递函数在仓库里
  错了二十余轮迭代——CI 无 GPU、无 HDR 素材，只能靠人眼逐像素看。本套件用 ST 2084 / ARIB STD-B67
  的公开锚点（PQ 0.5081 ≈ 100 nits、HLG 0.5 = 1/12 等）验证参考实现，并直读
  `app/shaders/yuv.frag`（剥掉注释后）校验公式与常量；公式再被改回 `c3*(c1-p)` 或
  一次函数分段时，不需要 GPU 也会立刻变红。方法与边界见 [PITFALLS §18](docs/PITFALLS.md)。
- **新增 `scripts/check-ledger.ps1`：把文档台账从"人工核对"变成门禁**。校验 Markdown
  相对链接、README 版本与 CMake 单一真值源、README 覆盖每份 `REVIEW-R*.md`、三份文件
  （README / PACKAGING / ci-check）里的"测试套件数"与 CMake 目标数一致、REVIEW 表格编号连续。已接进 `ci-check.ps1` 的
  check 阶段；上线时它立刻抓出 4 处"还写 7 套"的旧文案。
- 测试套件 7 → 8；`ci-check.ps1` / `package.ps1` / `run_tests.sh` 三处清单同步。

### 文档 —— 台账口径对齐（2026-12-18）

- README 版本头与迭代表补齐第六~八轮 review；`tests/` 目录说明从 2 套改为当前套件数（R91 后 8 套）。
- `REVIEW-R8` 补计数口径：27 条 = 2 P0 + 6 P1 + 10 P2 + 9 P3（25 条代码/构建 + 2 条文档），
  P3 拆成 #17~#25 逐条编号；提交信息里的"17 项 P2/P3"按代码/构建计（10 + 7）。
- `REVIEW-R7` 挂账计数改为按表格行计：剩余 16 条 = 15 条未动 + 1 条部分修复（内核 8 / 桥接 5 / UI 3）。
- `docs/PACKAGING.md` 打包流程里的"6 个单元测试套件"改 8 个；`USER-GUIDE` 便携包示例版本 1.7.1 → 1.7.2。
- `PLAN.md` 补第四~八轮 review 轮次索引；CHANGELOG 把第七轮批次 1/批次 2、R90 挂账清偿、第六轮拆成独立小节。

### 修复 —— 第八轮 review（REVIEW-R8，27 条：2 P0 + 6 P1 + 10 P2 + 9 P3）

- **HDR 传递函数写错：PQ 全白、HLG 发灰（P0）**。`yuv.frag` 的 `pqToLinear` 分母写成
  `c3*(c1-p)` 且夹了下界 `1e-6`——只要亮度超过约 0.1 nits（即几乎所有可见像素）分母就趋零，
  再经 `1/m1≈6.28` 次幂放大到 1e32，Reinhard 恒返回 1.0。`hlgToLinear` 的低段（应为 `x²/3`）
  与高段（应为 `(exp((x-c)/a)+b)/12`）也全错。实测（PQ/HLG 打标的 ffv1 片源 + 逐像素取样）：
  PQ 中灰 R150→**255**、PQ 黑场 →**255**、HLG 黑场 →**135**；修复后分别为 176 / 0 / 0，
  SDR 对照组不变。同时把 tonemap 的白点归一化按传递函数分开（PQ 10000 nits、HLG 1000 nits），
  原实现两条路径共用同一缩放，白点差 10 倍。
- **CI gate 退出码恒 0（P1）**。`-Command "…; exit $LASTEXITCODE"` 用双引号，外层 PowerShell
  先展开变量 → 子进程拿到无参 `exit`。实测：双引号 exit=0、单引号 exit=3。改单引号。
- **`ci-check` build 阶段不校验 player-app 是否产出（P1）**。原实现只把 build 日志里的
  `player-app.vcxproj ->` 打印出来、不当判据。实测 `-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=TRUE`：
  configure/build 均 exit 0、**player-app.exe 不存在**，而 pre-commit（-Fast，不含 smoke）照样绿。
  补两条硬判据（存在 + 是本次构建产出）。
- **「关闭内挂字幕」关不掉（P1）**。QML 传 `subPref=-1`，而 `av_find_best_stream` 的
  `wanted_stream_nb=-1` 正是"自动挑最佳"。新增 `VideoPlayer::kSubtitleOff=-2` 哨兵，桥接把
  QML 的 -1 映射成它。实测 t3sub.mkv：`-1 → 2`（仍选中）、`-2 → -1`（真关闭）。
- **播放列表"时长·分辨率"列恒空（P1）**。`ffprobe -of csv=p=0` 对 `format=duration:stream=width,height`
  输出的是**两行**，`split(‘,’)` 只拿到 2 段而判据要 `>=3` → 恒空（实测 5 个文件全部 parts=2）。
  改为按行解析。
- **EOF「列表播完」后 seek/play 失效（P1）**。该分支清空 `currentPath_`，而 `seek()` 的重开判据
  是 `finished() && !currentPath_.isEmpty()` → 恒假，落到无人消费的 `player_.seek()`。
- **流偏好跨片残留（P1）**。`audioPref_/subPref_` 从不清零 → 上一部选了流 2，下一部只有 1 条
  音轨时被判成"无音频"。`open()` 里复位。
- **多选/文件夹拖入不播（P2）**：QML 改走 `open(首个) + addToPlaylist(其余)`，与单实例转发同口径；
  拖文件夹补 `watchFolder`。**文件夹监视改为全量 diff**（原只追加不删除，删掉的文件仍留在列表）。
- **内挂字幕只留最近 60 条（P2）**：60 条≈2 分钟，往回拖时更早字幕整段消失。改为按时间窗保留
  当前位置往前 120s + 2000 条兜底。
- **`MediaLibrary::find()` 返回内部指针（P2）**：`entries_` 扩容即悬垂 → 改 `findIndex()/at()`。
- **依赖脚本建不出依赖却报 [OK]（P2）**：`fetch-deps.ps1` 不建目标目录、不判原生工具退出码、
  解压后不做顶层目录重排（`Expand-Archive` 保留 zip 顶层，实测）；`fetch-libass-runtime.ps1`
  无 `param` 块（传 `-DestDir` 被静默丢弃）且从不创建 `{lib,bin,include\ass}`。全部补齐。
- **`crashinfo.ps1` 无 BOM + 中文正则（P2）**：PS 5.1 按 936 解码 → 正则永不命中（实测 NOMATCH；
  带 BOM 时 MATCH）。改写为带 BOM + `\u` 转义。
- **`subSecondColorAss()` 裸 `std::stoi`（P2，第六轮挂账清偿）**：手改/导入坏 settings 即 `abort`。
  改 `QString::toInt(&ok,16)`。
- **测试空断言（P2）**：`nanSafe` 是**全称量化**（整条丢弃时恒 true）、`test_ass` 有字面量
  `CHECK(true,…)`。改为先固定"必须入库" + 对目标缓冲做等值断言。
- **`VideoPlayer.h` 用 `std::clamp` 却未 include `<algorithm>`（P2）**：单独 include 该头的 TU
  编不过（实测 C2039）。
- **`/FI"…"` 在 Ninja 下被原样传给 cl → C1083（P3）**：拆成两个参数；QtGui 版本化 include
  少一层 `include/`（实测路径不存在）→ 修正 + `EXISTS` 守卫；`cmake --install` 注释是空承诺
  （0 条 `install()` 规则，实测 exit 0 产出 0 文件）。
- **`installer.iss` 版本号硬编码 1.7.1（P3）**：改 `__APP_VERSION__/__DIST_DIR__` 占位，
  `package.ps1` 替换后校验占位符是否残留。
- **`soak.ps1`/`leakcheck.ps1` 不判退出码（P3）**：秒崩也 exit 0。补"非零退出 + 样本 <2 判失败"。
- **QML：重复 `id: ma`、死 Timer（`perfText.text = perfText.text` 自赋值）（P3）**：改 id、
  删自赋值定时器只留一根并加 `triggeredOnStart`。

### 新增 —— 门禁加固

- `ci-check.ps1` 的 `check` 阶段新增**字节级**脚本编码守卫：含非 ASCII 的 `.ps1` 必须带 UTF-8 BOM。
  第七轮的 `ParseInput` 语法体检挡不住这条——**用错编码解析出的乱码文件也能解析通过**。
  本轮改脚本时就亲踩了一次（6 份脚本 BOM 被编辑动作抹掉，`ci-check.ps1` 直接 `Unexpected token`），
  详见 [PITFALLS §17.5.1](docs/PITFALLS.md)。

### 文档

- 新增 [docs/REVIEW-R8.md](docs/REVIEW-R8.md)；README / `ci-check.ps1` 的"6 个测试套件"改 7 个；
  `docs/PACKAGING.md` §9.1/§9.4 的 `-File … -Only`（实测 exit 3）改 `-Command`。

### 修复 —— 第七轮 review 批次 1（REVIEW-R7 #1–#13，8 P1 + 5 P2）

- **无音轨文件的 EOF 回调永不触发（P1）**。`eof_cb_` 全仓只有 `audio_loop` 尾部一处调用，
  而 `audio_loop` 只在有音频解码器时启动 —— 无音轨文件（以及"音频设备打不开 → 降级无声"）
  播完后自动连播 / 列表循环 / 看完关机全部静默失效，UI 永远停在"播放中"。
  实测 `third_party/testmedia/v_only.avi` 播到结尾无任何 EOF 日志。修法：抽出 `notifyEofOnce()`
  统一防重与派发，`video_loop` 在 `audio_stream_ < 0` 时直接调；有音轨仍由 `audio_loop`
  等缓冲播空后调。来源：REVIEW-R7 #1。
- **10bit（P010）硬解必黑屏（P1）**。下载目标与解交错链的源格式都写死 `AV_PIX_FMT_NV12`，
  而 D3D11VA 的 `sw_format` 随位深变化（8bit=NV12、10bit=P010/P016），
  `av_hwframe_transfer_data` 要求 dst 格式在可传输列表内 → 每帧失败丢帧；
  且 P010 按 NV12 尺寸分配只有一半大小，存在越界写风险。改为从 `hw_frames_ctx->sw_format`
  动态取（新增 `hw_sw_fmt_`），格式/尺寸变化时连解交错链一起重建。来源：REVIEW-R7 #2。
- **热切换设备改了采样率后不重建重采样器（P1）**。`switch_audio_device` 只转发，
  `swr`/atempo 图仍按旧率产出、设备按新率播放 → 音调与速度整体偏移（44.1k→48k 快 8.8%），
  `clock()` 同步漂移。改为比较切换前后 `deviceRate()`，变化则投递 `swr_rate_req_`，
  由 `audio_loop` 循环头调 `rebuild_audio_for_rate()`（持 `speed_mu_`，不在 GUI 线程抢锁）。
  来源：REVIEW-R7 #3。
- **无音轨文件 A-B 循环失效（P2）**。回跳门卫只在 `handle_audio_frame` 里，无音轨时视频线程
  自行定速、根本不经该路径。抽出 `maybeLoopBack()` 并在 `video_loop` 更新位置后调用。
  来源：REVIEW-R7 #4。
- **内挂字幕解码器漏 `avcodec_parameters_to_context`（P2）**。视频与音频路径都有这一步，
  字幕流跳过 → dvdsub 调色板等 extradata 全丢（字幕颜色错/解码器 init 失败）。来源：REVIEW-R7 #5。
- **流内分辨率变化 + RGB 缓冲分配失败后写野指针（P2）**。`rebuild_video_buffers` 失败分支
  只跳过"重新绑定"，`rgb_frame_->data` 仍指向已 free 的旧缓冲 → 下一帧 `sws_scale` 写野指针
  （堆破坏）、`frame_cb_` 收到 nullptr。失败时 `av_frame_unref(rgb_frame_)`，且 `sws_` 仅在
  `rgb_buf_` 可用时重建。来源：REVIEW-R7 #6。
- **流查找失败返回 AVERROR 而非 -1（P2）**。实测 `内挂字幕流: -1381258232 (无)`，
  使 QML 的 `currentSubtitleTrack === -1` 恒假 → 字幕菜单「关闭」项永不勾选。
  失败统一归一化为 -1（音频流同样处理）。来源：REVIEW-R7 #7（实测发现）。
- **`subtitleText_` 一半加锁导致 QString 数据竞争（P1）**。`loadSubtitle` 与
  `setSubtitleEnabled` 两处主线程裸 `clear()`，而视频线程 `updateSubtitle` 持 `subMu_` 写同一
  QString → `QArrayData` 引用计数竞争，偶发堆损坏。两处并入 `subMu_` 临界区。来源：REVIEW-R7 #8。
- **`current_ == -1` 被三处按旧语义使用（P1）**。① 资源管理器多选打开时 `open(第1个)` 后
  `addToPlaylist(其余)` 命中 `current_ < 0` 立刻 `playAt(0)` —— **实际播的是第二个文件**；
  ② 单开列表外文件时拖文件夹入列会抢播；③ 该片 EOF 跳到列表第 0 项。
  `open()` 改用 `indexOf`、`addToPlaylist` 用 `currentPath_.isEmpty()` 区分"未开播"、
  `onEof` 加 `current_ >= 0`。来源：REVIEW-R7 #9。
- **CI 门禁从未真正执行（P1）**。`.workflow` 用 `-File ... -Only check,build,test,smoke`，
  而 `-File` 模式不分词，`[string[]]$Only` 收到单个字符串 → 走"未知阶段"分支 `exit 3`，
  编译/单测/冒烟一步都没跑。实测复现。改 `-Command "& ...; exit $LASTEXITCODE"`。来源：REVIEW-R7 #10。
- **`fetch-libass-runtime.ps1` 无 UTF-8 BOM（P1）**。PS 5.1 按 936 解析，中文注释吞掉引号/换行，
  整份脚本 3 处语法错、**完全无法执行** → 干净机器上 libass 依赖链无法重建。
  以 UTF-8 with BOM 重写；顺带体检 `scripts/*.ps1` 全部 0 错误。来源：REVIEW-R7 #11。
- **`run_tests.sh` 三重假绿（P1）**。MSBUILD/PATH 写死作者机器路径、构建失败只记 SKIP 不计入
  退出码、`BUILT==0` 仍 `exit 0` —— 换台机器会输出 `ALL PASS（0 个目标）`。
  改用 `cmake --build` + 路径推导 + 构建失败计入 + 空构建退出 1，并补第 7 个测试目标。来源：REVIEW-R7 #12。
- **发版链漏掉 `wp-tempo-tests`（P2）**。`package.ps1` 的 target 列表、"6 个套件"文案、
  `-Manual` 帮助块三处都缺第六轮新增的第 7 个目标 → 发版门禁永不覆盖 tempo 守卫。
  三处补齐，文案改为按数量输出。来源：REVIEW-R7 #13。

### 修复 —— 第七轮 review 批次 2（REVIEW-R7 #14–#21，8 项 P2）

- **弹幕到末尾后回退 seek 永不重扫（P2）**。回退 `while` 被 `dmIdx_ < list.size()` 挡住，
  播过最后一条后索引已等于 size，再往回拖整片无弹幕（状态栏仍显示"已加载 N 条"）。
  去掉外层判断，只留 `while` 判据。来源：REVIEW-R7 #14。
- **全局热键注册失败不回滚（P2）**。同 id 必须先注销再注册，原实现注销后失败直接返回 →
  旧热键静默失效而设置页仍显示旧键。改为失败时重新注册旧键并提示"已保留原快捷键"。
  来源：REVIEW-R7 #15。
- **跨片状态残留：A-B 循环与片段起止点（P2）**。内核 `close()` 重置了自己那份，桥接侧不重置
  → 换片后 Ctrl+L 第一次按走"清除"分支、Ctrl+E 拿旧片时间戳截新片（导出成功、内容错）。
  `open()` 里与章节标记同处重置。来源：REVIEW-R7 #16。
- **悬停缩略图在单开文件时永不出现（P2）**。`playlist.length > 0` 这个条件与抽帧无关，
  而双击/拖入/Ctrl+O 单开文件时列表为空 → 恒假。删掉该条件。来源：REVIEW-R7 #17。
- **播放列表"时长·分辨率"列不刷新（P2）**。`mediaInfoCached()` 是 Q_INVOKABLE 无 NOTIFY，
  C++ 侧早为它加了 `playlistModelVersion`，QML 一直没引用。绑定里读一次代数。
  来源：REVIEW-R7 #18。
- **导入设置只应用了一半（P2）**。`importSettings` 走 `loadState` 绕过所有 setter，只发
  `settingsChanged` → 主题/语言/弹幕/音频/字幕样式全部不刷新，提示却写"已导入并应用"。
  补发各维度信号并显式重下发字幕样式。来源：REVIEW-R7 #19。
- **双语字幕样式不在启动时灌入（P2）**。构造函数只设了字号，持久化的间距/次行颜色进不了
  libass（表头不生成 `Sub2` 样式）→ 重启后设置不生效。补 `setBilingual(...)`。
  来源：REVIEW-R7 #20。
- **静音窗口计量失真（P2）**。`switching_` 在开新设备前就置位（旧设备立刻静音），
  而计时从"新设备开好"才开始 → 少算整段开新设备时间（73~286ms），200ms 验收永远像达标。
  把置位与计时一起推迟到"停旧设备"前一刻；旧设备在开新设备期间持续出声。
  实测：耳机 39.4ms（总 316.8）、ToDesk 68.1ms（总 120.9），缓冲减少量与开新耗时吻合
  （277ms ↔ −0.28s、53ms ↔ −0.05s），underruns 增量 0。来源：REVIEW-R7 #21。

### 修复 —— 第五轮挂账清偿（R90：REVIEW-R5 P2-2）

- **音频设备切换失败会污染设备名（静默空操作的根因）**。`AudioOutput` 原先在规格校验
  **之前**就写 `device_name_`：一旦校验失败（驱动给的声道数与请求不一致），就留下
  "名字指向新设备、句柄仍指向旧设备"的矛盾状态。三重后果：设置页显示一个并不在用的设备；
  **重试同一个设备会被"同名即已在该设备"判成成功而不做任何事（用户永远切不过去）**；
  热插拔判定按错误的名字查列表 → 可能误报"设备已被移除"并擅自切回默认。
  修法：拆成"只打开+校验、不碰成员"（`openDeviceRaw`）与"校验通过后与缓冲处理同一临界区
  提交"（`commitDeviceLocked`）两步；规格校验抽成纯函数 `checkDeviceSpec()`
  （`core/AudioConfig.h`）便于单测。同时修掉 `bps_/dev_/device_rate_` 无锁写、
  而 `clock()/write()` 都持锁读的数据竞争。来源：REVIEW-R5 挂账 P2-2。

### 修复 —— 第六轮 review（REVIEW-R6，8 项：5 P1 + 3 P2）

- **D3D11VA 硬解下载目标从未分配缓冲 → 硬解画面黑（P1）**。`hw_sw_frame_` 只
  `av_frame_alloc` 了结构体、从未 `av_frame_get_buffer`，违反 `av_hwframe_transfer_data`
  "dst 须已按格式分配且尺寸与 src 相等"的契约 → 硬解帧每帧下载失败被丢 → 硬解路径黑屏。
  前五轮因无 GPU 结构性覆盖不到。现惰性按 `NV12 / 帧尺寸` 分配（分辨率变化时重建）。
  来源：REVIEW-R6 #1（**需 GPU 机器端到端确认**，CI/dummy 覆盖不到）。
- **loudnorm / 均衡器在 1x 开新片时静默失效（P1）**。两者是持久化成员、跨片不重置，但
  `open()` 旧判据只在倍速≠1x 时建滤镜图，且前片的一次性重建标志已被消费 → 新片音频
  处理静默丢失。现 `open()` 按持久化状态重新驱动建图。来源：REVIEW-R6 #2。
- **关闭字幕后 GPU(libass) 层字幕冻在画面（P1）**。关闭字幕的早 return 跳过了 libass
  层的 `suppress()` 擦除，上一帧字幕一直留在 GPU 层直到换片。来源：REVIEW-R6 #4。
- **打包门禁：健康包被误判"FFmpeg DLL 缺失"而 exit 2（P1）**。`package.ps1` 完整性检查的
  内层 `Where-Object` 把 `$_` 重绑成 FileInfo，命名匹配永远比不中 → 每个前缀都报缺失。
  来源：REVIEW-R6 #7。
- **安装包静默落到错误目录（P1）**。`installer.iss` 的 `OutputDir=..\dist` 相对路径 + 临时
  `.iss` 在 `%TEMP%` → Inno 按脚本目录解析，setup.exe 落到 `%TEMP%` 旁，而脚本绿退不报
  （第五轮修了 `DistDir` 漏了 `OutputDir`）。来源：REVIEW-R6 #8。
- `AudioTempo::init` 对 `tempo<=0` 死循环（P2）；全局热键 "next" 在单开列表外文件时跳到
  列表第 0 项（P2）；设置页"改键"后直接关窗把下一次视频键误当成改键（P2）。
  来源：REVIEW-R6 #3/#5/#6。

### 内部

- 新增 `wp-audio-tests` 16 条设备规格校验断言、`wp-core-tests` 6 条"失败的切换不得改变
  可观察状态"断言（全仓 151 → **173** 条，0 失败）；**5/5 变异验证变红**。
- 实测澄清挂账 P2-1（`clock()` 未扣设备在途延迟）：**SDL 2.30.10 的
  `SDL_GetQueuedAudioSize` 在 WASAPI 与 dummy 两个后端都恒返回 0**，所以"减掉 SDL 在途量"
  是空操作；在途量在设备渲染缓冲里、量级由设备周期决定（2048 样本 @44.1kHz = 46.4ms），
  精确校准需环录。该项保持挂账，但已从估计升级为有实测边界的待校准项
  （详见 [PITFALLS](docs/PITFALLS.md) §15.3）。
- 新增 [PITFALLS](docs/PITFALLS.md) §15：`xxxLocked` 后缀的持锁约定与
  `0xC0000409` 静默 fail-fast 的诊断路径。

## [1.7.2] — 2026-10-05

> **第五轮全量 code review 的修复版。** 前四轮聚焦"绿灯路径"，本轮专攻
> **失败路径与音频时钟一致性** —— 那类"自动化验证覆盖不到、低频但用户可感知"的缺陷。
> 完整清单见 [REVIEW-R5](docs/REVIEW-R5.md)。

共修复 17 条（13 P1 + 4 P2），13 条 P2 挂账（同文档按价值排序）。条数按 REVIEW-R5 的表格行计；
本行 2026-12-21 校订，原写"12 项 P1 + 5 项 P2"与表格的级别列对不上。

### 内核（音频主时钟一致性专项 + 管线健壮性）

- **video_loop 同步等待改为分片**：此前一次睡满 diff 且不可中断——seek/倍速切换
  造成的秒级 diff 会全部变成画面冻结。现每 ≤20ms 重读时钟，被改写立即收敛。
- **解码瞬时错误不再杀线程**：`receive_frame` 返回数据错误时此前 `goto done`
  杀死视频线程，demux 随后永久阻塞在满队列 → 整条管线假死（损坏文件必现）。
  现丢帧续播（ffplay 同款）。
- **无音频输出端点时降级无声播放**：远程桌面禁音频/音频服务停止时，此前整个
  文件都打不开；现与重采样失败同款范式降级，视频照常。
- **倍速切换时钟重锚定**：环形缓冲里的存量字节是旧速产出的，只改速度因子会让
  时钟用新速解释全部存量 → 瞬跳 ±(缓冲量×Δspeed)≈±5s（1x→2x 冻结数秒、
  2x→1x 爆丢帧）。现持锁重锚定缓冲末尾基准，播放头连续。
- **seek 后二次 clear 音频缓冲**：首次 clear 会唤醒卡在背压上的音频写线程，
  它手里的旧位置帧会把时钟基准覆写回旧 pts（大幅前跳后画面冻结数十秒的根因）。
- 修复 demux 包分布统计永不打印的问题（计数器误声明在循环体内）。

### 桥接

- **换片即清空旧弹幕**：新片匹配失败（无网络/匹配不到）时，旧片弹幕此前会
  从 t=0 整轴重放到新片上。
- **MediaLibrary 状态机接 `errorOccurred`**：`QProcess::FailedToStart`（ffmpeg
  被杀软隔离/缺失）不发 `finished`，此前状态机会永久卡死（"生成缩略图…"常转）。
- **改键不再被修饰键破坏**：组合键的修饰键 KeyPress 先于主键到达，此前第一个
  Ctrl/Alt/Shift 就清掉捕获态——任何组合键都绑不上。现修饰键只忽略、保留捕获态。
- EOF 后拖回重开补清内挂字幕（此前同句字幕在 GPU 路径画两遍）。
- 单开列表外文件后不再用陈旧 current_ 连播旧列表（`current_` 即正在播的不变量）。

### UI / 构建

- 播放列表抽屉的过滤框/字幕搜索框不再被空格、S、F、M、方向键等裸键吞输入。
- 修复 `libraryDir` 从未声明（R15 遗留悬空名）：空库引导文案此前永不显示、
  开抽屉会误扫进程 CWD 并清空已存的媒体库目录。
- 媒体库"选目录"的 URL 做百分号解码（含空格/中文的路径此前静默扫不到）。
- 资源管理器多选 → 打开方式：此前只播第 1 个、其余静默丢弃；现全部入列。
- `-Installer` 打包分支修复（临时 .iss 的相对路径改绝对路径；ISCC 失败现在
  会反映到退出码，CI 里不再出现"缺安装包但全绿"）。

## [1.7.1] — 2026-10-01

> **1.7.1 是修复版，重点是它修掉了 1.7.0 本身的问题。**
> 第四轮全量 review 查出 1.7.0 里有 5 个 P0 级故障，其中 3 个让应用在本环境启动即不可用
> （QML 模块加载失败那一项更是**进程启动即退**）—— 也就是说 1.7.0 在多数环境下
> 很可能根本起不来。1.7.1 的首要价值是把它修成可用的。
>
> 建议直接升级到 1.7.1，不要停留在 1.7.0。

第四轮全量 code review（2026-09-30）：分内核 / 桥接 / 应用三批推进，共 **29 条**
（按下面的条目计：缺陷修复 26 + 工程新增 3；把"字幕边界"的 4 类与"其他"的 4 项按子项
展开是 35 条——2026-12-21 校订，原只写"35 项"），均为修复，无新增用户功能。
本轮最关键的发现是**应用在本环境启动即完全失效**，以及一个长期存在的退出期堆损坏。

### 阻塞级（应用此前在本环境不可用）

- **QML 模块加载失败**：`Main.qml` 给 `Frame` 赋 `color` 属性——Fusion 风格的 `Frame`
  （Pane）既没有 `color` 也没有 `radius`。这会让**整个 QML 模块加载失败**，
  `engine.rootObjects()` 为空，进程启动即退。改用 `Rectangle`（本面板本就是纯背景容器）。
- **调用了从未定义的函数**：`Component.onCompleted` 里 `root.setPosition(...)`
  （R88 窗口位置记忆）该函数从未实现，抛 TypeError 中断后续语句，连带命令行启动
  文件的自动 `open()` 也不执行。已补实现。
- **主题单例属性读取返回 undefined**：`Theme.*` 全部 70+ 处绑定报
  `Unable to assign [undefined] to QColor`——**整屏配色静默失效**（界面能跑但配色全乱）。
  Qt 6.8.3 + 本机构建下 `pragma Singleton` 的属性读取失效、JS 函数也不可用
  （`Lang.tr` 报 `not a function`）。已把 Theme 下沉为 C++ context property
  （新增 `src/bridge/Theme.h`）、Lang 字典下沉为 `PlayerController::langText()`。
- **Controls 样式不支持 background 定制**：Win11 默认 native 风格下，控制栏与进度条的
  自定义底色被静默丢弃。已显式 `QQuickStyle::setStyle("Fusion")`。

### 修复

- **字幕边界：4 类静默失效**（解析成功但结果不对，不报错）：
  - `end <= start` 产出**死条目** —— `findAt` 用半开区间
    `t >= start && t < end`，这类条目永远命中不了，却照样收进列表，
    条数看起来正常但字幕不显示，每次查找还要白扫一遍。真实 srt
    （尤其 AI 生成 / 转换器产出）常见这种倒序时间。现直接丢弃 ——
    把 `00:00:05-->00:00:02` 猜成 4 秒是编造数据。
  - **未闭合 `<` 吞掉后半段文本** —— 原实现遇到 `<` 就进入标签态直到见到
    `>`；整行没有 `>` 时后半段全丢。字幕里 `5<10`、`a<b` 是合法内容
    （数学式、不等号）。实测 `a < b and 5<10` 只剩 `"a "`。
    现在只有「`<` 与 `>` 配对 + 标签体含字母且不含空白」才当标签剥离。
  - **纯 CR 行尾整份字幕丢失** —— 只找 `\n` 切行，2002 年前的 Mac 格式
    （至今仍有）会被当成一行处理，解析结果为空。改为同时识别 `\n` / `\r\n` / `\r`。
  - 多逗号畸形时间（`00:00:01,000,500`）整条丢弃 —— 原实现只归一第一个逗号。

  测试同步补 18 项边界回归（原 17 项 + 新增）。其中两条是**我的测试预期
  写错、代码是对的**：MSVC 的 `sscanf("%lf")` 不解析 `nan`/`inf`（停在 `0`
  上），所以那类输入退化成 0 秒而非 NaN；以及 2 万条测试数据里
  `start = i % 60` 让时间每 60 条重复，`findAt` 返回首个命中而非最后一条。
  两处都已改成断言实际语义。



- **性能面板在播放结束后显示假的音画偏差**：EOF 后视频停在末帧而音频把缓冲排空
  （实测多走约 0.2s），此后音频时钟不再推进，drift 永久冻结在 -0.731s。
  那不是失步，是"已经没有音频样本可播了"，但报一个具体数字会让人误以为
  播放结束这段出了不同步。音频时钟越过视频末帧超过 0.4s 即判为缓冲已排空，
  打印 `drift=n/a`。
  顺带实测确认（180s 素材 3 分钟播放）：**播放期间 drift 在 ±0.23s 内振荡、
  无累积趋势**；concat 素材的拼接点（30s/60s）也无跳变，时钟基准重置正确。
  音频时钟采用基于 pts 的绝对推导（`last_end_pts_ - used/bps*speed`）而非
  逐帧累加，结构上就不会累积漂移 —— 这点原设计是对的。


- **色彩矩阵按分辨率猜，导致饱和色偏色**（静默失效，无告警）：渲染层一直用
  `height >= 720 ? BT.709 : BT.601` 判断色彩空间，矩阵系数本身经核算完全正确
  （与从 Kr/Kb 推导逐位吻合，中性色自检偏差 0.00），错的是**选择**。
  会在两类真实内容上偏色：>=720p 的 BT.601 内容（老 DVD / 模拟录制 / 早期监控录屏）
  被当成 709；<720p 的 BT.709 内容（网络小视频 / 竖屏短视频）被当成 601。
  实测饱和色偏差最大 39/255（15%），中性色 0 —— 灰色和肤色正常，只有高饱和区域偏，
  所以第一眼看不出来，看久了只觉得"发闷/发艳"。
  本仓全部测试素材的 `color_space` 都是 `unknown`，本地怎么测都发现不了。
  现改为 `VideoPlayer::open()` 读 `codecpar->color_space` / `color_range`，
  经 `colorMatrix()` / `fullRange()` 透传到 `presentYuv()`，
  元数据优先、未标注仍按分辨率兜底（保留旧行为不引入回归）。
  验证：用 ffmpeg 重封装造带 bt709 元数据的样本，运行后打印
  `[video] 色彩矩阵：BT.709（来自流元数据）`。



- **快捷键录制功能整体失效**（守卫脚本首日抓到）：`Keys.onPressed` 原挂在 `ApplicationWindow` 上，而 `ApplicationWindow` 不是 `Item`，附加属性附着必然跳过（引擎报 `Could not attach Keys property ... is not an Item`）。设置里点「改」后按任何键都无反应，捕获状态卡住不退出。已移至铺满窗口的 `Item videoStage` 并加 `focus: true`。常规快捷键因 R35 已迁至 `Shortcut`（基于窗口、不需要 Item）而一直可用，恰好掩盖了这个洞。
- **CI 门禁缺少 QML 运行时判据**：新增 `scripts/ci-check.ps1`，同时检查进程退出码与 stderr 中的 QML 错误 —— 后者才能抓住「跑起来了但功能不对」（配色静默失效、附加属性附着失败）。已实测可复现拦截：注入 `Frame.color` 后应用 `exit=-1`，守卫报出首条根因 `Cannot assign to non-existent property "color"`。


- **退出期堆损坏（0xC0000374，长期存在）**：`VideoImageProvider` 把 `std::mutex` +
  `QImage` 作为成员，而 `QQmlEngine::addImageProvider` 会**值复制** provider——
  带锁的类被值复制是未定义行为，且 `QImage` 隐式共享计数跨越副本。引擎析构释放其中
  一份后，残留计数指向已释放控制块。已把帧状态外移到 `VideoFrameSink`
  （新增 `src/bridge/VideoImageProvider.h` / `VideoFrameSink.h`），provider 变无状态适配器。
- **内核·分辨率切换崩溃**：`rebuild_video_buffers()` 释放 `sws_` 后从不重建，而
  `sws_getContext` 只在 `open()` 调过一次。任何分辨率中途变化（转码拼接流、HLS 自适应
  切档）后，RGB 回退路径的 `sws_scale(sws_, ...)` 解引用空指针。已重建 + 补空指针防护。
- **内核·均衡器静默失效**：`apply_tempo()` 的 1x 直通判据漏了 `eqPreset_`，
  用户在 1x 下开 EQ 时滤镜图被销毁，EQ 完全不生效。已修正判据。
- **内核·违反架构约束**：`chapters()` 用了 `QString`，但内核约定不含任何 Qt 头
  （此前靠 player-app 的 `/FI` 强制包含才编过）。已改为 `snprintf`。
- **内核·分配检查缺失**：`av_frame_alloc`/`av_malloc` 返回值未检查，OOM 即崩；
  尺寸乘法在 4K 下已接近 `int` 边界。已补全部检查并改用 `size_t`。
- **内核·字幕日志刷屏**：每条字幕打 2 行 stderr（上千条 = 上万行），拖慢 demux 供料
  线程。已改为只报异常。
- **内核·片段导出**：`ClipExporter` 缺流索引越界检查、忽略 `av_write_trailer` 返回值
  ——损坏文件仍报"成功"。已修。
- **桥接·配置写入非原子**：`settings.json` 是全部设置的唯一真值源，原实现直接
  truncate 覆盖，写到一半被杀则 `fromJson` 失败静默返回空对象 = 用户设置全丢。
  已统一为 `.tmp`+rename 原子写（含 `library.json`/`bookmarks.json`）。
- **桥接·预览缓存泄漏**：`previewPending_` 只 insert 不 delete，浏览媒体库几小时
  累积上千项，且该 key 被永久标记"正在抽"——缓存被淘汰后再也请求不回来。已修。
- **桥接·RHI 资源泄漏**：`VideoRhiRenderer` 无析构函数，纹理/缓冲/管线/srb 全不释放。
  已补析构，并修好 shader 加载失败时的"永久黑屏无恢复路径"。
- **桥接·弹幕串台**：换片时上一集的弹幕响应会覆盖当前集。加世代号丢弃过期响应，
  并把 16MB 文件哈希移出 GUI 线程。
- **桥接·路径比较不一致**：`MediaLibrary::removeEntry` 用 `==` 而 `find` 用
  `samePath`（归一 + 大小写不敏感），导致"找得到却删不掉"。已统一。
- **桥接·关机权限误判**：`acquireShutdownPrivilege` 先 `CloseHandle` 再读
  `GetLastError`，句柄关闭会重置 last error，把"权限没给上"误判成成功。已修正取值顺序。
- **应用·minidump 无效**：`ClientPointers=FALSE` 等于声明"没有异常上下文"，
  dump 里没有 ExceptionRecord，WinDbg 无法定位崩溃帧。已改为 `TRUE`。
- **应用·单实例转发失效**：硬编码窗口类名 `Qt683QWindowIcon`（含 Qt 小版本号），
  Qt 一升级即失效。改为类名族匹配（`Qt6<digits>QWindowIcon`）。
- **应用·多选打开丢文件**：单实例只转发 `argv[1]`，资源管理器多选打开时其余文件被
  静默丢弃。已改为转发全部参数。
- **应用·静态局部对象生命周期倒置**：`ThumbBar`/`JumpList` 是 `static` 局部变量，
  活到 `main` 返回——晚于栈上的 `QGuiApplication` 析构，析构时调 COM 已无源之水。
  已改为栈对象。
- **其他**：`SrtParser` 负时间轴防护；`AudioOutput` 的 FFT 暂存从函数级 static
  改为成员；`DanmakuClient` 死条件清理；teardown 守卫（弹幕 item 在
  `Component.onDestruction` 回写已释放父对象 = use-after-free）。

### 构建与工程

- **Qt 运行时自动部署**：此前 `CMakeLists.txt` 只自动拷 FFmpeg/SDL2/libass 的 DLL，
  Qt 的 31 个运行时 DLL 靠人工跑 `windeployqt`。"删掉 `build/` 重建"这种本该无害的
  操作会变成破坏性的（`0xC0000135` 或 `plugin not found`）。已挂到 POST_BUILD，
  与 `--qmldir app/qml`（**必须带 `/qml`**）一起固化在 CMake 里。
- **打包脚本重写**：`scripts/package.ps1` 改为单命令完成"环境体检 → 构建 → 跑测试
  → 组装 → 校验"，版本号单一真值源（`project(VERSION ...)`），新增 `-SkipBuild`/
  `-NoZip`/`-Installer`/`-CheckOnly`/`-Manual` 五个参数与产物完整性校验。
  新增 [docs/PACKAGING.md](docs/PACKAGING.md)。
- **PITFALLS 补两节**：§12 QML 单例/样式的失效模式与调试手法；§13 堆损坏定位流程
  （`_CrtCheckMemory` 在 Release 下是空操作、`HeapValidate`+VEH 才是有效手段）。

## [1.7.0] — 2026-09-25（R85~R88）

1.6 发布后的第十批：字幕深水区 + 导航与多屏补件（小批快跑延续）。

### 字幕（R85）

- 字幕样式预设：字号/边距/双语间距/次行颜色四参数打包为命名快照（presets.json），
  设置页存为/切换/删除；应用走既有 setter（预设是快照不是第二真值源，改参数后
  预设不跟着变）；当前档名随 settings.json 记忆

### 导航（R86/R87）

- 章节导航：上一/下一章 Shift+Left/Right（章内已播 >3s 先回本章开头的标准 prev
  语义），章节菜单点亮当前章（有内挂章节的 mp4/mkv 生效）
- F1 快捷键提示卡：汇总表读 R35 键位表实时渲染（改键后即时反映），改键面板与
  提示卡共用一份 action→名称映射

### 多屏（R88）

- 窗口位置按屏记忆：关窗记 x/y + 屏 displayName，重启回原屏原位；屏已拔/坐标
  越界时回落系统默认定位（NaN 哨兵，不硬设）

## [1.6.0] — 2026-09-24（R79~R83）

1.5 发布后的第九批：智能播放 + 体验补件（批次缩至 5 轮，小批快跑）。

### 智能播放（R79）

- 自动跳过片头/片尾：open 后台 blackdetect 预扫（前 90s/后 60s 窗口，全异步链式），
  片头黑段自动越过、片尾一次性提示"实质播完"；结果 md5 缓存（二次打开即命中）；
  网络流跳过；开关持久化、默认关（预扫有 IO 成本）

### 体验补件（R80/R81/R82）

- 播放列表搜索过滤：Drawer 搜索框 300ms 防抖、view-only 语义（过滤条目携带原始
  索引防点击错位，连播推进不被过滤打断），过滤态禁拖拽
- HDR 亮度微调修复：亮度对 HDR 改为 tonemap 前曝光（±1 档，Reinhard 缓滚），
  不再把已压到 1.0 的高光裁平（SDR 行为不变）
- 视频旋转按片记忆：rotation.json（竖拍片转一次重启自动转正），双击复位即清记忆

### 桌面集成（R83）

- 拖拽到任务栏图标：DragAcceptFiles + WM_DROPFILES（窗口最小化时的唯一拖拽入口），
  语义对齐 QML DropArea（字幕装载/文件夹展开/视频打开），完成后前置窗口

## [1.5.0] — 2026-09-24（R71~R77）

1.4 发布后的第八批：交互密度 + 系统协同 + 内容管理。

### 画面与交互（R72/R74）

- 显示比例：适应源（默认）/ 16:9 / 4:3 / 拉伸填满四档（几何层实现，与画面手势
  transform 分层互不冲突；持久化）
- 截图连拍参数化：帧数（2~30）/采样率（1~24fps）对话框 + 最近值记忆（右键菜单
  "连拍 PNG…"）

### 系统协同（R73/R76/R77）

- 播放防休眠：真在播时系统/屏幕保持常亮（SetThreadExecutionState，
  QueuedConnection 单点重算保证 per-thread 语义正确；暂停/停止即恢复休眠计划；
  默认开，可关）
- 设置导出/导入：schemaVersion 校验（未来版本拒绝）、导入后热应用（无需重启）
- 任务栏进度条：播放=绿色进行、暂停=黄色、停止清除（复用 R21-2 ITaskbarList3
  栈，1s 节流防拖累任务栏重绘）

### 内容管理（R75）

- 章节标记：播放中打点（3s 去重防手抖）→ OBS/YouTube 兼容格式导出（每行
  `M:SS 标题`，可贴进视频简介）；会话级，换片自动清空

（R71 缩略图条经调研确认 R36 悬停预览已覆盖核心价值，零代码改动顺延）

## [1.4.0] — 2026-09-24（R63~R69）

1.3 发布后的第七批：字幕/信息深水区 + 性能可视化。

### 字幕与列表（R63/R65/R67）

- libass 特效标签：srt 的 `{...}` ASS 标签透传（卡拉OK `\k`/定位 `\pos` 生效）+
  `\fn` 字体切换过滤（不可信 srt 的字体回退注入面 + 统一样式）
- 播放列表媒体信息列：条目右侧显示 时长·分辨率（delegate 可见时惰性 ffprobe +
  进程内缓存 + 代数计数刷新，大列表不卡 UI）
- 字幕偏移导出（R57 挂账）：调好的时间偏移一键固化成 `<原名>.shifted±x.xs.srt`
  （时间戳平移重写 + 重编号，任意播放器直接对上口型）

### 诊断与体验（R66/R68）

- 启动性能剖析：`WP_BOOT_PROF=1` 输出五阶段耗时（proc-start/qt-app/controller/
  qml-loaded/window-ready），瓶颈定位不盲优化
- 截图格式选项：PNG 无损 / JPEG+质量滑杆（`saveToFile` 无质量参数，落盘改走
  controller 侧 `QImage::save`；格式/质量持久化）

### 音频可视化（R69）

- 频谱条：音频回调线程 256 点 FFT → 16 个对数频带（40Hz~16kHz，attack 即时/
  decay 平滑），视频区底部 Canvas 50ms 轮询渲染，零锁（原子频带数组）；开关
  持久化默认关

（R64 弹幕屏蔽词经调研确认 R26 已全链路建成，零代码改动——记录教训后顺延）

## [1.3.0] — 2026-09-24（R53~R61）

1.2 发布后的第六批：挂账清偿（R53/R54）+ 进阶用户补件。

### 挂账清偿

- 精确剪辑重编码导出（R53，R30 挂账）：片段起止点 → 帧精确 MP4（libx264 CRF /
  NVENC/QSV/AMF 硬编探测，-ss 前置逐帧解码），与流拷贝模式并存（快但不精确 vs
  帧精确但慢），右键菜单直达
- HDR 白点色调映射（R54，R28 挂账）：MaxCLL/mastering 元数据进 shader 替换固定
  ×2 余量（高光不死白/暗场提得动）；顺带修复 R29 画面调节四参数因 std140 布局
  错位从未生效的隐性 bug

### 进阶用户（R55/R57/R58/R60）

- 播放列表智能排序：剧名-季-集自然排序（QCollator numericMode，S2E10 排在
  S2E9 后），批量入列生效、手动拖拽不被覆盖
- 字幕时间轴偏移：±60s 滑杆（对白不同步补偿，持久化）
- 音轨延迟：±5s 滑杆（音画不同步补偿，只动同步比较不动进度条，持久化）
- 截图连拍：当前时刻起 N 帧 PNG 序列（image2，独立子目录）

### 可靠性与扩展（R56/R59/R61）

- 崩溃反馈包一键导出：dmp + 环境说明 → 桌面 zip（无 dump 也可打包，info.txt
  提醒脱敏）
- 看完关机/睡眠：列表播完触发 60s 可取消倒数（不持久化——误触发代价高）
- 语言包外部化：lang/en.json 覆盖内置英文词典，热加载（用户可自译免重编译）

## [1.2.0] — 2026-09-24（R43~R51）

1.1 发布后的第五批：挂账清偿 + 体验补件 + 可诊断性。

### 全局与诊断（R43/R51）

- 全局热键：Ctrl+Alt+P 暂停 / Ctrl+Alt+N 下一集（RegisterHotKey，最小化也生效；
  冲突提示；随 settings.json 持久化，R35 挂账清偿）
- 崩溃报告离线包：minidump 落盘（AppData/crash.dmp，WinDbg/VS 可直接打开）+
  三件套收集说明（dmp/启动日志/版本，复现步骤由用户补填）

### 画质与音质（R46）

- 响度归一化（loudnorm，EBU R128）：开关 + 目标响度可调（对白忽大忽小拉平）；
  前置滤镜链架构（插在 atempo 前，响度统计按原始时间轴）
- 均衡器：人声/音乐/电影三预置 + 自定义 10 段（改段自动进自定义档，即时生效）

### 播放与导出（R44/R47/R50）

- 进度条悬停缩略图缓存上限：超 200MB 按 mtime 淘汰最旧（R36 挂账清偿）
- 动图导出：片段起止点 → GIF（palettegen/paletteuse 两遍法调色板）或 APNG，
  三档帧率/宽度，视频区右键菜单直达
- 画面手势：双指缩放/平移/旋转（PinchHandler），Ctrl+滚轮鼠标模拟，
  缩放态拖拽平移，双击复位（未变换时保持全屏语义）

### 界面与信息（R45/R48/R49）

- 字幕双语叠放：次行间距/颜色可调（libass 双事件 Sub2 样式）+ 字幕全文搜索
  （防抖搜索框，命中列表点击跳转）
- F4 视频信息面板：codec/pix_fmt/HDR 元数据/码率/轨道统计（与 ffprobe 同源）
- 播放历史统计：观看时长/完成度/最常播放 Top10（全本地，无网络上报）

## [1.1.0] — 2026-09-24（R23~R41）

1.0 发布后的功能批次：稳定性债清偿 + 深水区功能 + 体验横向铺开。

### 稳定性（R23/R24 收官）

- 1 小时循环 soak + 200 次开/关泄漏体检（docs/SOAK-R23.md）：0 崩溃、无资源泄漏
- 修复跨线程 `QQuickItem::update()` 崩溃（解码线程改 QueuedConnection 投递，
  消灭 soak 中 79,054 条警告与实测恶化的 0xc0000005）
- PacketQueue 世代计数：flush 唤醒阻塞生产者丢弃旧包（评审修复，含单测回归网）
- 退出时先停内核 join 视频线程（rhiItem_ UAF）；HICON 泄漏；AVIO 中断回调
  （网络断流不再冻结 GUI）；COPYDATA 尾部 NUL 修正
- 更新检查（Gitee Release latest 异步比较，仅提示可关）

### 字幕与弹幕（R25/R26/R31）

- libass 特效字幕落地：ASS/SRT 经 ass_render 出 RGBA 位图，第 4 纹理进 GPU 合成
- 弹幕打磨：字号/不透明度/显示区域/密度/屏蔽词 + 滚动/顶部/底部三模式轨道
- 外挂字幕自动匹配：同目录扫描 + 语言后缀评分（双语>简中>繁中>zh>eng）；
  手动拖入支持 .ass/.ssa

### 画质（R28/R29）

- HDR/10bit：PQ/HLG 色调映射 + BT.2020→709 色域收敛（shader 端）；
  高位深源归一化进 GPU 渲染路径（不再掉 RGB24 CPU 回退）
- 画面调节：亮度/对比度/饱和度/色温滑杆，实时生效，随文件记忆

### 播放功能（R30/R32/R34/R37）

- 截图升级：整视频区容器抓取（GPU+字幕+弹幕一并入图）
- 片段截取 v1：I/O 标记 + Ctrl+E 流拷贝导出（-c copy）
- 播放列表 2.0：拖拽排序、收藏置顶（持久化）、文件夹监视自动入列
- 流媒体进阶：直播流判定（禁拖动、EOF 不触发连播）；性能面板显示码率/直播标记
- 进度条悬停缩略图预览（5s 桶磁盘缓存 + ffmpeg 后台抽帧）
- A-B 循环（Ctrl+L）、书签（Ctrl+B，按文件持久化）、章节导航（章节菜单跳转）
- 音频输出设备热切换（不断播）+ 重采样器参数（soxr）

### 界面（R35/R38/R39/R40）

- 键位自定义：设置页可视化改键（捕获态）+ 冲突检测 + 持久化
- 画中画：主窗口变身 mini 模式（置顶/无边框/几何记忆，Ctrl+P）
- 主题 2.0：亮色主题 + 强调色（Theme 单例，运行时热切）
- 界面语言：中文/English 切换（轻量字典方案，Lang 单例）
- 媒体库 2.0：mtime 增量扫描（文件替换自动重取时长/缩略图）

## [1.0.0] — 2026-09-13（M0~M22）

首个正式版。自研播放内核（C++/FFmpeg/SDL2）+ Qt QML 界面：

- 播放核心：软解/硬解 D3D11VA、GPU YUV 渲染（QQuickRhiItem）、音频主时钟同步
- 字幕：SRT 解析渲染 + 内挂字幕流 + 多轨切换
- 播放列表/文件夹导入/EOF 连播/续播/倍速（atempo 变速不变调）
- 网络流 http/m3u8；弹弹play 弹幕对接
- Windows 桌面集成：单实例、任务栏缩略图按钮、跳列表
- 分发：Inno Setup 安装包（文件关联）+ 便携包；1h soak 验证
