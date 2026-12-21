# 第七轮 Code Review（2026-10-23，1.7.2 之后）

三批并行深读（内核 17 文件 / 桥接 16 文件 / QML+构建脚本），子代理报告经**人工逐条读码 + 实测**
核实后，候选 **32 条新发现**（不含从第五 / 六轮转列来的条目）。按审查批次推进：批次 1、2 当天完成，
批次 3、4 是 2026-12-18 的清偿轮 R92 / R93。计数口径：**条数与级别都按表格行计**——批次 1 提交
标题里的"9 项 P1"是优先批的批口径，逐条级别见下表（8 P1 + 5 P2）。

## 本轮核实口径（比前几轮更严）

每条 P1 必须有一类**硬证据**，不接受"读起来像有问题"：

| 证据类型 | 本轮用例 |
|---|---|
| 实跑复现 | 无音轨 EOF（`v_only.avi`）、CI `-Only` 传参（exit 3）、PS 脚本解析错（3 处） |
| 上游契约条文 | `av_hwframe_transfer_data` 的 dst 格式要求（hwcontext.h）、`avcodec_parameters_to_context` 必要性 |
| 调用链闭环 | `current_ == -1` 的三处消费点、`subtitleText_` 的两条写路径 |

同时剔除/降级了子代理的若干"形式成立但触发面近乎为零"的判断（见文末「未采信」）。

---

## 批次 1 已修（13 条：8 P1 + 5 P2）

### 内核 `src/core`

| # | 级别 | 问题 | 证据 | 修复 |
|---|---|---|---|---|
| 1 | P1 | **无音轨文件 EOF 回调永不触发** → 自动连播 / 列表循环 / 看完关机全部静默失效。`eof_cb_` 全仓只有 `audio_loop` 尾部一处调用，而 `audio_loop` 只在 `acodec_ != nullptr` 时启动；无音轨（或音频设备打不开降级无声）时没有任何线程通知 EOF | **实跑**：`v_only.avi`（10s，无音轨）播 14s，日志止于 `[sync] video=8.9s`，**无任何 EOF/playlist 输出** | 抽出 `notifyEofOnce()`（统一防重）+ `video_loop` 在 `audio_stream_ < 0` 时调用；有音轨仍由 `audio_loop` 等缓冲播空后调。修后实测 `[eof] EOF 触发（video-only）` + `[playlist] EOF -> 列表播完` |
| 2 | P1 | **10bit（P010）硬解必黑屏**：下载目标格式与解交错链源格式都写死 `AV_PIX_FMT_NV12`。D3D11VA 的 `sw_format` 随位深变化（8bit=NV12、10bit=P010/P016），transfer 要求 dst 格式在可传输列表内；更糟的是 P010 按 NV12 尺寸分配只有一半大小，部分 FFmpeg 版本会越界写 | **契约**：`hwcontext.h` 要求 dst.format 匹配 `av_hwframe_transfer_get_formats`；第六轮 #1 只修了"没 get_buffer"，格式仍写死 | 从 `hw_frames_ctx->sw_format` 动态取，新增 `hw_sw_fmt_` 记忆；格式/尺寸变化时连解交错链一起重建；`av_frame_get_buffer` 的 align 由 1 改 0 |
| 3 | P1 | **热切换改了设备采样率后不重建 `swr`/atempo 图** → swr 仍按旧率产出、设备按新率播放：音调与速度整体偏移（44.1k→48k 快 8.8%），`clock()` 同步漂移，视频持续落后 | **调用链**：`switch_audio_device` 只转发；`build_swr` 仅在 `open()` 调用一次。而 `AudioOutput.h` 自己写明"调用方须用 `deviceRate()` 建 swr" | `switch_audio_device` 比较切换前后设备率，变化则投递 `swr_rate_req_`；`audio_loop` 循环头消费 → `rebuild_audio_for_rate()`（持 `speed_mu_`，不能在 GUI 线程抢锁）；`apply_tempo` 拆出不取锁的 `apply_tempo_locked` 供复用 |
| 4 | P2 | **A-B 循环在无音轨文件上完全失效**：回跳门卫只写在 `handle_audio_frame` 里，无音轨时视频线程自行定速、根本不经那条路径，而 UI 照常显示"循环中" | **调用链**：`loop_b_` 全仓只有音频路径引用 | 抽 `maybeLoopBack()`，`video_loop` 更新 position 后（`audio_stream_ < 0`）也判一次 |
| 5 | P2 | **内挂字幕解码器漏 `avcodec_parameters_to_context`** → dvdsub 调色板等 extradata 全丢（字幕颜色错/解码器 init 失败）。视频与音频路径都做了这一步，唯独字幕流跳过 | **对照**：`VideoPlayer.cpp` 视频 107 行、音频 261 行均有该调用 | 补上；失败时与其它路径同口径置 `sub_stream_ = -1` |
| 6 | P2 | **`rebuild_video_buffers` 分配失败后 `rgb_frame_` 仍指向已释放缓冲** → 下一帧 `sws_scale` 写野指针（堆破坏），`frame_cb_` 收到 nullptr | **代码**：失败分支只跳过"重新绑定"，未让旧指针失效；`sws_` 仍会重建 | 失败时 `av_frame_unref(rgb_frame_)`，且 `sws_` 只在 `rgb_buf_` 可用时才建 |
| 7 | P2 | **流查找失败返回的是 AVERROR 而非 -1**（实测 `-1381258232`）→ `currentSubtitleTrack == -1` 恒假，字幕菜单的「关闭」项永远不勾选 | **实跑日志**：`[subtitle] 内挂字幕流: -1381258232 (无)` | 失败统一归一化为 `-1`（音频流同样处理） |

