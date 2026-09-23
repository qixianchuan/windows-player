# 用户手册（windows-player 1.0.0）

> 这份文档讲"怎么用"。想改代码、排查崩溃、跑验证请看
> [DEBUGGING.md](DEBUGGING.md)（调试与验证手册）、[PITFALLS.md](PITFALLS.md)（踩坑集）、
> [ARCHITECTURE.md](ARCHITECTURE.md)（分层与线程模型）、[PLAN.md](PLAN.md)（迭代规划与每轮验收）。

## 1. 功能一览

| 分类 | 能力 |
|---|---|
| 播放 | 本地文件（命令行 / 拖拽 / `Ctrl+O`）、**整目录入列**、网络流（http/https/**m3u8**，`Ctrl+U`）、播放列表连播与循环、最近播放、**续播位置记忆** |
| 画面 | GPU YUV 渲染（`VideoRhiItem`，shader 转 RGB）、**D3D11VA 硬解**（设置页可关，失败自动回退软解）、逐帧前进/后退、控制栏自动隐藏、全屏 |
| 声音 | SDL2 输出、软件音量 + 静音、**倍速 0.25~4.0**（atempo 变速不变调；无音轨文件由视频定时跟随）、内挂音轨切换 |
| 字幕 | 内挂多轨切换、外挂 **SRT**（拖入窗口）、字号 / 延迟 / 垂直位置可调、一键开关 |
| 弹幕 | 弹弹play API 匹配（按文件前 16MB hash）、时间轴叠加渲染、可开关 |
| 列表与库 | 播放列表抽屉（点击切集）、媒体库（选目录扫描 + 缩略图网格 + 点击续播） |
| 桌面集成 | 单实例（第二次启动把文件转发给已开窗口）、任务栏缩略图按钮（上一集/暂停/下一集）、JumpList 最近播放、安装包温和文件关联 |
| 工具 | 性能面板（`F3`）、截图（`S`）、设置页（`Ctrl+,`）、启动时更新检查 |

## 2. 快速开始

三种打开方式：

```powershell
# 1) 命令行带路径（也支持网络流 URL）
build\Release\player-app.exe "D:\video\某片.mkv"

# 2) 直接把文件/文件夹拖进窗口（拖文件夹=整目录入列并播第一集）
# 3) 窗口内 Ctrl+O 选文件、Ctrl+U 打开网络流

# 便携包（dist\windows-player-1.0.0-portable\）双击 player-app.exe 即可，无需装 Qt
```

几个"东西放哪了"：

| 内容 | 位置 |
|---|---|
| 截图 | `%USERPROFILE%\Pictures\windows-player\wp_<时间戳>.png`（`PlayerController.cpp:301`） |
| 设置 / 续播 / 媒体库 | `%APPDATA%\windows-player\player-app\{settings,resume,library}.json` |
| 缩略图缓存 | `%APPDATA%\windows-player\player-app\thumbs\` |

> 便携包与安装包自带 Qt / FFmpeg / SDL2 运行时，**开发环境跑 `build\Release\player-app.exe` 则需要 exe 旁已有那些 DLL**（`scripts\package.ps1` 会帮你部署一份）。

## 3. 快捷键（全量）

定义集中在 `app/qml/Main.qml:634-654`（QML `Shortcut`，窗口级生效）。

### 播放控制

| 按键 | 行为 |
|---|---|
| `Space` | 暂停 / 恢复 |
| `←` / `→` | 后退 / 前进 5 秒 |
| `Shift+←` / `Shift+→` | 后退 / 前进 30 秒 |
| `PgUp` / `PgDn` | 上一集 / 下一集（播放列表） |
| `.` | 逐帧**前进**一帧 |
| `,` | 逐帧**后退**一帧 |
| `[` / `]` | 倍速 −0.25 / +0.25（限幅 0.25~4.0） |
| `S` | 截图到"图片/windows-player" |

### 声音

| 按键 | 行为 |
|---|---|
| `↑` / `↓` | 音量 ±0.05 |
| `M` | 静音开关 |

### 画面与窗口

| 按键 | 行为 |
|---|---|
| `F` | 全屏切换（双击画面同样是全屏） |
| `Esc` | 退出全屏（仅在全屏时响应） |
| `F3` | 性能面板开关 |

### 文件与界面

| 按键 | 行为 |
|---|---|
| `Ctrl+O` | 选择视频文件 |
| `Ctrl+U` | 打开网络流（http / https / m3u8） |
| `Ctrl+,` | 打开设置 |

### 鼠标 / 手势（`Main.qml`）

- **滚轮**：调音量（`Main.qml:360-367`）
- **移动鼠标**：唤醒控制栏，静止数秒自动隐藏（`Main.qml:350-357,389`）
- **拖动进度条**：seek（拖动中不被播放进度覆盖，松手跳转）
- **拖入**：视频文件、**文件夹**（整目录入列）、`.srt` 字幕（`Main.qml:106-132`）
- **任务栏缩略图按钮**：上一集 / 暂停 / 下一集（`main.cpp:142-156`）

## 4. 设置项与数据落盘

设置页（`Ctrl+,`，`Main.qml:719-849`）分四组。落盘文件由 `PlayerController.cpp:17-38` 统一管理，写在 `%APPDATA%\windows-player\player-app\`，**退出时整体写盘**（`main.cpp:672`），少数项即时生效。

| 设置 | 默认 | 落盘字段 | 生效时机 |
|---|---|---|---|
| 启动时检查更新 | 开 | `update.json:checkEnabled` | 即时 |
| 硬件加速解码（D3D11VA） | 开 | `settings.json:hwDecode` | **换片后生效** |
| 播放列表循环 | 关 | `settings.json:loopPlaylist` | 即时 |
| 字幕字号 | 1.0（0.5~3.0） | `settings.json:subScale` | 即时 |
| 字幕延迟 | 0（−5~+5s） | 会话内（不落盘） | 即时 |
| 字幕垂直位置 | 0（滑块 −200~200） | `settings.json:subOffsetY` | 即时 |
| 弹弹play AppId / AppSecret | 空 | `settings.json:dmAppId` / `dmSecret` | 保存后打开视频即用 |
| 音量 / 倍速 / 窗口尺寸 | 1.0 / 1.0 / 默认 | `settings.json:volume,speed,width,height` | 退出记忆 |
| 最近播放（上限 10 条） | 空 | `settings.json:recent` | 每次打开即记 |
| 续播位置 | 空 | `resume.json`（过短或片尾 5s 内不记） | 换片/退出时落 |
| 媒体库条目 / 上次目录 | 空 | `library.json` | 扫描/退出时落 |

> 弹幕 baseUrl 默认 `https://api.dandanplay.net`，**可改成自建/本地 mock**（`DanmakuClient.h:54`），R19 验收就是用本地 mock server 跑的。

## 5. 各功能使用要点

### 5.1 播放列表

- `导入文件夹`：按**文件名排序**把目录内视频整目录入列（`Main.qml:877-891` + `PlayerController::lsDir`）
- `列表` 打开右侧抽屉：点击任意条目切集，当前集高亮
- 一集播完自动播下一集；列表播完时若开了"播放列表循环"则回到第一集（`PlayerController::onEof`）
- 支持的扩展名（扫描用）：`.mp4 .mkv .avi .mov .webm .flv .ts`

### 5.2 媒体库

- `媒体库` → `选目录` 扫描目录 → `生成缩略图…` 生成网格缩略图
- 点缩略图即续播该文件（进度来自 `resume.json`）
- 缩略图缓存在 `%APPDATA%\windows-player\player-app\thumbs\`

### 5.3 字幕

- **内挂字幕**：`字幕轨` 按钮列出文件内的字幕流，含"关闭"项；语言/编码信息在列表里显示。
  R25 起内挂字幕同样由 libass 渲染（与 `.ass` 同一条 GPU 叠加管线），
  所以字号/位置设置对内挂、外挂一样生效
- **外挂字幕**：把 **`.srt` / `.ass` / `.ssa` 拖进窗口**即可（`Main.qml:113-117`）；
  打开视频时也会自动找**同名**字幕，优先级 `.ass` → `.ssa` → `.srt`。
  注意外挂优先：同目录存在外挂字幕时，内挂字幕不参与渲染
- 控制栏上可直接调：`字幕✓/✗` 开关、`早0.5s`/`晚0.5s` 延迟、`A-`/`A+` 字号、`↑`/`↓` 垂直位置
- **特效字幕**（R25）：`.ass`/`.ssa` 由 libass 渲染，支持定位、卡拉OK、自定义样式等
  ASS 特性；`.srt` 也会走同一条渲染路径（转成 ASS 事件），因此两种格式的观感一致。
  渲染在 GPU 叠加层完成（视频第 4 张纹理），设置页的字号/位置对两者同时生效。
  > 注意：字号/位置滑块的量纲是"相对视频帧"，与视频分辨率无关；若把位置一路往下调，
  > 字幕会在画面底边被裁掉 —— 那是正常的边界裁剪，不是字幕丢失。

### 5.4 弹幕

1. 去弹弹play 开放平台申请 `AppId` / `AppSecret`
2. `Ctrl+,` → "弹弹play（弹幕匹配）" 填入并保存
3. 之后打开视频会自动按文件 hash 匹配弹幕（未配置凭证则不发请求）

### 5.5 网络流

`Ctrl+U` 输入 `http(s)://` 直链或 `.m3u8`。走 FFmpeg avformat，行为与本地文件一致（seek / 倍速 / 连播都可用）。

### 5.6 逐帧与截图

- `,` / `.` 逐帧后退/前进，适合对帧（暂停状态下更直观）
- `S` 截图当前**已上屏**的画面，PNG 落在 `图片\windows-player\`

### 5.7 性能面板（`F3`）

| 字段 | 含义 |
|---|---|
| 视频 / 音频队列 | 解码前 packet 队列深度（有界 256，满即背压） |
| 解码耗时 / 实际帧率 | 单帧解码毫秒数与实测渲染帧率 |
| drift / underruns / dropped | 音画偏差、音频欠载次数、视频丢帧数（判据见 [DEBUGGING.md](DEBUGGING.md)） |
| 硬解状态 | 当前是 D3D11VA 还是软解（`[hw]` 日志同步打印） |

### 5.8 桌面集成（安装版）

- **单实例**：已在运行时不新开窗口，第二个进程把文件路径用 `WM_COPYDATA` 转发给第一个实例（`main.cpp:423-435`）
- **任务栏缩略图按钮**：悬停任务栏图标出现"上一集 / 暂停 / 下一集"
- **JumpList**：右键任务栏图标可看最近播放
- **文件关联**：安装包把 `mp4/mkv/avi/mov/webm/flv/ts` 注册为"打开方式"候选（写 HKCU，不抢系统默认关联）

## 6. 已知限制

| 限制 | 说明 |
|---|---|
| 特效字幕 | `.ass`/`.ssa` 原生支持（libass 渲染，R25）；`.srt` 走同一条渲染路径 |
| 弹幕 | 需自备弹弹play 凭证；不做发送/屏蔽词等交互 |
| 硬解 | 仅 D3D11VA；不可用/不支持时自动回退软解（日志 `[hw] D3D11VA 不可用，软解`） |
| 外挂字幕 | 只有拖拽入口，且只认 `.srt` |
| 媒体库进度角标 | 卡片上的续播进度角标目前不显示（`MediaLibrary::updatePosition` 未接线，见 [PITFALLS.md](PITFALLS.md) 待修清单） |
| 键位 | 固定不可改（R35 规划"键位自定义 + 全局快捷键"） |

## 7. 故障速查（用户视角）

| 症状 | 先看这里 |
|---|---|
| 双击 exe 报"找不到 Qt platform plugin" | 用 `dist\...-portable\` 里的包；或 exe 旁缺 `platforms\qwindows.dll`（重跑 `scripts\package.ps1`） |
| 有画面没声音 | 音频设备被独占/切走了；日志 `[audio] 设备已打开` 是否出现、`[audio] audio_loop 退出循环` 是否提前退出 |
| 字幕不显示 | 内挂字幕该流可能是图形字幕（PGS/DVB）不支持；外挂只认 `.srt`，且需 `字幕✓` 为开 |
| 弹幕没出来 | 凭证是否填了；`[danmaku] match:` / `响应 success=1` 日志；网络是否能到 `api.dandanplay.net` |
| 硬解没生效 | 设置页开关是否开（**换片后生效**）；日志 `[hw]` 行告诉你原因 |
| 播到一半卡住/黑屏 | `[sync]` 行的 `drift` 是否跑飞、`underruns` 是否持续增长 → 转 [DEBUGGING.md](DEBUGGING.md) 的"症状 → 排查路径" |
| 启动就静音 | 音量是记忆的，上一次若存成 0 就会静音（`↑` 或设置里调回来），也可删 `settings.json` 里的 `"volume"` |

## 8. 相关文档

- [PLAN.md](PLAN.md) — 立项决策、技术选型、M0~R42 每轮任务与验收标准
- [ARCHITECTURE.md](ARCHITECTURE.md) — 分层、线程模型、"关键决策与踩坑记录"表
- [DEBUGGING.md](DEBUGGING.md) — 构建/测试命令、诊断日志锚点、自动化钩子、soak 与崩溃定位流程
- [PITFALLS.md](PITFALLS.md) — 踩坑集（现象 → 根因 → 修法）与待修清单
- [SOAK-R23.md](SOAK-R23.md) — 1h soak + 泄漏体检报告
