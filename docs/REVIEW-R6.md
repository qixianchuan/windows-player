# 第六轮 Code Review（2026-10-16，1.7.2 → R6）

三批并行深读（内核 9 文件 / 桥接 8 文件 / QML+构建），子代理报告经人工逐条读码核实后，
合计确认 **8 项新问题**（5 P1 + 3 P2）并已全部修复。
本轮主轴：前五轮聚焦"失败路径与时钟一致性"，本轮专攻**资源生命周期与"跨片/跨会话"
状态残留**，并把前五轮因**无 GPU / dummy 音频**而结构性覆盖不到的**硬解下载路径**
与**打包分发链**补上。

## 已修复（本轮）

### 内核（src/core）
| # | 级别 | 问题 | 修复 |
|---|---|---|---|
| 1 | P1 | D3D11VA 下载目标 `hw_sw_frame_` 只 `av_frame_alloc` 了结构体，从未 `av_frame_get_buffer` / 设尺寸 → `av_hwframe_transfer_data` 契约要求 dst 已按格式分配且尺寸与 src 相等（`hwcontext.h:394`），不满足则传输失败 → **硬解帧每帧丢弃 → 硬解路径画面黑**。前五轮无 GPU 环境结构性盲区，从未触达 | 惰性按 `NV12 / 帧尺寸` 分配，分辨率变化时重分配（与 `hw_yuv_frame_` 同口径） |
| 2 | P1 | `loudnorm_` / `eqPreset_` 是持久化成员、跨片不重置；`open()` 仅在 `pending_speed_ != 1.0f` 时 `apply_tempo` 建图，而前片的 `ln_req_` / `eq_req_` 一次性标志已被音频线程消费 → **1x 开新片时 loudnorm / 均衡器静默失效**（用户开着却无效果） | `open()` 建图条件加 `\|\| loudnorm_\|\| eqPreset_ != 0`（`apply_tempo` 对 1x+滤镜 建 atempo=1.0 占位图，见 R46） |
| 3 | P2 | `AudioTempo::init` 对 `tempo <= 0` 无防御 → `tempo_chain` 的 `while(s<0.5){s*=2}` 在 `tempo=0`（0×2=0）或 `<0`（负数翻倍仍负）时**死循环**（卡死音频线程） | 入口拒绝 `tempo <= 0`；新增 `wp-tempo-tests` 2 条断言 |

### 桥接（src/bridge）
| # | 级别 | 问题 | 修复 |
|---|---|---|---|
| 4 | P1 | 关闭字幕后 `updateSubtitle` 的 `!subEnabled_ && subtitleText_.isEmpty()` 早 return，跳过了 `updateAssSubtitle` 里的 `suppress()` → **GPU(libass) 层的上一帧字幕无人擦除，冻在画面上直到换片** | 早 return 条件加 `&& !subtitleGpuActive_` |
| 5 | P2 | `onGlobalHotkey` "next" 在 `current_ == -1`（单开列表外文件）时 `(-1+1)%n==0` → **静默跳到列表第 0 项、丢弃当前单开的文件** | 加 `current_ >= 0` 守卫 |
| 6 | P2 | 设置页点"改"进入捕获态后直接关窗（未按键）会把捕获态留在 `captureAction_`；关窗后 `keysBlocked` 变假 → **下一次视频键被误当成改键静默生效** | 新增 `cancelHotkeyCapture()`，`settingsDialog.onClosed` 调它清捕获态 |