### 桥接 `src/bridge`

| # | 级别 | 问题 | 证据 | 修复 |
|---|---|---|---|---|
| 8 | P1 | **`subtitleText_` 一半加锁**：`loadSubtitle` 与 `setSubtitleEnabled` 两处主线程裸 `clear()`，而视频线程 `updateSubtitle` 持 `subMu_` 写同一 QString → QArrayData 引用计数竞争，偶发堆损坏 | **代码**：同一函数里 `subs_` 加了锁、紧邻的 `subtitleText_` 没加 | 两处都并入 `subMu_` 临界区 |
| 9 | P1 | **`current_ == -1` 被三处按旧语义使用** → ① 资源管理器多选打开时 `open(第1个)` 后 `addToPlaylist(其余)` 命中 `current_ < 0` 立刻 `playAt(0)`，**播的是第二个文件**；② 单开列表外文件时拖文件夹入列会抢播；③ 该片 EOF 跳到列表第 0 项 | **调用链**：`Main.qml:231-236` 先 open 再 addToPlaylist；`onEof` 的 `(-1+1)=0 < size` 恒真 | `open()` 统一用 `indexOf` 赋值；`addToPlaylist` 加 `currentPath_.isEmpty()` 区分"未开播"；`onEof` 加 `current_ >= 0` |

### 构建 / 脚本

