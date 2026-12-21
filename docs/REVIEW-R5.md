# 第五轮 Code Review（2026-10-05，1.7.1 → 1.7.2）

三批并行深读（内核 9 文件 / 桥接 8 文件 / QML+构建），合计 **30 条 = 13 P1 + 17 P2**
（条数按下方表格行计：当轮修 17 条，13 条进挂账）。
本轮主轴：前四轮聚焦"绿灯路径"，本轮专攻**失败路径与时钟一致性**。

## 已修复（本轮 commit）

### 内核（src/core）
| # | 级别 | 问题 | 修复 |
|---|---|---|---|
| 1 | P1 | video_loop 时钟等待一次睡满 diff，不可中断（seek/切速的秒级 diff = 画面冻结的公共放大器） | 分片等待：每 ≤20ms 重读时钟，被改写立即收敛 |
| 2 | P1 | avcodec_receive_frame 瞬时错误 `goto done` 杀视频线程 → demux 永久阻塞满队列 → 整管线假死 | 丢帧续播（ffplay 同款），计入 video_dropped |
| 3 | P1 | 系统无音频端点（RDP 禁音频/服务停止）→ 整个文件打不开 | 降级无声播放（与 build_swr 失败同款范式） |
| 4 | P1 | setSpeed 用新速度解释旧速产出的存量缓冲 → 时钟瞬跳 ±5s（1x→2x 冻结 / 2x→1x 爆丢帧） | 持锁重锚定 last_end_pts_，播放头连续 |
| 5 | P1 | do_seek 首次 clear 唤醒背压旧写 → 时钟基准被覆写回旧 pts → 前跳后画面冻结数十秒 | 定位成功后二次 clear + 分片等待兜底 |
| 6 | P2 | demux 包分布统计计数器声明在循环内，日志永不打印（死诊断） | 计数器提到 demux_loop 开头 |

### 桥接（src/bridge）
| # | 级别 | 问题 | 修复 |
|---|---|---|---|
| 7 | P1 | 换片后新匹配失败时旧片弹幕从 t=0 整轴重放到新片 | matchAndFetch 世代号自增时同步 clear + 发 danmakuReady(0) |
| 8 | P1 | QProcess FailedToStart 不发 finished → MediaLibrary 状态机永久卡死（scanning_ 常真） | 接 errorOccurred，FailedToStart 按条目失败推进 |
| 9 | P1 | 改键时修饰键 KeyPress 先到并清掉捕获态 → 任何 Ctrl/Alt/Shift 组合绑不上 | 修饰键 return false 且不清捕获态 |
| 10 | P2 | EOF 后拖回重开漏 clearInternalSubs → 同句字幕 GPU 路径画两遍 | 补调 clearInternalSubs（与 reopenAt 对齐） |
| 11 | P2 | 单开列表外文件后 current_ 陈旧 → EOF 连播旧列表"下一集" | open() 时不在列表则 current_=-1（不变式：current_ 即正在播） |

### UI / 构建
| # | 级别 | 问题 | 修复 |
|---|---|---|---|
| 12 | P1 | keysBlocked 漏播放列表抽屉 → 过滤/字幕搜索框被空格/S/F/M/方向键吞输入 | 补 playlistDrawer.opened |
| 13 | P1 | libraryDir 从未声明（R15 遗留）→ 空库引导永不显示、每次开抽屉扫进程 CWD 并清掉 lastDir | 全部改读 library.lastDir |
| 14 | P1 | 媒体库选目录 URL 未 percent 解码 → 含空格/中文路径静默扫不到 | decodeURIComponent 剥 file:/// |
| 15 | P1 | 资源管理器多选打开只播第 1 个，startupFiles 从未被 QML 消费 | onCompleted 补 addToPlaylist(rest) |
| 16 | P1 | package.ps1 -Installer 写临时 .iss 到 %TEMP%，Inno 相对路径按脚本目录解析 → 必然编译失败 | DistDir 写绝对路径 |
| 17 | P2 | ISCC 失败只打红字不改退出码（CI 里"缺安装包"是绿的） | throw（与 cmake 失败同口径） |

## 验证
- 构建/QML 编译全绿；wp-core-tests 4/4、wp-srt-tests ALL、wp-packet-tests ALL
- 压力回归：stress 100 次提交 → 98 次真实 seek，零断言零崩溃；demux 统计日志复活

## 挂账（13 条 P2，按价值排序）