### UI / 构建
| # | 级别 | 问题 | 修复 |
|---|---|---|---|
| 7 | P1 | `package.ps1` FFmpeg DLL 完整性检查的内层 `$av \| Where-Object` 把 `$_` 重绑成 FileInfo → `"$_*"` 变成"该 DLL 自己的全路径+"，永远比不中 → **每个前缀都被判缺失 → 健康包也 `exit 2`（打包门禁红灯）** | 外层先把前缀取到 `$p` 再在内层用 |
| 8 | P1 | `installer.iss` 的 `OutputDir=..\dist` 是相对路径 + 临时 `.iss` 在 `%TEMP%` → Inno 按脚本所在目录解析 → **setup.exe 落到 `%TEMP%\..\dist` 而非仓库 dist**；`Test-Path` 失败又静默跳过 → 绿退但安装包缺失（R5 修了 `DistDir` 漏了 `OutputDir`） | 预处理加一条 `OutputDir` 绝对化替换 |

## 验证
- **构建**：`player-app` 全绿（仅 2 条既有环境警告：translations / VCINSTALLDIR，与本轮无关）
- **单测**：6 套既有 `wp-*-tests` 全绿 + 新增 `wp-tempo-tests`（2 条）全绿
- **脚本**：新增 `scripts/tests/package_checks.tests.ps1`（5 条）：FFmpeg 命名匹配 + `OutputDir` 绝对化，全绿
- ⚠️ **#1（硬解下载）与 #2（loudnorm/EQ 1x）需 GPU / 真实音频设备做端到端确认**；CI 与 soak
  用 dummy 音频且无 GPU，结构性覆盖不到这两条（这正是它们漏过前五轮的原因）。本轮以**读码 +
  FFmpeg 契约**确认缺陷成立，但硬件端到端验证留待有 GPU / 音频的机器。

## 未修挂账（按价值排序）

> 本轮只动了上面 8 项；以下为"确认仍开"的 R5 挂账 + 本轮新发现但本轮不修的低优先级 / 需实测项。

### 仍开的 R5 挂账
1. **[仍挂] `AudioOutput::clock` 未扣设备在途延迟**（~46ms 恒定超前，BT.1359 阈值边缘）——精确校准需环录，本机无法自动完成（见 PITFALLS §15.3）。
2. **[仍挂] `loop_a_` / `loop_b_` 裸 double**（应 `atomic<double>`，对齐 `audio_delay_`）——跨线程数据竞争，TSan 级。
3. **[仍挂 / 需实测] EOF 回调排队 `onEof` 与"EOF 后 seek 重开"竞态**——内核侧确认无代次防护，行为取决于桥接侧 `onEof` 处理（本轮未追到底）。
4. **[仍挂] `DanmakuClient` 哈希任务捕获 `this` 的退出期 UAF**（`QThreadPool` 无 `waitForDone`）。
5. **[仍挂] 黑帧预扫进程不随换片终止**（连按 PgDown 堆积全量解码进程）。
6. **[仍挂] `globalHotkeys_` 未持久化**（且启动不重注册 `RegisterHotKey`）。
7. **[仍挂] `setHotkey` 冲突检测不含固定序列**（Ctrl+L/B/P、F1/F4、Alt+方向）。
8. **[仍挂] `ClipExporter`：IO / seek 失败静默降级仍报成功；GUI 线程同步导出**（内核半 + 桥接半都在）。
9. **[仍挂] `writeJson` remove+rename 窗口**（应 `MoveFileExW` 真原子；同模式见 `writeBookmarks` / `MediaLibrary::save`）。
10. **[仍挂] CMake：`wp-packet-tests`（及本轮新增的 `wp-tempo-tests`）未包进 `HAVE_FFMPEG` 条件；`windeployqt` 硬编码 `--release`**——无 FFmpeg 环境配置期会失败。
11. **[仍挂 / 已定位根因] 开始菜单双快捷方式**——根因：`installer.iss` 的开始菜单快捷方式未写 `AppUserModel.ID`，首次启动 `ensureShortcut()` 判 AppID 不符 → 删建一次。修法：给安装器快捷方式写 AppID。
12. **[部分清偿] QML：重复 `id: ma`、性能面板死 `Timer`（`perfText.text = perfText.text` 自赋值）已由 R8 P3 清掉；『播放列表抽屉双标题』无修复记录，仍挂**。