| # | 级别 | 问题 | 证据 | 修复 |
|---|---|---|---|---|
| 10 | P1 | **CI 门禁从未真正跑过**：`.workflow` 用 `-File ... -Only check,build,test,smoke`，而 `-File` 模式**不做逗号分词**，`[string[]]$Only` 收到单元素 → 走"未知阶段"分支 | **实跑**：`-Only check,build` → `[X] 未知阶段 'check,build'`、`EXIT=3`（脚本头部自己就写着这个坑） | 改 `-Command "& ...; exit $LASTEXITCODE"`；实测 `-Only nosuch1,nosuch2` 报错只提 `nosuch1`（逗号已正确拆分） |
| 11 | P1 | **`fetch-libass-runtime.ps1` 无 UTF-8 BOM** → PS 5.1 按 936 解析，中文注释吞掉引号/换行，**整份脚本 3 处语法错、完全无法执行** → 干净机器上 libass 依赖链无法重建 | **实测**：`[Parser]::ParseFile` 报 L110 字符串缺终止符 + L80 缺 `}` ×2；字节 `23 20 66` | 以 UTF-8 with BOM 重写；顺带体检 `scripts/*.ps1` 全部 0 错误 |
| 12 | P1 | **`run_tests.sh` 三重假绿**：MSBUILD/PATH 写死作者机器路径、构建失败只记 SKIP 不计入退出码、`BUILT==0` 仍 `exit 0`；且清单缺 `wp-tempo-tests` | **实跑**：本机因路径恰好匹配而"ALL PASS（6 个目标）"；换机则 0 个目标也报成功 | 改用 `cmake --build`、路径由脚本位置推导、构建失败单列 `BUILDFAIL` 并入退出码、`BUILT==0` 退出 1、补第 7 个目标。修后 `ALL PASS（7 个目标）` |
| 13 | P2 | **发版链 `package.ps1` 缺 `wp-tempo-tests`**（target 列表、"6 个套件"文案、`-Manual` 帮助块三处）→ 发版门禁永不覆盖第六轮的 tempo 守卫 | **代码**：`CMakeLists` 有第 7 个 target，`ci-check` 已收录，`package.ps1` 两处列表都没有 | 三处补齐，文案改为 `$($tests.Count)` |

> 编号 10~13 是本轮 UI / 构建批的发现，同属门禁类，随批次 1（优先批）一起提交。级别按逐条
> 标签计（#13 为 P2）。

## 验证

- **构建**：`player-app` 0 错误（仅既有 translations / VCINSTALLDIR 环境警告）
- **单测**：`run_tests.sh` → **7 套全绿**（新脚本实跑）
- **实跑回归**：无音轨 EOF 触发、有音轨 `[audio] EOF 等缓冲播空 → [eof] → [playlist]` 链路未变、
  字幕流号 `-1`、字幕/弹幕/音频正常
- **脚本**：`scripts/*.ps1` 语法体检全 0 错误；`package_checks.tests.ps1` 5 条仍全绿

## 本批次未能实测的项（如实记录）

- **#2 10bit 硬解**：本机 `[hw] D3D11VA 不可用，软解`，需要带 D3D11 的 GPU + 10bit HEVC 片源。
  契约层面确认成立（`sw_format` 动态取后，8bit 路径行为不变）。
- **#3 热切换重建**：本机 4 个输出设备**都回显请求采样率**（实测三次切换均 44100Hz），
  触发不了"设备率变化"分支。需要两台默认率不同的设备（如内置 44.1k + HDMI 48k）。
  代码路径已就位，逻辑为"比较前后 `deviceRate()` + 异步重建"。

## 挂账（批次 1 后 23 行；批次 2 处理 8 行；余 16 行由 R92 清内核 8 行、R93 清桥接 5 + UI 3 行——至此全部有处置：15 条代码清偿 + 1 条复核不成立）

> 16 行里有 5 行是第五 / 六轮已登记条目的转列（`loop_a_/loop_b_`、音频时钟、状态字段原子化、
> EOF 世代、黑帧预扫），B5 的前半（Danmaku UAF）同理——它们不重复计入本轮的 32 条新发现。
> 各条的验证缺口现状见 [OPEN-ITEMS](OPEN-ITEMS.md)。

### 内核（8 条）