> **状态以 [OPEN-ITEMS](OPEN-ITEMS.md) 为准。** 下面保留 2026-10-05 的原始描述，只在每条前面
> 标注去向（2026-12-21 对齐）：已关闭 5 条、已修·待实测 1 条、部分 3 条、未动 4 条。

1. **[已修·待实测 → O-29]** `AudioOutput::clock` 未扣设备在途延迟（~40-50ms 恒定超前，
   恰在 BT.1359 阈值边缘）。R90 实测结论（探针按 1s 采样，非推断）：**SDL 2.30.10 的
   `SDL_GetQueuedAudioSize(dev)` 在 WASAPI 与 dummy 两个后端都恒返回 0** → "把 SDL 在途量减掉"是个**空操作**。
   在途量实际在 WASAPI 设备渲染缓冲里，量级由设备周期决定
   （`kSdlLatencySamples = 2048` 样本，44100Hz 下 = **46.4ms**，与估计吻合）。
   R92 起按一个回调块建模扣减；精确校准需**环录**（放脉冲 + 录系统输出比对时戳），
   且用户可感知的偏差是 `L（音频在途）− V（视频呈现管线延迟）`，V 同样测不到。
   详见 [PITFALLS](PITFALLS.md) §15.3。
2. **[已关闭 → R90]** `switchDevice` 失败路径污染 `device_name_` / `bps_` 等无锁写。
   原实现先写 `device_name_` 再做规格校验，失败后留下"名字指向新设备、句柄指向旧设备"
   的矛盾状态（UI 说谎 / 重试同一设备被"同名即已在该设备"判成成功=静默空操作 /
   热插拔按错名字查列表）。且 `bps_/dev_/device_rate_` 由主线程无锁写、而
   `clock()/write()` 都持锁读。
   修法：拆成 `openDeviceRaw`（只打开+校验，不碰成员）与 `commitDeviceLocked`
   （校验通过后与缓冲处理同一临界区提交）；规格校验抽成纯函数 `checkDeviceSpec()`。
   覆盖：`wp-audio-tests` 16 条（校验逻辑）+ `wp-core-tests` 6 条（失败不改变状态
   的不变量，走"不存在的设备名"这条可复现失败路径）；**5/5 变异变红**。
3. **[已关闭 → R92 K4]** `loop_a_/loop_b_` 裸 double（已改 `atomic<double>`，对齐 `audio_delay_`）
4. **[已关闭 → R92 K6]** EOF 回调排队 onEof 与"EOF 后 seek 重开"竞态（世代号随 `open()` 递增）
5. **[已关闭 → R93 B5]** DanmakuClient 哈希任务捕获 this 的退出期 UAF（析构等任务计数归零）
6. **[已关闭 → R92 K7]** 黑帧预扫进程不随换片终止（`stopBlackScan()` 断连接 + kill + 回收）
7. **[未动 → O-01]** globalHotkeys_ 未持久化（注释承诺与实现脱节）
8. **[未动 → O-02]** setHotkey 冲突检测不含固定序列（Ctrl+L/B/P、F1/F4、Alt+方向）
9. **[部分 → O-10]** ClipExporter：IO 错误/seek 失败静默降级仍报成功；GUI 线程同步导出
   （IO 部分此前已由第四轮批次 1 修掉；seek 失败与 GUI 线程两点仍在）
10. **[部分 → O-11]** AudioTempo init 对 tempo≤0 无防御（公开 API 输入域，第六轮 #3 已修）；
    channel_layout 描述截断（未动）
11. **[未动 → O-03]** writeJson 的 remove+rename 窗口（MoveFileExW 真原子）
12. **[未动 → O-04]** CMake：wp-packet-tests 未包进 HAVE_FFMPEG 条件；windeployqt 硬编码 --release
13. **[未动 / 待复现 → O-05 / O-42]** QML：重复 id ma（第八轮 #22 已修）；性能面板死 Timer
    （第八轮 #23 已修）；抽屉双标题（对齐时未能定位）；开始菜单双快捷方式

## 方法论（本轮新教训）
- **统计恶化先确认"是否还在播"**（R16 空转假象的推广）：红灯路径（FailedToStart/匹配失败/seek 失败）是四轮 review 的系统性盲区
- **时钟类 bug 三要素**：生产者（write 基准）、解释者（speed 换算）、消费者（video 等待）必须有一致性协议——本轮 4 个 P1 里有 3 个在这条链上