### 本轮新发现（本轮未修，低优先级 / 需实测）
- **[P2 · 内核 · 需 TSan] `is_open_` / `width_` / `height_` / `duration_sec_` / `fps_` 非原子**，GUI 线程读、解码线程写（流内分辨率变化时）——形式数据竞争，x86 实际良性，TSan 才会报。
- **[P3 · 桥接 · 需恶意输入] `subSecondColorAss()` 对持久化色值裸 `std::stoi`**：`settings.json` / 导入的 `#GG0000` 非十六进制会抛 `std::invalid_argument`（未捕获 → abort）。正常色选器不产生，触发面 = 手改 / 导入坏 settings。
- **[P2 · 构建 · 需实测] 单实例转发按 Qt 窗口类"族"匹配**（`Qt<digits>QWindowIcon` 是任何带图标的 Qt 窗口的类名后缀）→ 可能转发到**另一个 Qt 应用**并静默丢文件；另有"首实例窗口尚未创建时二实例放弃转发"的启动竞态。修法：转发前校验候选窗口的 `AppUserModel.ID == kAppId`。
- **[需实测] `MediaLibrary` 对 ffmpeg 外部崩溃（`crashed` 不发 `finished`）的状态机假设**——若 Qt 6.8 确实在 `crashed` 后不发 `finished`，pump 会卡死；与 R5 已测模型相矛盾，留待用故意崩溃的 ffmpeg 做一次 soak 定论。

### 子代理误报（本轮核实后剔除 / 校正）
- `package.ps1:580` 在 UI+构建批报告里被先判"误报"、再改判"真 bug"——人工核实为**真 bug**（已修复 #7），以读码 + 契约为准。
- 内核批对 `hw_sw_frame_` 的症状描述（"硬解必黑屏"）在**无 GPU 的开发 / CI 环境不可复现**，但其**代码缺陷成立**（契约违例确凿），按"需 GPU 实测"挂到验证项，未当作已验证。

## 方法论（本轮新教训）
- **无 GPU / dummy 音频是结构性盲区**：前五轮所有"已修复 / 已验证"都跑在 dummy 音频 + 无 GPU
  上，**硬解下载路径**（#1）与**设备在途延迟**（挂账 #1）这类只有真硬件才触发的缺陷，自动化
  永远覆盖不到——本轮把它们显式标成"需 GPU / 音频实测"，而不是默认"已验证"。
- **"一次性标志 + 持久化成员"跨片残留**（#2）：`ln_req_ / eq_req_`（一次性）与
  `loudnorm_ / eqPreset_`（持久化）生命周期错配，是"前一片的状态悄悄决定后一片行为"的根因。
  凡是 `open()` 里靠一次性标志驱动、但状态源是持久化成员的逻辑，都该在 `open()` 里按持久化
  状态重新驱动，而不是依赖被消费过的标志。
- **PowerShell 嵌套 pipeline 的 `$_` 重绑**（#7）：`$x | Where-Object { ... $y | Where-Object { $_ ... } }`
  里内层 `$_` 是内层管道的对象，不是外层那个——凡是内层还要用外层 `$_` 的，先在外层 `$_`
  落到一个具名变量。
- **Inno 相对路径按"脚本所在目录"解析**（#8）：R5 修了 `DistDir` 却漏了 `OutputDir`，同一脚本里
  两处相对路径是同一类坑；预处理替换时要把脚本里**所有**会被 Inno 当路径解析的字段都绝对化，
  不能只修被报出来的那一处。
- **新建 `.ps1` 必须 UTF-8 with BOM**（本轮亲踩）：无 BOM 的 `.ps1` 被 PS5.1 按 936 解析，
  中文 / `→` 的字节会吃掉行尾换行 → 报"字符串缺少终止符"。与 C++ 的 `/utf-8` 是同一个坑的
  两副面孔（PITFALLS §3）。