| 级别 | 问题 | 备注 |
|---|---|---|
| P2 | 视频解码器从不 drain（`send_packet(nullptr)`）→ 每个文件结尾丢 `thread_count` 帧（25fps 下 0.3~0.6s） | **R92 已清偿**：draining 态冲刷到 EOF，跳过音频节拍/落后丢帧/A-B 回跳；变异验证 134→150 帧、末帧 5.32→5.96 |
| P2 | 全链路未归一化 `AVFormatContext.start_time` → `.ts` 等 start_time>0 的片源进度/时长/字幕/拖动整体偏移 | **R92 已清偿**：对内外统一归零到文件内时间；`-1` seek 通道本就是 0 基，不能再补起点（PITFALLS §19） |
| P3 | seek 无法打断阻塞中的 `av_read_frame`（`io_interrupt` 只看 `io_abort_`）→ 网络卡顿时拖动最长 15s 无响应 | **R92 已清偿**：`io_wake_` 打断 + `AVERROR_EXIT` 按标志区分 seek/断流；本机无稳定网络阻塞素材，未端到端实测 |
| P2 | `loop_a_/loop_b_` 裸 double 跨线程读写 | **R92 已清偿**：改 `std::atomic<double>`，回跳前各取一次快照再比较 |
| P2 | `AudioOutput::clock` 未扣设备在途延迟（~46ms 恒定超前） | **R93 已补偿**：按 SDL 回调块 2048 帧建模扣减（暂停不扣、切倍速连续）；绝对值仍待环录复核 |
| P2 | `is_open_/width_/height_/duration_sec_/fps_` 非原子，GUI 读、解码写 | **R92 已清偿**：全部原子化；`close()` 分开 store，`open()` 成功后才置 `is_open_` |
| P2 | EOF 回调排队 `onEof` 与"EOF 后 seek 重开"的世代竞态 | **R92 已清偿**：`generation_` 随 `open()` 递增，桥接队列回调比对世代，过期通知直接丢弃 |
| P2 | 黑帧预扫进程不随换片终止（连按 PgDown 堆积解码进程） | **R92 已清偿**：`stopBlackScan()` 断连接 + kill + 回收；头/尾链式进程都记账，换片/重扫前先收旧进程 |

### 桥接（5 条）

| 级别 | 问题 | 备注 |
|---|---|---|
| P2 | `feedInternalSubToAss` 用 `subs_.empty()` 当"无外挂"判据，外挂 `.ass` 挡不住内挂流 → 内外字幕叠画；`assFedInternal_` 又让换轨时 `clear()` 清掉外挂 track | **R93 已清偿**：新增 `extSubActive_`（按外挂实际装载结果置位，`.ass` 也算），内挂流不再混入；`appendEvent` 只允许写 Stream track |
| P2 | 双语字幕：启动灌入已修（`setBilingual`），**播放中改了仍需重载字幕才生效**（`setBilingual` 对已装载 track 无效） | **R93 已清偿**：`AssRenderer` 记录来源（ASS 原文/srt 条目/流式事件），`setBilingual` 对 Srt/Stream 立即重建 track |
| P2 | 暂停时拖画面调节滑杆不生效（`ubuf_` 更新被 `framesUploaded_` 门控） | **R93 已清偿**：uniform 单独 `uniformDirty_` 门，暂停无新帧也重传 48B；GUI 拖动待实测 |
| P2 | 解码线程 emit 的 `frameSizeChanged/renderModeChanged/subtitleGpuActiveChanged` 直接驱动 QML 改 `QQuickItem` 几何 | **R93 复核不成立**：跨线程信号自动排队，QML 绑定在 GUI 线程求值；`renderMode/subtitleGpuActive` getter 读 atomic。保留长跑观察 |
| P2 | `DanmakuClient` 哈希任务捕获 `this` 的退出期 UAF；`MediaLibrary::load` 对损坏 JSON 静默空库 | **R93 已清偿**：析构置停机位并等 `tasks_` 归零；`library.json` 解析失败改名 `.corrupt` 备份，不再静默空库覆盖 |

### UI / 构建（3 条）

| 级别 | 问题 | 备注 |
|---|---|---|
| P2 | `chaptersList()` / `statsTop(10)` / `eqBand(index)` 当模型/绑定源 → 章节菜单空、统计不刷新、EQ 滑杆不动（热键标签已在批次 2 用 `hotkeyVersion` 修好，这三处仍挂） | **R93 已清偿**：章节复用 `chapterCount`（NOTIFY=tracksChanged）；新增 `statsVersion`/`eqVersion`，QML 读版本号重建绑定 |
| P2 | 设置页键位标签直调 `Q_INVOKABLE` 且注册路径不发信号 → 改键后标签不刷新 | **R93 已清偿**：设置页热键列表的绑定补读 `hotkeyVersion`（F1 卡与全局热键此前已修） |
| P3 | 收藏星标点击不变化（`isFavorite()` 进绑定 + `toggleFavorite` 只在全收藏时发信号）；`package.ps1 -Version` 分支不可达；`package_checks.tests.ps1` 把被测逻辑抄进测试且无 CI 入口 | **R93 已清偿**：新增 `favoritesVersion`；`Get-AppVersion` 显式 `-Version` 最优先（实测 1.8.0）；逻辑抽 `scripts/lib/package-lib.ps1`，测试 dot-source 真实实现并接入 `ci-check` |

## 未采信（避免误报）

- `VideoRhiItem::render` 在 `sub_` 与 `texSubSize_` 不匹配时仍 draw：追调用链后确认 `presentYuv` 与
  `presentSubtitle` 在同一帧内顺序执行、尺寸恒同步，触发窗口近乎为零。
- shader uniform 布局：`yuv.frag` 的 std140 偏移与 `VideoRhiItem` 手写的 48 字节 range 完全对齐，
  `sub.frag` 的预乘 alpha 与 `One/OneMinusSrcAlpha` 口径一致 —— 未发现量纲/偏移问题。

## 方法论（本批次）

1. **"双出口"缺陷**：一条通知只在某条执行路径的尾部发出，而另一条路径根本不经过它。
   排查口径：对每个"通知/回调/清理"动作，列出它所在的函数被谁调用，再列出**不经过该函数的同类路径**。
   本轮 #1（EOF）就是这样漏了整整九轮 —— 无音轨文件在仓库里一直有测试素材（`v_only.avi`），
   但从未有人播到结尾。
2. **写死的格式/常量**：`NV12` 在 8bit 世界上永远正确，一旦引入 10bit 就变成"每帧失败"。
   排查口径：凡是硬编码的像素格式/采样格式/字节宽度，都问"源变化时它还成立吗"。
3. **`-File` 与 `-Command` 的参数语义不同**：`-File` 原样传命令行、不分词；`-Command` 走 PowerShell 解析。
   脚本自己写了警告、调用方仍踩坑 —— 说明"注释提醒"不是防线，得在 CI 里真跑一次。
4. **脚本假绿的三种形态**：路径写死（换机即空转）、失败不算数（构建失败记 SKIP）、
   前置条件为零仍报成功（`BUILT==0`）。三者叠加时，输出"ALL PASS（0 个目标）"却 exit 0。

---

## 批次 2 已修（8 条 P2）

| # | 问题 | 修复 |
|---|---|---|
| 14 | **弹幕到末尾后回退 seek 永不重扫**：`while` 回退被 `dmIdx_ < list.size()` 挡住，播过最后一条后 `dmIdx_ == size`，再往回拖整片无弹幕（状态栏仍显示"已加载 N 条"） | 去掉外层 `if`，`while` 的判据本身足够（回退到 `list[dmIdx_-1].t <= pos` 为止） |
| 15 | **全局热键注册失败不回滚**：同 id 必须先注销再注册，原实现注销后失败直接 return → 旧热键静默失效，而设置页仍显示旧键 | 保存 `oldKey`，`RegisterHotKey` 失败时重新注册旧键并返回"已保留原快捷键" |
| 16 | **跨片状态残留（A-B 循环 / 片段起止点）**：内核 `close()` 会重置自己那份，桥接侧不重置 → 换片后 Ctrl+L 第一次按走"清除"分支、Ctrl+E 拿旧片时间戳截新片（导出成功、内容错） | `open()` 里与 `chapter_marks_.clear()` 同处重置，并 `setLoopAB(-1,-1)` + 发 `loopChanged/clipChanged` |
| 17 | **悬停缩略图被 `playlist.length > 0` 挡住**：双击/拖入/Ctrl+O 单开文件时列表为空 → 缩略图永远不出现（`requestPreview` 只需要路径与时间） | 删掉该条件 |
| 18 | **播放列表"时长·分辨率"列不刷新**：`mediaInfoCached()` 是 Q_INVOKABLE 无 NOTIFY，绑定建好后不重算；C++ 侧早就为此加了 `playlistModelVersion`，QML 零引用 | 绑定里读一次 `controller.playlistModelVersion` |
| 19 | **`importSettings` 只发 `settingsChanged`**：`loadState` 直接写成员、绕过 setter → 主题/语言/弹幕/音频/字幕样式"存了但不生效"，提示却写"已导入并应用" | 补发 `themeChanged/langChanged/danmakuSettingsChanged/audioSettingsChanged/subtitleChanged`，并显式重下发 `setScale/setBilingual` |
| 20 | **双语字幕样式不在启动时灌入**：构造函数只设了 `setScale`，`subBilingualGap_/subSecondColor_` 的持久化值进不了 libass（`assHeader` 不生成 `Sub2` 样式） | 构造函数补 `setBilingual(...)`；播放中改仍要重载字幕（挂账） |
| 21 | **静音窗口计量失真**：`switching_` 在开新设备前就置位（旧设备立刻静音），而计时从"新设备开好"才开始 → 系统性少算整段开新设备时间（73~286ms），200ms 验收口径永远看起来达标 | 把 `switching_` 推迟到"停旧设备"前一刻，计时同刻起算。**旧设备在开新设备期间持续出声**，缓冲减少量应与开新耗时吻合（见下） |

### 批次 2 实测

| 切换 | 静音窗口 | 总耗时（开新/关旧） | 缓冲变化 | underruns |
|---|---|---|---|---|
| 默认 → 耳机 | **39.4 ms** | 316.8（277.4 / 39.4） | 1.28s → 1.00s（−0.28s） | 0 → 0 |
| 默认 → ToDesk 虚拟声卡 | **68.1 ms** | 120.9（52.8 / 68.1） | 1.28s → 1.23s（−0.05s） | 0 → 0 |

缓冲减少量与"开新设备"耗时吻合（277ms ↔ −0.28s、53ms ↔ −0.05s）——这正是"旧设备在
开新设备期间仍在正常出声"的直接证据（改造前 `switching_` 一置位就不再消费，缓冲不会减少）。

### 批次 2 未实测（需 GUI / 素材）

- 弹幕回退、缩略图、播放列表时长列、收藏星标、章节/EQ/统计刷新：都要 GUI 交互，本轮以
  读码 + 绑定链闭环确认，未做界面级回归。
- 全局热键回滚：需要一个"已被其他程序占用"的组合，未构造。
- 双语字幕样式的生效仍受限于"已装载 track 不会重解析样式"（挂账），启动灌入只解决重启后生效。

---

## 批次 3（R92，2026-12-18）：内核 8 条挂账清偿

批次 1/2 之后，内核表还压着 8 条"自动化覆盖不到"的问题。本轮逐条处理，并把能固化的
部分做成回归网（`wp-timeline-tests`），不再靠人眼。

| # | 问题 | 修复 | 验证 |
|---|---|---|---|
| K1 | 解码器从不 drain，片尾丢重排缓存帧 | `video_loop` 增加 `draining`：收到 EOF 哨兵后 `send_packet(vcodec_, nullptr)` 进入冲刷态，继续 `receive_frame` 上屏；drain 帧跳过节拍等待、落后丢帧、A-B 回跳，也不提前拽 `position` | 变异：注释掉 `send_packet(nullptr)` → 134 帧/末帧 5.32；恢复 → 150 帧/末帧 5.96 |
| K2 | 未归一化 `start_time`，`.ts` 全链路偏移 | `open()` 记录 `start_time_sec_`，视频/音频/内挂字幕 PTS 与章节秒全部减去；`close()` 归零。**关键**：`avformat_seek_file(-1)` 用 0 基时间轴，seek/回卷**不能**再补起点 | 素材 `start_time=1.44`、时长 6.0、首帧 pts≈0、seek(4.0) 落 3.52（GOP 内）；详见 PITFALLS §19 |
| K3 | seek 打不断阻塞读包（最长 15s） | 新增 `io_wake_`：`seek()` 置请求后置唤醒，`io_interrupt()` 返回 `io_abort_ || io_wake_`；读包循环遇 `AVERROR_EXIT` 且 `io_wake_` 已置位时当作"自己人要 seek"，回循环头消费请求，不记 `io_error_` | 代码路径审阅；本机无稳定网络阻塞场景，未端到端实测 |
| K4 | `loop_a_/loop_b_` 跨线程裸读 | 改 `std::atomic<double>`；`maybeLoopBack()` 各取一次快照再比较，避免 a/b 跨世代 | 编译 + 9 套单测 |
| K5 | 状态字段非原子 | `is_open_/width_/height_/fps_/duration_sec_` 原子化；`close()` 分开 store，getter/printf 显式 `.load()` | 编译 + 9 套单测 |
| K6 | EOF 通知与"EOF 后 seek 重开"世代竞态 | `generation_` 每次 `open()` 递增；桥接层在解码线程取 `gen` 随队列回调携带，GUI 执行前比对，过期则丢弃（打印"过期通知（世代 …）"） | 逻辑推演 + 编译；未构造 GUI 级竞态复现 |
| K7 | 黑帧预扫进程不随换片终止 | 新增 `stopBlackScan()`：先清 `blackScanPath_`，再 `disconnect(this)`、`kill()`、`waitForFinished(1000)`、`deleteLater()`；`open()` 与 `startBlackScan()` 入口都调用；尾窗口进程也记入 `blackProc_`，`finished` 里清空 | 代码路径 + 编译；GUI 连按 PgDown 未做进程计数实测 |
| K8 | 音频主时钟未扣设备在途延迟（~46ms 超前） | `clock()` 在播放时减去"一个 SDL 回调块"（`kSdlLatencySamples=2048` / 设备率 × 倍速）；暂停不扣；`setSpeed` 换基准时把该项一起换算，避免切速瞬间跳 46ms；`paused_` 同步原子化 | 9 套单测（时钟用例均在暂停态写入，口径不变）；绝对值未环录校准 |

### 新增回归网 `wp-timeline-tests`（9 项）

- 素材 `third_party/testmedia/t_ts_offset.ts`：6s / 25fps / 320x240 / MPEG-4 Part 2 / `-bf 2` / `-g 25` / MPEG-TS，
  `start_time=1.44s`，约 679KB。选择 B 帧素材是必须的——无 B 帧时去掉 drain 仍能出 149 帧，测试区分不出修复。
- 断言：素材起点≈1.44、open 成功、duration≈6.0、初始 position=0、width=320、首帧 pts≈0、
  帧数≥145、末帧 pts>5.7、seek(4.0) 落在 3.52±GOP。
- 测试套件 8 → 9；`ci-check.ps1` / `package.ps1` / `run_tests.sh` / README / PACKAGING 五处清单同步。

### 验证

- `ci-check.ps1 -Fast`：台账 0 偏差 → 编译 0 错误 → 9 套单测全绿，exit 0。
- `package.ps1 -SkipBuild -NoZip`：9 套单测通过，便携包校验通过（241.9MB）。
- 变异验证：K1 的修复被注释后，同一素材帧数从 150 掉到 134、末帧从 5.96 退到 5.32，测试两项转红。

### 本批次未能实测（如实记录）

- **K3 seek 打断**：需要"`av_read_frame` 长时间阻塞"的网络源；本机无稳定复现条件，只做了读码确认。
- **K8 在途延迟**：46ms 是按 2048 帧回调块算出的模型值，未做扬声器→麦克风环录；若实测仍偏，
  需要把设备本身的额外缓冲（WASAPI 共享模式约 10ms 级）计入。
- **K2 字幕/章节**：只用 PTS 断言验证了视频轨；内挂字幕与章节依赖带字幕的真实 `.ts`，未单独构造。

---

## 批次 4（R93，2026-12-18）：桥接 5 条 + UI 3 条清偿

### 桥接

| # | 问题 | 修复 | 验证 |
|---|---|---|---|
| B1 | 外挂 `.ass` 挡不住内挂流 → 叠字；换轨 `clear()` 连坐外挂 track | 新增 `extSubActive_`（按实际装载结果置位，`.ass`/srt 都算），`feedInternalSubToAss` 与 `appendEvent` 双重门禁：非 Stream track 不允许写事件 | 代码路径 + 编译；需带内挂+外挂 `.ass` 的片源做画面验收 |
| B2 | 播放中改双语间距/颜色不生效 | `AssRenderer` 记录 `Source`（ASS 原文/srt 条目/流式事件）；`setBilingual` 对 Srt/Stream 立即 `rebuildForStyle()`，ASS 原文不重建（自带样式） | 编译 + 现有 `wp-ass-tests`；视觉待 GUI |
| B3 | 暂停时拖画面调节无效 | `VideoRhiRenderer` 新增 `uniformDirty_`；`synchronize` 比较 4 个调节值，`render` 把 uniform 更新从 `!framesUploaded_` 里拆出来，暂停无新帧也重传 48B | 编译；需 GPU 拖动实测 |
| B4 | 解码线程 emit 信号驱动 QML 几何 | **复核不成立**：Qt 跨线程信号自动排队，QML 绑定在 GUI 线程求值；`renderMode()/subtitleGpuActive()` getter 均读 atomic；未发现直接改 `QQuickItem` 几何的路径 | 读码复核，转入长跑观察项 |
| B5 | `DanmakuClient` 哈希任务退出期 UAF；`MediaLibrary` 损坏 JSON 静默空库 | 析构置 `shuttingDown_` 并等 `tasks_` 归零（RAII 收尾，提前 return 也减计数）；`library.json` 解析失败/顶层非对象数组 → 改名 `.corrupt` 备份后再按空库启动 | 编译 + 代码路径；损坏文件恢复未做真实样本实测 |

### UI / 构建

| # | 问题 | 修复 | 验证 |
|---|---|---|---|
| U1 | 章节菜单空、统计不刷新、EQ 滑杆不动 | 章节复用 `chapterCount`（NOTIFY=tracksChanged）建立依赖；新增 `statsVersion`/`eqVersion` 属性与 `statsChanged/eqChanged`，在打开、心跳、改预设、改增益处递增；QML 绑定先读版本号 | QML 语法 `qmllint` 0 error；编译；交互待 GUI |
| U2 | 设置页键位标签改键后不刷新 | 该列表绑定补读 `controller.hotkeyVersion`（与 F1 卡、全局热键同口径） | 同上 |
| U3 | 收藏星标不变化；`package.ps1 -Version` 不可达；测试抄实现且无 CI 入口 | 新增 `favoritesVersion` 并在每次 toggle/导入设置后递增；`Get-AppVersion` 改为显式 `-Version` 最优先；DLL 匹配/iss 预处理/版本解析抽到 `scripts/lib/package-lib.ps1`，测试 dot-source 真实实现，并接入 `ci-check` check 阶段 | `package.ps1 -CheckOnly -Version 1.8.0` 输出 1.8.0；`package_checks` 11 项全绿；ci-check 已跑该测试 |

### 验证

- `ci-check.ps1 -Fast`：台账 + package 纯逻辑 11 项 + 编译 + 9 套单测全绿。
- `package.ps1 -CheckOnly` / `-CheckOnly -Version 1.8.0`：版本解析分别输出 1.7.2 / 1.8.0。
- `qmllint app\qml\Main.qml`：0 个语法错误。

### 本批次未能实测

- B1/B2 的最终效果要看画面：需要同时带内挂字幕与外挂 `.ass` 的片源，以及播放中拖双语间距/颜色。
- B3 需要 GPU 环境实际拖亮度/对比度/饱和度/色温滑杆。
- U1 的章节/统计/EQ 需要 GUI 交互逐项确认。
- B5 的损坏 JSON 备份路径未用真实损坏文件跑一遍（只覆盖了代码分支与编译）。

