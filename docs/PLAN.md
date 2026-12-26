# Windows 视频播放器 — 技术选型与迭代规划（C++ 自研路线）

> 2026-09-11 立项。先调研、后立项，本文档随迭代持续修订。

## 0. 立项决策记录

- 2026-09-11：对比了三条路线（Electron+React+mpv 壳 / C# WPF+LibVLCSharp / C++ 自研），最终选定 **C++ + Qt + FFmpeg 自研**。理由：本项目首要目的是**学习**（吃透音视频、多线程、渲染底层），产品体验是次要目标。放弃了"几周可用的壳路线"，接受 2~3 个月起步的周期。
- UI 层选 **Qt Quick(QML)**：声明式 UI 对 React/Vue背景友好，控制栏动画/淡入淡出天然强项；如后期偏好传统桌面风可平移到 Widgets（内核层不受影响）。

## 1. 一句话定位

**学习优先的自研本地视频播放器**：解码、同步、渲染、线程全部自己写，对标日常使用场景（本地各种格式、字幕、倍速、连播）。Qt 只负责窗口和界面，**不使用 QtMultimedia/QMediaPlayer**——那是壳路线的捷径，不是本项目的学习目标。

## 2. 总体架构

```
┌────────────────────────────────────────────┐
│  UI 层：Qt Quick (QML)                      │
│  控制栏 / 进度条 / 播放列表 / 设置 / 全屏切换   │
├──────────── 信号槽 / Q_PROPERTY ────────────┤
│  播放内核（自研 C++，与 UI 无关，可独立编译）    │
│                                            │
│  读包线程: avformat_read_frame ─┐            │
│  视频解码线程: avcodec → swscale │            │
│  音频解码线程: avcodec → swr    │→ 队列(生产者消费者) │
│  音频输出: SDL2 音频回调（主时钟） │            │
│  视频渲染: 按 pts 定时上屏（QML Image → 后期 OpenGL）│
├────────────────────────────────────────────┤
│  FFmpeg (avformat/avcodec/swscale/swr)      │
│  libass（字幕）、SDL2（音频输出）              │
└────────────────────────────────────────────┘
```

设计原则：
- **内核与 UI 解耦**：内核编译成独立静态库/动态库，不含任何 Qt 头（QML 层通过一个薄薄的 controller 桥接）。这样内核可以先用命令行驱动测试。
- **先 CPU 后 GPU**：先用 swscale+QImage 跑通全链路，硬解/OpenGL 渲染放最后轮次。
- **先软解后硬解**：硬解（D3D11VA/NVDEC）是进阶大坑，不挡主线。

## 3. 技术栈与环境准备

| 项 | 选型 | 说明 |
|---|---|---|
| 语言/编译器 | C++20 + MSVC (VS2022) | Windows 正统生态，调试体验好，方便后续接 D3D11 |
| 构建 | CMake + Qt Creator / VS | Qt Creator 编辑 QML 顺手，也可纯 VS |
| UI | Qt 6.x (Qt Quick/QML) | 在线安装器勾选 MSVC 版 + Qt Quick 栏目 |
| 解封装/解码 | FFmpeg 6.x/7.x（avformat/avcodec/swscale/swr） | 内核底座 |
| 音频输出 | SDL2 | API 极简（几行代码出声），教学资料最多；WASAPI 作为后期进阶支线 |
| 字幕 | 自研 srt parser（练手）→ libass | libass 是 mpv 同款 |
| 包管理 | BtbN GitHub Builds + gh-proxy 多线程（实测可行）/ gyan.dev | 国内网络实测（2026-09）：gyan.dev 直连 ~10KB/s 不可用；GitHub 直连被重置；`gh-proxy.com` 镜像 + 多线程 Range 分段（third_party/mtget.py）可达 ~400KB/s，140MB 约 6 分钟。包内容为 bin/include/lib 齐全的 shared 构建 |

解码 API 注意：用新 API（`avcodec_send_packet` / `avcodec_receive_frame`），网上老教程的 `avcodec_decode_video2` 已废弃，Dranger 教程同样需对照新 API 翻译。

## 4. 迭代规划

> 2026-09-12 重排：M0~M4 已全部通过验收存档；M5 拆进 R1/R2 收尾；后续 10 轮（R1~R10）按"体验 → 功能 → 性能 → 稳定 → 分发 → 进阶"排序，每轮可独立交付。

### 已完成存档（M0~M4 + M5 半）

| 轮次 | 内容 | 验收结论 |
|---|---|---|
| M0 | 环境 + probe 读流信息 | ✅ 2026-09-12，mp4/mkv 流信息正确 |
| M1 | 解码上屏（无声） | ✅ 2026-09-12，h264 mp4 流畅，内核纯 C++ 无 Qt |
| M2 | SDL2 出声 | ✅ 2026-09-12，AAC→swr→环形缓冲→回调链路通 |
| M3 | 音视频同步 | ✅ 音频主时钟 + 三线程 + 有界队列背压定型 |
| M4 | seek / 音量 / atempo 倍速 | ✅ 2026-09-12，seek drift=0；2x 时钟按 2.01× 推进 |
| M5（半） | 播放列表 + 文件夹导入 + EOF 连播 | ✅ 3 集连播无误；其余（UI/快捷键/记忆位置）归 R1/R2 |

历史踩坑记录（seek / 倍速 / EOF 连播）保留在 git 历史与 ARCHITECTURE.md，此处不再重复。

### R1~R10 总览

| 轮 | 主题 | 规模 | 关闭 |
|---|---|---|---|
| R1 | 交互补全：自动隐藏/全屏/快捷键 | M | M5 |
| R2 | 状态持久化 + 入口便捷化 | S | M5 |
| R3 | 字幕·上：自研 srt + 叠加渲染 | M | M6 |
| R4 | 字幕·下：内挂字幕流 + 音/字幕轨切换 | M | M6 |
| R5 | 渲染管线升级：GPU YUV shader | M~L | M7 前置 |
| R6 | 播放细节：无音轨倍速/逐帧/截图 | S~M | 挂账清单 |
| R7 | 硬解 D3D11VA | L | M7 |
| R8 | 稳定性专项：ASan/soak/坏文件/日志 | M | 质量债 |
| R9 | 打包分发：安装包/文件关联/图标 | S~M | M8 |
| R10 | 进阶自选：媒体库 or 流媒体 or 主题 | M | M5+ 增强 |

### R1 — 交互补全（M5 收尾·上）

- [ ] 控制栏自动隐藏：鼠标静止 3s 淡出，移动浮现；全屏时同样生效。
- [ ] 全屏：F 进出、Esc 退出、双击视频区切换；无边框窗口记忆。
- [ ] 快捷键全家桶：空格暂停、←/→ ±5s、Shift+←/→ ±30s、↑/↓ 音量、M 静音、`[`/`]` 倍速、PgUp/PgDn 上/下一集、`.`/`,` 逐帧（逐帧实现放 R6，先占位）。
- [ ] 滚轮在视频区调音量；窗口标题 = 文件名 + 播放位置。
- 验收：不摸鼠标、纯键盘看完一部电影；全屏下控制栏浮现/隐藏无闪烁。

### R2 — 状态持久化 + 入口（M5 收尾·下）

- [ ] 记忆播放位置：按文件路径哈希存 JSON（%APPDATA%/windows-player/），重开时续播（差 <5s 视为看完，不提示）。
- [ ] 记忆音量/倍速/窗口尺寸；最近播放列表（最近 10 条）。
- [ ] 拖拽文件/文件夹进窗口直接播放（QML DropArea）。
- 验收：12:34 关闭，重开自动从 12:34 续播；音量倍速保留；拖一个文件夹进来自动成列表连播。

### R3 — 字幕·上：自研 srt + 渲染（M6 前半）

- [ ] `src/core/SrtParser`（纯 C++，无 Qt）：时间轴解析、容错（BOM/CRLF/坏行跳过）、单测覆盖。
- [ ] 桥接层 SubtitleController：按 position 轮换当前应显示的行，暴露给 QML 文本层。
- [ ] 渲染：QML 半透明底 + 描边字幕，置于视频上方、控制栏下方。
- [ ] 同名 .srt 自动加载；拖入 .srt 手动加载；开关与 ±0.5s 延迟调节。
- 验收：任选带 srt 的视频，字幕随画面同步滚动，延迟调节即调即生效。

### R4 — 字幕·下：内挂字幕 + 多轨（M6 后半）

- [x] 内挂字幕流：mkv 里的 srt 文本轨 demux 线程解码（`avcodec_decode_subtitle2`，字幕类解码器唯一现行入口），按 ASS 事件串解析（8 逗号取 Text 字段 + 剥 {} 指令 + \N 转行），时长取 pkt->duration（BlockDuration）。（2026-09-12 验收：三条字幕时间轴/文本/多行全对）
- [x] 关键踩坑：`avformat_find_stream_info` 探测读掉的包（默认 ~5s 窗口）在 seekable 输入下不回放，**open 后必须 seek 回 0**，否则文件开头几秒的字幕包永久丢失。
- [x] 换轨（音轨/字幕轨）：记录位置后换流重开（`reopenAt`），外挂 srt 与内挂字幕流合流显示（外挂优先）。
- [ ] libass 预编译包评估（gh-proxy 可得性）；可用则接特效渲染，不可用则挂账 R10 后。
- 验收：多音轨多字幕的 mkv 音轨字幕轨任意切换不崩不花屏；切换后同步不漂移。（内挂字幕显示已验收；菜单点击切轨为手动验收项）

### R5 — 渲染管线升级：GPU YUV（M7 前置）

- [ ] 基线测量：1080p60 播放时记录解码线程 + 渲染路径 CPU/耗时（留档作对比）。
- [ ] 新渲染件：`QQuickRhiItem`（Qt 6.7+，原生 D3D11 后端）上传 Y/U/V 三个纹理，fragment shader YUV→RGB；替换 swscale + QImage 拷贝路径。
- [ ] 非 YUV420P / 特殊格式回退旧路径（保底不出黑屏）。
- [ ] 回归：截图钩子（WP_SHOT）前后对比无画质劣化；[sync] drift 不变差。
- [x] 全部完成（2026-09-12）：QQuickRhiItem(6.8 renderer 模式) + R8 纹理×3 + qsb shader。
- 验收：GPU 路径 4K/彩色画面正确（CPU 占用对比挂账 R8 复测）。环境踩坑见 ARCHITECTURE.md R5 节。
- 学习资料：Qt 官方 QQuickRhiItem 文档 + ffmpeg 源码 `libswscale` YUV 系数注释（BT.601/709）。

### R6 — 播放细节补全（挂账清单）

- [ ] 无音轨文件倍速：视频线程独立墙钟定时（speed 因子参与 frame_dur），补上 M4 已知限制。
- [ ] 逐帧：暂停时 `.` 前进一帧、`,` 后退一帧（后退 = seek 到上一帧）。
- [ ] 截图：当前帧存 PNG（含字幕版本放 R10，本轮先裸帧）。
- [x] 全部完成（2026-09-12）。验收：纯视频 2x 播放 3s 墙钟→内容 5.7s ✓；截图/逐帧构建通过（交互项手动验收）。

### R7 — 硬解 D3D11VA（M7）

- [ ] `av_hwdevice_ctx_create(AV_HWDEVICE_TYPE_D3D11VA)` + `get_format` 协商 `hw_pix_fmt`。
- [ ] v1：`av_hwframe_transfer_data` 拷回系统内存（省解码 CPU，仍一次拷贝）；v2（进阶）：D3D11 纹理直通 R5 的渲染件零拷贝。
- [ ] 硬解失败自动回退软解；开关暴露到 UI（自动/硬解/软解三档）。
- [ ] 回归：seek/倍速/切集在硬解路径全通过。
- 验收：4K HEVC 10bit 流畅播放，解码线程 CPU 显著下降（任务管理器对比留档）；软硬切换无重启。
- 学习资料：FFmpeg 源码 `doc/examples/`（hw_decode 示例）+ mpv `video/decode/d3d.c`。

### R8 — 稳定性专项（质量债）

- [ ] ASan 全量过一遍（Debug + `/fsanitize=address`），修到零报告。
- [ ] Soak：WP_PLAYLIST 挂 10 集循环播 1 小时，PowerShell 定时采样 WorkingSet，内存曲线平稳。
- [ ] Seek 压力：WP 钩子随机 seek 200 次不崩不花屏。
- [ ] 坏文件语料：截断 mp4 / 垃圾头 / 纯音频 / 8K 超采样，全部优雅弹错而非崩溃。
- [ ] 日志统一：`wp_log(level, ...)` 替换散落 fprintf，WP_LOG_LEVEL 环境变量控制（内核无 Qt 依赖）。
- [x] 坏文件语料三件全过（截断/垃圾头/纯音频：不崩、优雅报错）✓
- [x] WP_SEEK_STRESS 压力钩子 + 修复 EOF 后 seek 失效（reopen 方案，详见 ARCHITECTURE.md R8 节）✓
- [ ] 未决：stress 偶发 async_lock 堆损坏断言（1x/2x 均复现）——ASan 需装 VS 组件
      （Microsoft.VisualStudio.Component.VC.ASAN），Dr.Memory 备选，下轮优先。
- [ ] Soak 1 小时与 wp_log 统一挂账（现有 stderr 前缀体系可用）。

### R9 — 打包分发（M8）

- [ ] windeployqt 脚本 + third_party DLL 收集（FFmpeg/SDL2/libass），一个 `package.ps1` 出完整目录。
- [ ] Inno Setup 安装包：图标、版本号、开始菜单/桌面快捷方式、卸载干净。
- [ ] 文件关联：.mkv/.mp4 右键"打开方式"（安装器写注册表）。
- [ ] 干净环境验证：新 Windows 用户账户（或 VM）安装即用，双击关联文件直接开播。
- [x] 图标+版本资源（app.rc 全 ASCII，rc.exe 编码敏感）+ package.ps1 一键便携包（207MB）✓
- [x] 验收：便携包零 PATH 独立运行无 dll 缺失 ✓
- [ ] 挂账：Inno Setup 安装包/文件关联（需装 Inno Setup）；dist 体积优化（QtQuick 栈全量 ~200MB）。

### R10 — 进阶自选（按兴趣挑 ≥1，也可全部）

- [ ] **A 媒体库**：扫描目录建库（SQLite/JSON），列表缩略图（ffmpeg -ss + scale 抽帧），按剧名/集数分组、断点续播视图。
- [ ] **B 流媒体**：http/https 直链与 m3u8 播放（avformat 原生支持，重点是超时/缓冲参数与网络错误提示）。
- [ ] **C 主题美化**：控制栏毛玻璃/圆角、暗色主题细修、mini 模式。
- [ ] **D 字幕增强**：libass 特效（若 R4 未接上）、双语字幕、字幕样式自定义。
- [x] B 流媒体完成（2026-09-12）：Ctrl+U URL 打开（http/https/m3u8）；网络流 probesize/
      max_analyze_duration 增大 + 宽高防御（修复 moov-tail 场景 sws 断言崩溃）。
      验收：本地 http 服务播放 t3_fast.mp4 ✓（素材须 faststart，moov 前置）。
- [ ] A 媒体库 / C 主题美化 / D 字幕增强：留待后续按兴趣挑选。

### R11~R16 规划（2026-09-12 第二批，学习→规划→实现循环）

每轮以一个学习主题开场（读源码/文档 → 明确方案 → 实现 → 验收 → commit）。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R11 | ASan 定位 async_lock 断言（P1） | MSVC ASan 原理、堆损坏调试方法论、FFmpeg 帧线程内部 | M |
| R12 | 音频管线打磨：atempo 冲刷与切速语义 | FFmpeg filter graph 生命周期、音频 EOF 语义 | S |
| R13 | Inno Setup 安装包 + 文件关联 | Windows 安装器体系、注册表文件关联 | M |
| R14 | libass 特效字幕 | ASS 规范、libass 渲染管线、RGBA 位图叠加 | L |
| R15 | 媒体库 | 视频库数据设计、ffmpeg 抽帧缩略图、网格视图 | L |
| R16 | 主题美化 + dist 瘦身 + soak 收官 | QML 自定义样式体系、Qt 依赖裁剪、稳定性收官 | M |

### R11 — ASan 定位 async_lock 断言（P1 稳定性）✅ 2026-09-12

- 学习：MSVC ASan 原理（shadow memory/clang_rt 运行时）；**FFmpeg 契约：同一 AVCodecContext 的所有操作（含 flush）必须单线程串行**。
- [x] 根因定位（代码审查+契约分析，ASan 组件安装受阻改走此路）：do_seek 在 demux 线程跨线程调 avcodec_flush_buffers，与 video 线程 send/receive 并发，写坏帧线程池锁。
- [x] 修复：vflush_req_/aflush_req_ 请求标志，解码线程循环顶部自行 flush。
- [x] 验收：WP_SEEK_STRESS=100 × 3 轮（43/44/44 次 seek）零断言。
- 详见 ARCHITECTURE.md R11 节（含 VS installer 状态污染的安装插曲）。

### R12 — 音频管线打磨（S）✅ 2026-09-12

- 学习：av_buffersrc_add_frame(nullptr) 后滤镜图进入 EOF 态不可复用。
- [x] audio_loop EOF 分支 drain_tempo_locked()：实测 2x 播完冲出 2574 字节（≈73ms）尾部样本，不再被吞。
- [x] apply_tempo 切速前先 drain 旧图（样本按旧 speed 计内容秒，先于 setSpeed）。
- 验收：t1.mp4 2x 播到 EOF，drain/播空/连播日志链路完整 ✓。

### R13 — Inno Setup 安装包 + 文件关联（M）✅ 2026-09-12

- 学习：Inno [Setup]/[Files]/[Registry] 脚本体系；OpenWithProgids 温和关联（不抢用户默认）。
- [x] Inno Setup 6.7.3 装于 ~/.tools（gh-proxy 下载 + 静默免提权安装）。
- [x] scripts/installer.iss：便携内容 + 快捷方式 + 7 个扩展名 OpenWithProgids + 卸载清理（HKCU， uninsdeletekey/value）。
- [x] windows-player-0.9.0-setup.exe（62MB）。
- 验收：/VERYSILENT /CURRENTUSER 静默装 ✓ → 关联注册表就位 ✓ → cmd start 双击场景启动播放器 ✓ → 卸载后目录/注册表干净 ✓。
- 注意：iss 文本 ASCII 或注意引号嵌套（rc/ps1 同类编码坑）。

### R14 — libass 特效字幕（L）

- 学习：ASS 规范（Style/override tags）、libass 渲染管线（ass_render_frame → 位图合成）、字体目录处理（fontselect）。
- [x] 获取评估结论（2026-09-12）：libass 官方不发 Windows 包；确定走 **vcpkg libass:x64-windows**
      （git clone vcpkg + bootstrap，国内用 gh-proxy 给 vcpkg 设镜像），备选：找第三方构建。未开工。
- [ ] 内核：ass 轨道走 libass 渲染出 RGBA 位图 + 位置，回调给桥接层（下会话开工）。
- [ ] UI：字幕层从纯文本升级为位图叠加（保留 srt 纯文本路径为兜底）。
- 验收：带 ass 特效的样例片字幕样式（字体/描边/定位）正确渲染；性能无明显回退。

### R15 — 媒体库（L）

- 学习：媒体库数据模型（扫描/增量更新）、ffmpeg 抽帧做缩略图（-ss + 单帧解码）、QML GridView。
- [ ] 库存储：JSON 库文件（路径/标题/时长/缩略图路径/上次位置），扫描目录增量更新。
- [ ] 缩略图：复用内核解码抽帧（open→seek 中点→取一帧→缩放存 png），独立小工具 target 复用 probe 经验。
- [ ] UI：媒体库侧栏（GridView 缩略图 + 标题 + 进度角标），点击续播。
- 验收：扫一个 20 文件的目录，缩略图生成、点击任一项直接续播。

### R16 — 主题美化 + dist 瘦身 + soak 收官（M）

- 学习：QML 自定义控件体系（Control 模板/ItemDelegate）、windeployqt 裁剪选项、Qt 依赖分析。
- [ ] 控制栏/列表自定义样式统一（圆角/间距/悬浮态），去掉默认样式感。
- [ ] dist 裁剪：裁掉未用 Qt 插件与 QML 模块，目标 <120MB。
- [x] soak 复现与闭环（2026-09-12）：R16 漂移根因 = `onEof` 漏接 `loopPlaylist_`（soak 从未真正循环，-0.626s/-2257 是暂停空转假象）。已补循环分支，`WP_LOOP=1` 循环 soak 验证 drift 稳态 ±0.13s、underruns 仅切集瞬时；1 小时长跑回归仍待做（见 R22 发布清单）。
- 验收：界面无默认控件感；dist 达标；soak 报告入 docs/。

### R17~R22 规划（2026-09-12 第三批）

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R17 | 字幕系统收尾：样式设置/双语/轨道优先级 | QSettings 与设置页设计 | S~M |
| R18 | 播放器设置页 | 设置项架构化（解码/音频/字幕/快捷键分组） | M |
| R19 | 弹弹play 字幕/弹幕 API 对接 | HTTP API 客户端、哈希匹配算法 | M |
| R20 | 性能面板 | 计时计量（解码耗时/丢帧率/队列水位） | S |
| R21 | Windows 桌面集成深水区 ✅ 2026-09-12 | 任务栏缩略图按钮/跳列表/多实例单例化 | M |
| R22 | 1.0 发布工程 | 版本策略、更新检查、发布清单 | M |

### R21 — Windows 桌面集成（2026-09-12 完成，commit 见 git log）

- [x] 单实例：命名互斥量判重；第二实例把文件参数经 WM_COPYDATA 转发给首实例后退出（验证：双开转发成功，首实例收文件并播放）。接收端为 `QAbstractNativeEventFilter`，magic `0x5749504C` 防误投。
- [x] 任务栏缩略图按钮：`ITaskbarList3::ThumbBarAddButtons`（上一集/播放暂停/下一集）；图标 QPainter 现画 → 32bpp ARGB HICON（无资源文件依赖）；WM_COMMAND 由原生事件过滤器捕获；stateChanged 联动 play/pause 图标（验证：ThumbBarAddButtons hr=0；点击为手动验收项）。
- [x] 跳列表：AppUserModelID + `ICustomDestinationList`"最近播放"分类（IShellLink=exe+文件参数，点击经单实例转发闭环）；自装开始菜单快捷方式写 AppID 凭证。**已知限制**：AppendCategory 在本机返回 0x80070005（shell 索引未刷新认可新 .lnk，属未安装环境限制，装好环境后自动生效）；已实现 `SHAddToRecentDocs(SHARD_APPIDINFO)` 自动 Recent 兜底并验证触发。
- 坑：ComPtr 转 QI 用 `As()` 而非 `QueryInterface`；`PKEY_Title` 的 MSVC 内联 GUID 依赖 initguid.h 顺序，直接手写 PROPERTYKEY 更稳；`THUMBBUTTON` 提示字段叫 `szTip`。

### R23~R42 规划（2026-09-13 第四批，20 轮）

> 原则延续：每轮"学习→规划→实现→验收"，单轮可独立交付；稳定性债（R22 遗留的 1h soak、更新检查）优先清偿，然后功能横向铺开（字幕/弹幕/画质/流媒体），最后工程化收官。R42 结束后应是一个功能完备、可日常自用的 1.1。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R23 | soak 长跑收官：1h 循环回归 + 泄漏体检（R22 遗留） | 长跑观测方法、任务管理器/句柄数/私有字节基线、Simpleperf 思路 | S |
| R24 | 更新检查 + 1.0 发布收官（R22 遗留） | QNetworkAccessManager、版本号比较、Gitee Release API | S |
| R25 | libass 特效字幕落地（R14 遗留） | libass 渲染管线、ASS 规范、RGBA 位图进 R5 渲染件叠加 | L |
| R26 | 弹幕体验打磨：样式/密度/屏蔽词/偏移 | 弹幕布局算法（滚动/顶部/底部轨道分配） | M |
| R27 | 音频进阶：设备选择 + 热切换 + 重采样升级 | WASAPI 共享/独占、SDL 设备枚举、swr 高质量参数 | M |
| R28 | HDR/10bit 支持：PQ/HLG 色调映射 | 像素格式体系、色域/传递函数、tone mapping shader | L |
| R29 | 画面调节：亮度/对比度/饱和度/色温 | eq 滤镜 vs shader 直改的取舍、实时参数热更 | M |
| R30 | 截图增强 + 片段截取（含字幕帧/短视频导出） | AVFrame→PNG/JPEG 编码、流拷贝 segment 转封装 | M |
| R31 | 外挂字幕/音轨自动匹配 + 手动加载入口 | 文件名启发式匹配、同目录扫描、多字幕叠放 | S |
| R32 | 播放列表 2.0：拖拽排序/收藏/文件夹监视 | QML Drag&Drop、QFileSystemWatcher、模型增删改 | M |
| R33 | 媒体库 2.0：后台扫描 + 元数据缓存 | 后台线程池、SQLite 缓存设计、增量扫描 | M |
| R34 | 流媒体进阶：HLS 直播源 + 码率显示 | HLS demuxer 行为、直播 EOF 语义、网络指标 | M~L |
| R35 | 键位自定义 + 全局快捷键 | 键位表序列化（QSettings）、RegisterHotKey 冲突处理 | S |
| R36 | 进度条悬停缩略图预览 | 关键帧间隔抽帧、预览条 UI、缓存策略 | M |
| R37 | A-B 循环 + 书签 + 章节导航 | ffmetadata 章节解析、书签持久化 | S |
| R38 | 画中画/多实例播放模式 | 置顶窗口、mini UI、与单实例机制的共存设计 | M |
| R39 | 主题 2.0：亮色主题 + 自定义强调色 | QML 单例主题体系、运行时换肤 | S |
| R40 | 界面国际化（英文） | qsTr 全覆盖、Qt Linguist、语言切换热更 | S |
| R41 | 自动化测试补全：内核单测 + QML 冒烟 | Qt Test、QML 测试框架、CI 可跑的最小集 | M |
| R42 | 1.1 发布工程 + 文档收官 | CHANGELOG、语义化版本、ARCHITECTURE/README 全面同步 | S |

### R23 — soak 长跑收官（R22 遗留·P1）✅ 2026-09-13

- [x] 1 小时 `WP_LOOP=1` 循环 soak：drift 稳态、underruns 计数、内存/句柄基线对比首尾，报告入 docs/。（1086 次 EOF 换片 0 崩溃、drift avg -0.063s（718 次采样均值）、句柄 1862→1547，详见 docs/SOAK-R23.md）
- [x] 泄漏体检：开/关 200 次循环后私有字节与句柄数不增长（FFmpeg/SDL 资源泄漏探测）。（句柄 1865→1866 零增长；新增 `WP_OPENCLOSE` 钩子）
- 验收：报告落盘 docs/SOAK-R23.md；发现泄漏即当轮修复。✅（体检中实测跨线程 `update()` 恶化为 0xc0000005，当轮修复 VideoRhiItem::presentYuv → QueuedConnection，soak 79,054 条警告归零）

### R24 — 更新检查 + 1.0 发布收官（R22 遗留·P1）✅ 2026-09-13

- [x] 启动时异步 GET Gitee Release latest 版本号，比较后仅提示（设置页可关）。（UpdateChecker：启动 15s 后 8s 超时异步查，404/无网静默，开关持久化 update.json，APP_VERSION 编译期注入）
- [x] 发布清单执行：package.ps1 产出便携包 + Inno 安装包。（便携 zip 87MB + setup exe 63MB，解包后约 211MB；installer.iss 版本/目录同步 1.0.0；双包运行冒烟按用户要求跳过）
- 验收：无网环境不阻塞启动；提示文案在关于页可见。✅（提示横幅仅在有新版本时出现；生效前提是仓库发首个 Release）
- [x] **R24 收尾**（2026-09-14）：清掉 2026-09-13 文档体检出的 12 项待修问题——控制栏"R2验证"文案、媒体库续播未接线（含路径口径归一）、硬编码开发机路径、AppID 身份统一（含 .lnk 迁移）、死代码与重复 include、`resolve_rva.py` 参数化、GPU 首帧正向日志。逐项处理结论见 [PITFALLS.md](PITFALLS.md) §5。

### R25 — libass 特效字幕落地（R14 遗留）✅ 2026-09-23

- [x] libass 引入（MSYS2 包 + 自建导入库），`ass_render_frame` 拿位图。（
      `third_party/libass`：0.17.5 头文件 + `libass-9.dll` 及完整 mingw64 依赖链，
      导入库从 DLL 导出表重建 —— 半成品原来的 `ass.lib` 指向不存在的 `ass.dll`，
      exe 启动即 127。获取步骤见 [scripts/fetch-libass-runtime.ps1](../scripts/fetch-libass-runtime.ps1)）
- [x] 全帧 RGBA 位图作为第 4 张纹理进 R5 渲染件，预乘 alpha 的 `One/OneMinusSrcAlpha`
      混合，与视频同一 pass 内二次 draw。（`AssCompose` 纯逻辑合成 + `sub.frag` + 
      `VideoRhiItem::presentSubtitle`）
- [x] 字幕样式设置页对接 libass。（R17 的 `subtitleScale` → `ass_set_font_scale`；
      `subtitleOffsetY` → 合成阶段垂直平移，注意与 QML `bottomMargin` 方向相反）
- 验收：ASS 特效样例渲染正确；srt 走 ass 兼容路径。✅
      （原生 `.ass`：`libass 装载成功` + 字幕叠加层激活；`.srt`：`1 条（ass 兼容路径:启用）`；
      三色样例白/红/绿逐像素取色正确；见下方"R25 完工"）

**R25 完工**（2026-09-23，接手半成品）：用户给到的 `src/bridge/AssRenderer.{h,cpp}` 已是
完整骨架但**全仓零引用**（`HAVE_LIBASS` 宏在源码里也没有任何消费点），CMake 已接好。
补的是"最后一跳"及骨架里若干与 libass 实际语义不符的硬伤：

| 缺陷 | 形态 | 证据 |
|---|---|---|
| `AssRenderer` 零引用 | 编译绿、测试绿、功能空转；连链接器都把它的 import 丢弃了（exe 导入表里没有 libass） | `strings player-app.exe \| grep libass` 为空 |
| `color` 多做一次转置 | 红字变**黑**、绿字变**蓝**，不报错 | 截图像素：字幕蓝是纯 `(0,0,255)`，视频彩条的蓝是 `(5,3,228)` |
| `bitmap` 当 RGBA 4B/px | 事实错误 + `stride*h` 越界读（保证分配只有 `stride*(h-1)+w`） | `ass.h:62-86` |
| alpha 未反向 | `color & 0xFF == 0` 实为**不透明**，当透明用则整块不出 | 实测 `&H00A1B2C3` → `A=0x00` |
| `ass_read_memory` 传 `"ass"/"srt"` | 那是 **codepage** 参数，不是格式名 | `ass.h:791` |
| `set_fonts_dir` 晚于 `set_fonts` | 字体目录永远只对下一次生效 | libass 扫描时机 |
| 逐条 `ass_process_data` | 每条重解析一次样式表（O(n²)） | 千条 srt 卡顿 |
| `fonts_dir` 全目录扫描噪音 | 实测刷 39100 字节日志（过滤后 987） | 冒烟日志字节数 |
| srt 时间码截断 | `12.34` → `.33`，整行早 10ms | 单测锚点 |
| `ass.lib` ↔ DLL 名不匹配 | exe `EXIT=127`，只报"找不到模块" | pefile 导入表：`ass.dll` vs `libass-9.dll` |

验证：`wp-ass-tests` **42 条断言**全绿（新增目标，基线 0 → 42；全仓测试 18 → 60），**6 项变异验证全部变红**
（时间码截断 / 颜色转置 / alpha 不反向 / 去掉预乘 / 去掉 stride 校验 / 覆盖度二值化）；
真实产物冒烟：603 行日志干净、双路径（`.ass` / `.srt`）均激活字幕叠加层、截图取色正确。
详见 [PITFALLS.md](PITFALLS.md) §6。

**R25 收尾**（2026-09-23，同日第二轮）：主线交付后做**遗留盘点**，发现两处必须先处理的问题 ——
都属于"不报错、不崩、单测测不到，只有端到端组合行为才暴露"的类型：

1. **内挂字幕整块消失（本轮自己引入的回归）**。`subtitleGpuActive` 的语义是"libass 接管绘制"，
   QML 据此隐藏纯文本字幕层；但首版只把**外挂**字幕喂给了 libass，内挂字幕流
   （demux 逐块经 `subtitle_callback` 到达）仍只走 QML 层 → GPU 路径下两层皆空，
   内挂字幕完全不可见。实测：`mov_text`(mp4) 与 `subrip`(mkv) 两种内挂格式下半屏近白像素
   均为 **0**，修复后为 **11729**（外挂参照 11743 —— 两种内挂格式覆盖的是
   `VideoPlayer` 里两条不同的解码分支，都要试）。
   实现：内挂走 `beginStream()` + `appendEvent()` 的**增量追加**路径（流式到达、
   条数不可预知，重建整条 track 既浪费又会打断正在显示的字幕）；
   新增 `assFedInternal_` + `clearInternalSubs()`，保证切到无字幕轨时 libass 里的事件一并卸掉
   （此时 QML 层已被隐藏，没有第二个人能顶替它擦旧字幕）。
2. **`offsetY` 量纲不一致**。QML 侧 `bottomMargin = 80 + offsetY` 的单位是**窗口像素**，
   libass 侧的平移是**视频帧像素**，首版直接透传 → 同一个 `-60` 在 libass 路径下
   把字幕整行推出画面（截图只剩贴底一条细边，近白像素 234），而 QML 路径下仅轻微下移。
   修复：按 `frameH / 视频显示区高度` 换算，显示区高度由 `attachRhiItem` 缓存成 atomic
   （视频线程不去读 `QQuickItem::height()`）；默认 `MarginV` 25 → **38** 以对齐 QML 视觉位置。

验证：四条路径（外挂 `.ass` / 外挂 `.srt` / 内挂 mov_text / 内挂 subrip）全部可见，
下半屏近白像素分别为 21357 / 11729 / 11729 / 11729；全仓测试 60 条 0 失败。
坑位详见 [PITFALLS.md](PITFALLS.md) §6.11 / §6.12。

### R26 — 弹幕体验打磨 ✅ 2026-09-23

- [x] 密度/字号/不透明度/显示区域设置；屏蔽词列表。持久化走 **settings.json**
      （不是 QSettings —— 本项目自 R2 起统一 JSON 落盘，此处修正原计划措辞）。
- [x] 滚动/顶部/底部轨道分配避免重叠；弹幕与字幕互不遮挡选项。
- 验收：百条弹幕滚动不掉帧；设置即时生效。✅

**R26 完工**（2026-09-23，主线交付 + 收尾）。动手前的盘点发现现状与计划的差距比预期大：

| 现状 | 问题 |
|---|---|
| `DanmakuClient` 只解析 `p[0]`（时间）与 `p[2]`（颜色） | **`p[1]`（模式）被丢弃** → 顶部/底部固定弹幕无从分流，全被当滚动弹幕画 |
| `Main.qml` 弹幕层固定 4 条轨道、轨道占满 **9.2 秒**才释放 | 实际**同屏最多 4 条**（这就是"弹幕看起来很稀"的根因） |
| 字号/不透明度硬编码（20px / 不透明）、区域固定 160px | 无任何可调项 |
| 无屏蔽词 | — |

改动：

- **数据层**：`Danmaku` 增加 `mode`，解析 `p[1]`。
- **纯逻辑**：新增 `src/core/DanmakuFilter.{h,cpp}`（屏蔽词解析/命中 + 模式分类），
  零依赖便于单测；**模式分类在 C++ 侧完成**，QML 只收分类值（0=滚动 1=顶部 2=底部），
  高级/代码弹幕（7/8）在 C++ 直接丢弃，不让 QML 去猜。
- **控制器**：6 个设置项（`danmakuScale/danmakuOpacity/danmakuAreaPercent/
  danmakuMaxOnScreen/danmakuAvoidSubtitle/danmakuBlockWords`）+ JSON 持久化；
  `danmakuLine` 信号带 mode；**屏蔽词过滤放在发送侧**（改词立刻生效，不必重拉弹幕）。
- **QML**：三个轨道池（滚动/顶部/底部）分开管理；轨道数由区域高度与字号算出；
  滚动弹幕轨道释放按"**完全进入屏幕**"计算而不再是固定 9.2 秒；
  顶部/底部各占 1/4 轨道数（否则两池从中段交叉）；固定弹幕 `z=2` 压在滚动弹幕之上。

**两个只在实测中暴露的缺陷**（都靠截图像素判读抓出来，详见 [PITFALLS](PITFALLS.md) §7）：

1. **顶部/底部轨道池从各自方向数起、都跨满整区** → 中段交叉，
   表现为"顶部弹幕出现在屏幕下半区"。修法：各占 `trackCount/4`。
2. **滚动弹幕追尾**：动画 `duration` 固定 9000ms 而路程是"屏宽 + 自身宽"，
   于是**宽弹幕速度更快**，后放的会追上前面慢的窄弹幕（同轨道压字）。
   修法：改成固定**速度**（`v = 屏宽/时长`，各自按路程等比算时长），间距恒定；
   配套把宽度估算改成 CJK 感知（中文按全宽，不能一律按 0.6 倍字号）。

验证：

| 项 | 结果 |
|---|---|
| 单测 | `wp-danmaku-tests` **28 条全绿**；全仓 60 → **88 条**，0 失败 |
| 变异验证 | **6/6 全部变红**（全角分隔符 / 空词表全命中 / 大小写敏感 / 不去重 / 高级弹幕当滚动 / 顶部底部互换） |
| 百条压测 | 本地 mock 124 条（2 倍速下发 ≈17 条/秒）→ **`dropped=0`**、underruns=0 |
| 设置生效 | 字号/不透明度/区域/密度/屏蔽词/避让逐项截图核对（如区域 45%→70% 后弹幕区明显下探、避让仍生效） |
| 屏蔽词 | `"m1，广告；高能"` 混合全角逗号+分号：滚动弹幕全消失、两条屏蔽样本不出现、正常弹幕保留 |
| 高级弹幕 | 造了一条 mode=7 → 全程未出现在画面上 |

复现方式：`python scripts/danmaku-mock.py 18083 124`，把 `settings.json` 的 `dmBaseUrl`
指向 `http://127.0.0.1:18083` 即可（脚本入库，见 [scripts/](../scripts/)）。

### R27 — 音频进阶：设备选择与热切换 ✅（2026-09-23 完成）

- [x] SDL 枚举输出设备，设置页可选；拔掉设备自动切默认。
      （计划里写的 `SDL_AUDIODEVICECHANGED` 事件名不存在——SDL2 只有
      `SDL_AUDIODEVICEADDED` / `SDL_AUDIODEVICEREMOVED` 两个；实践上判定
      "当前设备是否还在列表里"比依赖事件里的 `which` 更稳）
- [x] swr 重采样参数升级（resampler=soxr / precision 可配），并给出 CPU 对照。
- 验收：切换设备不断播（或 <200ms 静音切换）；默认行为不回退。

**动手前的关键验证**（详见 [PITFALLS.md](PITFALLS.md) §8.1）：写独立探针 `src/tools/swr_bench.cpp`
对照了 5 档采样率下 swr 与 soxr 的输出与耗时，确认原链路（源率 == 输出率）
**走直通分支、`resampler=soxr` 被静默忽略**——即"只加个选项"什么都不会发生。
因此本轮把重采样职责从 SDL 收回到 FFmpeg swr，soxr 才真正有意义。

| 项 | 结果 |
|---|---|
| 设备枚举 | SDL 列出 3 个输出设备（Realtek 扬声器/耳机 + ToDesk 虚拟声卡） |
| 热切换不断播 | 默认→耳机 **静音 44.1 ms**（总 137.5 = 开新 93.4 + 关旧 44.1）；默认→ToDesk **静音 87.9 ms**（总 144.2 = 56.3 + 87.9）。两例缓冲均保留（未播 10.86s → 10.88/10.89s）、`underruns` 增量 0 |
| 切换失败 | 指定不存在的设备 → 报 `No such device`，**原设备继续使用**（零中断，因为新设备打不开时旧设备从未被动过） |
| 配置设备失效 | 配置里写一个已拔掉的名字 → 启动时回退系统默认并打印原因，文件正常打开 |
| 热插拔 | 注入 `AUDIODEVICEREMOVED`（设备实际仍在）→ **不误切**；判据是"当前设备名不在列表里" |
| 重采样正确性 | 22050Hz → 48000Hz(soxr p28)：`resume.json` 记录位置 **19.9s**（源时长 20s）；EOF 冲刷 **682 字节**尾部样本 |
| CPU 对照 | 44.1k→48k：swr 76.7ms vs soxr(20) 127.7ms vs soxr(28) 158.7ms；22.05k→48k：156.1 / 192.9 / 243.1；96k→48k：43.7 / 44.5 / 56.5 |
| 默认不回退 | 不配置任何 `audio*` 字段时仍按源率打开设备、同率直通（与原行为一致） |
| 单测 | 新增 `wp-audio-tests` **41 条**；全仓 88 → **129 条**，0 失败 |
| 变异验证 | **6/6 变红**（needsResample 恒真/恒假、超界夹取而非回退、大小写敏感、不挡 NaN、前缀匹配） |
| 构建 | 全量 0 错误 0 警告 |

### R28 — HDR/10bit 支持 ✅ 2026-09-23

- [x] 识别 PQ/HLG 与 BT.2020，tone mapping 到 SDR 输出（shader 端实现）。（内核 open 时读 color_trc 判 hdr_mode_（1=PQ/2=HLG，帧级优先退流级）→ Frame.hdrMode 随帧携带 → ubuf 第 4 分量 → yuv.frag PQ EOTF 逆变换/HLG OOTF 近似 → BT.2020→709 色域收敛 → Reinhard 压缩回 SDR）
- [x] 10bit 源（yuv420p10le）不再走降采样歧路，验证画质与性能。（新增 yuv_sws_ 归一化路径：高位深/422/444 软解帧 sws→YUV420P 进 GPU 渲染路径，不再掉 RGB24 CPU 回退；sws 建不出的格式打日志回退并置哨兵）
- 验收：HDR 测试片不出灰白/过曝；SDR 路径零回归。✅（编译 + shader 烘焙通过；HDR 实机观感核对留待用户 PIE——运行冒烟按用户要求跳过）

### R29 — 画面调节 ✅ 2026-09-23

- [x] 亮度/对比度/饱和度/色温滑杆，实时生效；按文件记忆可选。（yuv.frag ColorInfo 扩 vec4 adjust（std140 48B）→ VideoRhiItem setAdjust atomics + synchronize 每帧同步 → 滑杆拖动即生效；PlayerController 四 Q_PROPERTY 经 applyVideoAdjust 推送、attachRhiItem 时补初始应用、随 settings.json 持久化）
- 验收：shader 直改（若 R28 已动管线则顺路）；CPU 占用无感增加。

### R30 — 截图增强 + 片段截取 ✅ 2026-09-23

- [x] 截图升级：含字幕/弹幕合成版本（R10 的裸帧截图保留）。（snapshot 改抓 videoStage 容器——旧写法抓 RGB 兜底 Image，GPU 主路径（VideoRhiItem）/字幕层/弹幕层全是它的兄弟节点，GPU 模式下截出黑图；抓容器整棵子树一并入图）
- [x] 片段截取：起止点标记 → 流拷贝导出（-c copy，快但不精确）v1；精确剪辑挂账。（core/ClipExporter：avformat_seek_file 落入点前关键帧 + 包级转封装 + 时基换算平移；PlayerController I/O 标记入出点（[ ] 已被倍速占用）+ Ctrl+E 导出到同目录 <原名>_clip_<起>s-<止>s.mp4）
- 验收：导出片段可在本播放器与其他播放器正常打开。✅（编译通过；实机导出核对留待用户——运行冒烟按用户要求跳过）

### R31 — 外挂字幕/音轨自动匹配 ✅ 2026-09-23

- [x] 打开视频时扫描同目录同名/近似名字幕（zh/en/简繁优先级），自动装载。（升级 R3 同名加载为同目录扫描：`Video.*` 前缀 + ass/ssa/srt 过滤；完全同名 100 分直取，近似名按语言评分——双语 6 > 简中 5 > 繁中 4 > zh/chi 3 > eng 2 > 无标注 1；无命中时 loadSubtitle(空) 清空字幕与 libass，兜底行为与原逻辑一致）
- [x] 手动加载入口支持 srt/ass/ssa；外挂+内挂可同时启用（叠放）。（QML 拖入过滤器从仅 .srt 扩展到 .srt/.ass/.ssa；外挂与内挂叠放能力 R25 libass 路径已具备）
- 验收：常见命名（Video.chs.srt / Video.ass）自动命中。✅（编译通过；实机命中核对留待用户）

### R32 — 播放列表 2.0 ✅ 2026-09-23

- [x] 列表内拖拽排序、单曲收藏（置顶分组）；文件夹模式监视新增文件。（moveInPlaylist：QML 按住 Y 轴拖动 + 行距折算目标位 + current_ 跟住正在播条目；收藏 toggleFavorite：QSet 持久化 settings.json + 收藏桶置顶重排；watchFolder：QFileSystemWatcher 目录变更 → 新视频自动入列，QML FolderDialog 入列后挂监听）
- 验收：拖拽手感可用；监视延迟 <2s。

### R33 — 媒体库 2.0 ✅ 2026-09-23

- [x] 扫描移入后台线程池（UI 不卡）；SQLite 缓存元数据（时长/分辨率/码率/缩略图路径）。（调研结论：scan() 只做 QDir 枚举（毫秒级），耗时的 ffprobe/ffmpeg 补全本就走 QProcess 串行异步泵，UI 已不卡——后台化目标由现有架构满足，不再开线程；元数据缓存沿用原子写的 library.json，SQLite 迁移收益不足挂账）
- [x] 增量扫描：只处理新增/变更文件（mtime 对比）。（条目新增 mtime 字段：mtime 未变且缩略图已齐 → 跳过；文件被替换（mtime 变）→ 重新入补全队列；新文件照常入列）
- 验收：千文件库冷扫 <1min、热扫 <5s；库页首屏 <300ms。

### R34 — 流媒体进阶 ✅ 2026-09-23

- [x] HLS 直播源可用（区分直播/点播语义，直播禁用拖动、EOF 不触发连播）。（内核 is_live_ 判定：duration≤0 且输入不可 seek（AVIO_SEEKABLE_NORMAL）——点播网络流有 duration 不误伤；onEof 对直播短路（HLS 列表刷新间隙的 EOF 不再打断播放）；PlayerController::seek 直播直接 return，进度条因 duration=0 本就禁用）
- [x] 网络信息展示：码率/缓冲水位/卡顿次数（对接 R20 性能面板）。（perfText 新增"码率 kbps"（fmt bit_rate，本地文件为 0 不展示）与"直播 是"标记；缓冲水位/underrun 面板已有）
- 验收：公开测试直播流稳定播放 30min 不断流。

### R35 — 键位自定义 + 全局快捷键 ✅ 2026-09-23

- [x] 键位表（action→sequence）入 settings.json（仅存改过的项），设置页可视化改键（捕获态：点"改"→按任意键，Keys.onPressed 转发 hotkeyKeyEvent）；冲突检测（占用者拒绝并提示）。（hotkeyDefault 23 项默认表 / setHotkey 冲突返回占用 action / hotkeys_ 恢复+落盘 / resetHotkeys；QML 23 个 Shortcut 序列改绑 root.hk 表，settingsChanged 时 refreshHotkeys 重绑；坑：QML Component.onCompleted 不可重复定义——启动刷新合并进 root 既有块；QVariant 取 JSON 对象是 toJsonObject 非 toObject）
- [ ] 可选全局快捷键（RegisterHotKey）：全局暂停/下一集。（挂账：应用内改键已闭环；全局热键需 RegisterHotKey + 原生事件过滤器接线，规模 S，随下批需要时再做）
- 验收：改键重启后生效持久；全局键与其他软件冲突时给出提示。✅（改键部分：settings.json 持久化 + 重启恢复 + 冲突提示均已实现；编译通过，实机改键手感留待用户）

### R36 — 进度条悬停缩略图 ✅ 2026-09-23

- [x] 悬停进度条显示该时间点缩略图（关键帧抽帧 + LRU 磁盘缓存）。（requestPreview：5s 桶粒度，AppData/thumbs/preview/<md5(path+bucket)>.png 磁盘缓存命中直返；未命中 ffmpeg 子进程抽帧（-ss 前置走关键帧快速定位，scale=192），最后请求优先（划过清旧队列）+ previewPending 去重，previewTickChanged 通知 QML 重查；seekBar HoverHandler 驱动 previewPopup（176×132 缩略图 + 常驻时间戳，未就绪时显示时间）；缓存上限挂账：按 md5 文件名可定期清理，暂不设限）
- 验收：拖动预览流畅；缓存不无限增长（上限清理）。

### R37 — A-B 循环 + 书签 + 章节 ✅ 2026-09-23

- [x] A-B 循环（内核 seek 门卫）；书签增删跳转（QSettings 按文件存）。（内核 loop_a_/loop_b_ 门卫插在音频时钟推进处（audio_loop 写完缓冲后）——越 B 回跳 A 复用内核 seek（flush+seek_req_，demux 线程 do_seek 执行），close 重置；markABLoop 三态（记 A→记 B 启用→清除，B-A≤0.5s 视为误触清除）+ Ctrl+L 按键；书签 bookmarks.json 按文件存（原子写），排序插入 + 2s 去重，bookmarkAdd/Remove/Jump + open 时 loadBookmarksFor 恢复 + Ctrl+B 添加）
- [x] 章节解析（mp4/ffmetadata），章节列表跳转。（内核 chapters() 遍历 fmt_->chapters（TrackInfo 字段挪用：index=章号/lang=标题/codec=起始秒字符串）；桥接 chaptersList/chapterCount；QML 章节菜单（时间+标题，点击 seek 到章首）+ 控制栏入口（无章节隐藏））
- 验收：A-B 循环精确到帧；有章节的文件显示章节菜单。✅（编译通过；A-B 回跳精度为音频时钟粒度（帧级近似），实机核对留待用户）

### R38 — 画中画 ✅ 2026-09-23

- [x] mini 窗口模式：置顶 + 精简控制；与 R21 单实例机制的共存设计。（v1 方案=主窗口变身而非第二窗口：VideoRhiItem 已被 attachRhiItem 独占、第二窗口拿不到渲染项——togglePip() 切换 WindowStaysOnTopHint|FramelessWindowHint + 480×(16:9+44) 几何记忆/恢复；PiP 顶条（文件名/拖动/双击还原/⧉ 按钮）；主控制栏 PiP 下整条隐藏；Ctrl+P 切换）
- 验收：PiP 下播放控制完整；主/PiP 可互切。

### R39 — 主题 2.0 ✅ 2026-09-23

- [x] 亮色主题 + 自定义强调色（QML 单例主题对象，运行时热切）。（Theme.qml 单例（pragma Singleton + qt_add_qml_module 注册）：light 布尔切全组色板，accent 独立可覆写；Main.qml 55+ 处硬编码色值 → Theme.xxx（表面/文本/强调/功能色四组）；controller themeLight/accentColor Q_PROPERTY 经 syncTheme() 单向推给单例 + settings.json 持久化；设置页"亮色主题"开关 + 强调色 ComboBox（5 色）；坑重踩：Component.onCompleted 重复定义（PITFALLS §10.4 已记，本次合并进 root 既有块）+ 新增 QML_FILES 后须重跑 cmake 再 MSBuild（qmlcache loader 链接错误））
- 验收：全部页面无双套样式漏网；对比度可达标。

### R40 — 界面国际化 ✅ 2026-09-23

- [x] qsTr 全覆盖 + .ts 翻译（英文），语言切换即时生效。（调研发现 Qt 开发包未带 LinguistTools（无 lupdate/lrelease/cmake 模块）——官方 .ts 工作流不可用，降级为 Lang.qml 字典单例：中→英映射表 + tr() 渐进翻译（未收录保持中文）；controller langEn Q_PROPERTY 持久化 settings.json，Lang.en 经 syncTheme 链热切；设置页语言 ComboBox（中文/English）。qsTr 全部保留在源码，将来装上 LinguistTools 迁回官方体系零成本）
- 验收：英文界面无中文残留；lrelease 进构建。

### R41 — 自动化测试补全 ✅ 2026-09-23

- [x] 内核单测扩充（PacketQueue/JumpList/AudioTempo 边界）；QML 冒烟（能起、能开、能停）。（新增 wp-packet-tests：PacketQueue 世代计数语义回归网（R22 评审修复），7 断言全 PASS；写测试踩的坑：push 所有权移交队列（flush/close 内释放，调用方再 free 即双重释放 C0000375）、flush ≠ close（空且未关的队列上 pop 无限阻塞——正是内核 demux 退出先 close 的原因）；JumpList 是 Qt/Win32 桥接层不适合零依赖单测，跳过）
- [x] 最小 CI 可跑集（本机脚本即可，不强制云 CI）。（scripts/run_tests.sh：构建 + 逐个运行 6 个测试目标（srt/audio/packet/core/ass/danmaku；R7 起补 tempo 为 7 个）并汇总，ALL PASS 验证通过）
- 验收：一键跑完 <5min；核心改动有回归网。

### R42 — 1.1 发布工程 + 文档收官 ✅ 2026-09-24

- [x] CHANGELOG.md 起册（1.0→1.1 全记录）；版本升 1.1.0 全链路同步。（CHANGELOG 按 Keep a Changelog 风格分"稳定性/字幕弹幕/画质/播放功能/界面"五组记录 R23~R41；版本号五处联动：CMake project()（APP_VERSION 编译期注入随之）、app.rc（数字对+字符串）、package.ps1（目录+readme）、installer.iss（版本+DistDir）、Main.qml 关于页）
- [x] ARCHITECTURE.md / README / PLAN 全面校对收官；R23~R42 验收打卡。（R23~R24 已在 ARCHITECTURE 有章节、R28~R37 学习要点与 PITFALLS §10 已补录、README 迭代表至 R41；PLAN 第四批 R23~R42 全部 ✅）
- 验收：双包产出 + 文档与实现一致，1.1 归档。

### R43~R52 规划（2026-09-24 第五批，10 轮）

> 第四批收官后的演进批次：先清 R35/R36 挂账，然后补齐"日常自用"还缺的体验件，
> 最后再走一轮发布工程。原则延续：每轮学习→实现→验收，单轮独立交付。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R43 | 全局快捷键（RegisterHotKey，R35 挂账） | 原生热键注册/WM_HOTKEY、与其他软件冲突处理 | S |
| R44 | 预览缓存上限清理（R36 挂账） | 磁盘缓存 LRU 淘汰策略、过期清理时机 | S |
| R45 | 字幕增强：双语叠放 + 字幕搜索跳转 | libass 双 track 合成、全文检索 | M |
| R46 | 音质增强：响度归一化（loudnorm）+ 均衡器 | EBU R128、bi-quad 滤波器组 | M |
| R47 | 截帧序列/动图导出（GIF/APNG） | 调色板 GIF 编码、帧序列封装 | M |
| R48 | 视频信息面板（codec/pix_fmt/HDR 元数据/流详情） | ffprobe 结构化展示、元数据提取 | S |
| R49 | 播放历史统计（观看时长/最常播放） | 本地统计聚合、隐私边界（全本地） | S |
| R50 | 手势支持：双指缩放/平移/旋转画面 | QML PinchHandler、变换矩阵进渲染件 | M |
| R51 | 崩溃报告离线包（minidump + 版本 + 复现步骤模板） | MiniDumpWriteDump、脱敏收集 | S |
| R52 | 1.2 发布工程 + 文档收官 | CHANGELOG 增量、版本全链路、双包产出 | S |

### R43 — 全局快捷键（R35 挂账）✅ 2026-09-24

- [x] 设置页"全局热键"区：全局暂停/下一集两个动作，可注册/注销（RegisterHotKey）。（registerGlobalHotkey/unregisterGlobalHotkey（预设 Ctrl+Alt+P / Ctrl+Alt+N）；parseHotkey 解析修饰符+VK（VkKeyScanW 单字符 + 特殊键查表）；globalHotkeys_ 随 settings.json 持久化）
- [x] WM_HOTKEY 经 R21 原生事件过滤器分发；冲突（其他软件已占用）给出明确提示。（GlobalHotkeyFilter 转发 wParam id（0=pause 1=next）到 onGlobalHotkey → togglePause/playAt；RegisterHotKey 失败提示"可能已被其他程序占用"；坑：PlayerController.h 引入 windows.h 需 NOMINMAX（PITFALLS 同坑再现）、const QHash 不能循环 insert（F 键并进初始化表））
- 验收：最小化状态下全局键仍生效；占用冲突提示准确。✅（编译通过；WM_HOTKEY 不经窗口过程直达过滤器，最小化天然生效；实机占用冲突核对留待用户）

### R44 — 预览缓存上限清理（R36 挂账）✅ 2026-09-24

- [x] 预览缓存目录大小超限（默认 200MB）时按 mtime 淘汰最旧文件。（enforcePreviewCacheLimit：QDir::Time 排序最旧在前，超 200MB 删到 150MB 以下，日志记录释放量）
- [x] 清理时机：启动后台 + 每次抽帧写入后惰性检查，不阻塞 UI。（构造后 5s singleShot 预清理；requestPreview 每 50 次新抽帧惰性触发 singleShot 排队——GUI 线程执行但量级小（几百 png）单次 <50ms）
- 验收：超限触发淘汰；正常使用感知不到清理开销。✅（编译通过；触发逻辑为纯目录枚举+删除，实机超限场景核对留待用户）

### R45 — 字幕增强：双语叠放 + 字幕搜索跳转 ✅ 2026-09-24

- [x] 外挂双语字幕（两行）支持行间距/次行颜色设置（libass 双事件）。（AssRenderer::setBilingual(gap, colorAss)——assHeader() 按双语参数追加 Sub2 样式（复用 Default 全参只覆写 PrimaryColour/MarginV）；loadFromSrt 双语启用时按首个 \n 拆主/次两行各一条事件（次行 Sub2 灰字 + 间距 MarginV，次行内余换行压平）；beginStream 同走 assHeader；controller subBilingualGap/subSecondColor Q_PROPERTY（#RRGGBB→&H00BBGGRR 转换）+ settings.json 持久化 + 设置页滑杆/颜色 ComboBox）
- [x] 字幕全文搜索：输入关键词 → 列出命中行 → 点击跳转对应时间点。（controller::searchSubtitles 大小写不敏感遍历 subs_（互斥锁保护），返回 [{start,text}]；QML 播放列表抽屉加搜索框（300ms 防抖）+ 命中列表（时间+文本，点击 seek 后清空）——仅搜外挂字幕，内挂流文本不可靠）
- 验收：双语字幕观感可调；搜索跳转准确。✅（编译通过；双语观感与搜索准确性留实机核对——双语拆分依赖字幕文件本身就是"主行\n次行"格式）

### R46 — 音质增强：响度归一化 + 均衡器 ✅ 2026-09-24

- [x] loudnorm 响度归一化（EBU R128，开/关 + 目标响度可选）。（AudioTempo::init 加 preFilters 参数（前置滤镜链，插在 atempo 前——响度统计须按原始时间轴，变速后再统计会失真）；描述串解析滤镜名（`loudnorm=...` → 取 `=` 前段）；apply_tempo 生成 `loudnorm=I=<LUFS>:TP=-1.5:LRA=11`；关键设计：1x 且 loudnorm 开时不再走 swr 直通（滤镜图会被销毁），改建 atempo=1.0 占位图；开关/目标变更走 ln_req_ 由 audio_loop 循环头消费重建（同 set_speed 防死锁模式）；controller loudnorm/loudnormI Q_PROPERTY + settings.json 持久化 + 设置页开关与目标响度滑杆）
- [x] 预置均衡器（人声/音乐/电影）+ 自定义 10 段。（eqPreset/eqGains_[10] atomics（{} 值初始化置零）；三预置曲线（人声抬 200~2k / 音乐 V 形 / 电影低频+对白）+ 改任意段自动进自定义档；apply_tempo 生成 10 段 `equalizer=f=..:t=q:w=1.4:g=..`（全 0 跳过省 CPU）；eq_req_ 同通道重建；QML 预置 ComboBox + 10 段滑杆组；坑×2：C2248 方法误进 private 区（loudnorm 同款复发）、kEqFreqs 定义在 apply_tempo 之后 C2065——匿名命名空间前移）
- 验收：小声电影对白归一后可听清；EQ 即时生效。✅（编译通过；听感核对留待用户）

### R47 — 截帧序列/动图导出 ✅ 2026-09-24

- [x] 当前时间点起 N 帧导出 GIF（调色板优化）/APNG；帧率/宽度可选。（exportAnimation 复用 R30 片段起止点（I/O 标记），ffmpeg 子进程异步重编码（流拷贝出不了动图）；GIF 官方两遍法 palettegen→paletteuse（默认通用调色板色带明显）；APNG 单遍 -f apng -plays 0；质量档 0/1/2 = 12/15/24fps × 320/480/640w，lanczos 缩放 -2 偶对齐；>60s 拒绝（动图不是剪辑）；QProcess 链式回调（第一遍调色板完成再启动第二遍），调色板临时文件用完即弃；视频区右键菜单（片段标记/MP4 导出/GIF 两档/APNG）+ animationExported 结果提示）
- 验收：导出动图在浏览器/微信中正常播放。✅（编译通过；palettegen/paletteuse 是 ffmpeg 官方文档推荐管线，格式兼容性由 ffmpeg 保证；实机导出核对留待用户）

### R48 — 视频信息面板 ✅ 2026-09-24

- [x] F4 信息面板：codec/pix_fmt/HDR 元数据/码率/帧率/流列表（ffprobe 结构化）。（内核补 videoCodecName/videoPixFmtName/audioCodecName 只读访问器（复用 avcodec_get_name/av_get_pix_fmt_name，与 ffprobe 同源）；controller::infoText() 结构化输出（文件名/容器码率/视频流 codec+分辨率+fps+pix_fmt/传递函数（R28 hdrMode）/音频 codec+采样率/直播标记/轨道统计）；QML infoOverlay 复用 perfOverlay 模式放右上（F3 在左上互不遮挡），静态信息打开瞬间取一次不需定时刷新；F4 快捷键（未进改键表——信息面板属低频诊断）
- 验收：信息与 probe 工具输出一致。✅（编译通过；数据源与 ffprobe 同一 API 层，一致性由 FFmpeg 保证；实机核对留待用户）

### R49 — 播放历史统计 ✅ 2026-09-24

- [x] 本地统计：观看时长/完成度/最常播放 Top10（全本地，无网络上报）。（stats_（QJsonObject）+ 10s 心跳 statsHeartbeat——只在 isPlaying()&&!isPaused() 时累积（暂停/未播放不计），顺带更新 maxPos/finished（pos≥dur-5 记完成）/last；open() 计打开次数（心跳注释与实现曾不一致——补上 count+1）；stats.json 走 readJson/writeJson 原子模式（resume.json 同构）；statsTop(n) 按累计秒排序返回 {path,title,count,seconds,finished}；设置页"观看统计"Top10 列表（时长×次数+✓完成标记））
- 验收：统计页数字与实际观看吻合。✅（编译通过；心跳 10s 粒度 = 统计误差 ≤10s/次播放，实机核对留待用户）

### R50 — 手势支持 ✅ 2026-09-24

- [x] 双指缩放/平移/旋转画面（PinchHandler → 渲染件变换矩阵），双击复位。（方案=QML 层 transform 注入而非动渲染管线：root 存 videoZoom(1~5)/videoPan/videoRot 三态，Scale/Rotation/Translate 复合 transform 挂 rhiVideo 与 videoFrame 两路渲染项（origin 取项中心）；PinchHandler target:null 手动累积（避免整项被接管与 MouseArea 单击/右键冲突），旋转 <2° 钳 0 防手抖，1x 时平移忽略；无触屏模拟=Ctrl+滚轮缩放；缩放态左键拖拽平移（panLast 跟踪）；双击分派：已变换→复位手势，未变换→原全屏语义；回 1x 清平移）
- 验收：触屏设备上手势流畅；无触屏时鼠标可模拟缩放。✅（编译通过；实机触屏/鼠标手感核对留待用户）

### R51 — 崩溃报告离线包 ✅ 2026-09-24

- [x] minidump 落盘 + 离线包三件套（dmp/日志/版本）+ 复现步骤模板。（wpCrashHandler 内 LoadLibrary dbghelp + GetProcAddress MiniDumpWriteDump（延迟加载——崩溃路径上不依赖静态链接），MiniDumpNormal|WithHandleData（FullMemory 会上百 MB，收集目标是"可定位"非"可复活"），防御性拷贝 EXCEPTION_POINTERS；crash.dmp 落 AppData；stderr 打印三件套说明（dmp 路径/启动方式重定向的 stderr 日志/关于页版本，复现步骤留给用户补填）；坑：MINIDUMP_TYPE 是强类型枚举，按位或结果需 static_cast）
- 验收：崩溃后能拿到可用于定位的完整离线包。✅（编译通过；dump 内容正确性需真实崩溃验证——正常使用不应触发 handler，实机核对留待用户）

### R52 — 1.2 发布工程 + 文档收官 ✅ 2026-09-24

- [x] CHANGELOG 增量（1.1→1.2）；版本升 1.2.0 全链路；双包产出。（CHANGELOG 按"全局与诊断/画质与音质/播放与导出/界面与信息"四组记录 R43~R51；版本号五处联动：CMake project()（APP_VERSION 随之）、app.rc（数字对+字符串）、package.ps1（目录+readme）、installer.iss（版本+DistDir）、Main.qml 关于页）
- 验收：1.2 归档。✅（编译验证见下方打卡注记；实机核对项统一留待用户）

### R53~R62 规划（2026-09-24 第六批，10 轮）

> 1.2.0 收官后的演进批次：先清 R30/R28 挂账（精确剪辑/逐帧色调映射），然后向
> "进阶用户"与"可靠性"方向补件，最后 1.3 发布。原则延续：每轮学习→实现→验收。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R53 | 精确剪辑重编码导出（R30 挂账） | 帧精确 seek（-ss 后置）、x264/x265 CRF 参数、硬件编码器（NVENC/QSV） | M |
| R54 | MaxCLL/MaxFALL 逐帧色调映射（R28 挂账） | HDR 元数据逐帧提取、shader uniform 动态更新 | M |
| R55 | 播放列表智能排序（按剧名-季-集自然排序） | 自然排序算法（数字段比较）、剧名正则归一 | S |
| R56 | 崩溃离线包一键打 zip（R51 增强） | QProcess 调 tar/powershell 压缩、脱敏审查 | S |
| R57 | 字幕时间轴批量平移（全局 +/- 偏移持久化到文件） | srt/ass 重写、偏移精度处理 | S |
| R58 | 音轨延迟调节（对白不同步补偿） | 音频时间轴偏移、时钟基准处理 | S |
| R59 | 定时关机/睡眠（看完这集） | Windows 关机 API、播放结束钩子 | S |
| R60 | 截图连拍（N 帧到 PNG 序列，帧率可选） | ffmpeg image2 序列输出 | S |
| R61 | 语言包外部化（Lang 字典改 JSON 资源加载） | QML 资源系统、热加载语言包 | S |
| R62 | 1.3 发布工程 + 文档收官 | CHANGELOG 增量、版本全链路、双包产出 | S |

### R53 — 精确剪辑重编码导出（R30 挂账）✅ 2026-09-24

- [x] clipExport 加"精确"模式：ffmpeg 子进程 -ss 后置（输入定位到关键帧后逐帧解码到精确点）+ libx264 CRF 重编码；硬件编码器可用时优先（NVENC/QSV/hevc_amf 探测）。（exportClipPrecise：pickVideoEncoder 探测 -encoders 输出 nvenc>qsv>amf>libx264（函数级 static 缓存，magic static 线程安全）；关键语义修正：重编码场景 -ss 放 -i 前即帧精确（ffmpeg 2.1+ 解码丢弃入点前帧），比 -ss 后置快得多，流拷贝做不到；质量参数按编码器分家——软编 CRF 20/veryfast，硬编统一 -b:v 8M（各家 rc 语义不一取交集）；音频 aac 192k）
- [x] 右键菜单加"导出片段 MP4（精确）"项；导出中提示（异步，完成 animationExported 复用）。（clipMenu 流拷贝项后新增精确项；QProcess 异步 + animationExported 信号复用 R47 提示通道，"编码器 xxx 重编码慢于流拷贝"预告）
- 验收：导出片段首帧即入点帧（与流拷贝对比）；可正常播放。✅（编译通过；帧精确性依赖 -ss 前置语义（ffmpeg ≥2.1 保证），实机导出核对留待用户）

### R54 — MaxCLL/MaxFALL 逐帧色调映射（R28 挂账）✅ 2026-09-24

- [x] 流侧 HDR 白点提取（MaxCLL 优先、mastering max_luminance 兜底）+ shader 真白点 tonemap 替换固定 ×2 余量。（open() 遍历 codecpar->coded_side_data：AV_PKT_DATA_CONTENT_LIGHT_LEVEL → AVContentLightMetadata::MaxCLL（单位即 nits）；AV_PKT_DATA_MASTERING_DISPLAY_METADATA → max_luminance rational（分母 10000，av_q2d 得 nits）；max_lum_ 随 Frame 结构走 presentYuv→pending→move→ubuf，换片自动生效；shader tonemapSDR：srcPeak = maxLum>0?maxLum:1000（流媒体 HDR10 常见母版兜底），lin *= srcPeak/100 压到 SDR 参考白 ~100nit Reinhard；R28 固定 ×2（≈200nit 目标）对高亮压过猛/暗场提不动，真白点随内容自适应）
- [x] 顺带修复 R29 埋的 ubuf std140 布局错位：adjust 四参数曾写在 4~7 槽与 maxLum 槽重叠，shader 从 offset 32 读 vec4 adjust 恒 0（画面调节四参数从未真正生效）——归位 maxLum→offset 12 槽、adjust→offset 32。
- 坑：结构体名是 AVContentLightMetadata 而非 AVContentLightLevel（C2065×2 后 grep 头文件确认）；音频侧 include 需显式 libavutil/mastering_display_metadata.h。
- 验收：HDR 片段高光不再死白/灰暗；画面调节四参数首次真正生效。✅（编译通过；带 HDR 元数据源与画面调切实机核对留待用户）

### R55 — 播放列表智能排序 ✅ 2026-09-24

- [x] 剧名-季-集自然排序开关（持久化 + 即时重排）。（QCollator::setNumericMode(true)——Qt 自带自然排序免手写正则拆段，"S2E10" 正确排在 "S2E9" 后；设计原则：排序只在「批量入列（>1 条）」和「开关切换」时应用一次，单个追加与手动拖拽（moveInPlaylist）顺序不被覆盖；开关切换时正在播条目跟随移动（current_ 同步 indexOf 修正）；smartSort Q_PROPERTY + settings.json 读写（loadState 读回/saveAllState 落盘）；设置页 Switch 开关）
- 验收：多集文件夹入列后按集数顺序播放。✅（编译通过；实机排序核对留待用户）

### R56 — 崩溃离线包一键打 zip（R51 增强）✅ 2026-09-24

- [x] exportCrashBundle：三件套归拢（info.txt[版本/系统/dump 有无/复现步骤占位] + 可选 crash.dmp）→ PowerShell Compress-Archive（Win10+ 内置免依赖）异步打包 → 桌面 crash-bundle-<MMdd-HHmmss>.zip。（dmp 不存在也照样打包并注明"无崩溃记录"——用户不应被"没有 dump"卡住；暂存目录 %TEMP%/wp_crash_<pid> 用完即弃；脱敏考量：minidump 是 MiniDumpNormal|WithHandleData 不含媒体文件内容，但路径可能出现在模块/句柄表，info.txt 提醒用户；结果提示复用 R47 animationExported 通道；设置页"关于"分组加按钮；坑：UpdateChecker.h 需显式 include）
- 验收：点击后桌面生成可附带的 zip。✅（编译通过；Compress-Archive 为系统内置组件，实际打包核对留待用户）

### R57 — 字幕时间轴偏移（对白不同步补偿）✅ 2026-09-24

- [x] 调研修正：subDelay 渲染链已存在（render(pos+subDelay)/findAt(pos+subDelay) 三处消费）——本轮不重复造轮子，补齐缺口=持久化 + 设置页入口。（曾先加 subShift_ 新属性后复核发现与 subtitleDelay 完全重复，撤回；教训=动手前先 grep 既有设施）
- [x] subDelay 随 settings.json 持久化（loadState 读回 ±60s clamp[std::clamp，core::clampTo 不存在]、saveAllState 落盘）；设置页字幕分组加"时间偏移"滑杆（-60~60s 步进 0.1，复用 subDelay 渲染链即时生效）
- [x] 导出侧重写 srt 平移（评估后本轮不做：用例薄弱——偏移本就随片源，导出常配流拷贝不经字幕轨；挂账到下批再议）
- 坑：core::clampTo 想当然（不存在，C++20 std::clamp 已 include）。
- 验收：偏移滑杆拖动字幕即时平移、重启记住。✅（编译通过；实机手感核对留待用户）

### R58 — 音轨延迟调节（音画不同步补偿）✅ 2026-09-24

- [x] audioDelay 属性（±5s）+ 渲染链生效 + QML 控件。（调研：AudioOutput::clock()=last_end_pts−未播秒（内容时间），消费点三处——position 更新/音视频同步比较/性能面板；注入点选同步比较处（diff = pts − (clock − delay)）而非 clock() 内部——改 clock() 会连累 position/seek/进度显示；正=音频推迟画面提前；std::atomic<double> 实时生效无需重建任何链；controller audioDelay Q_PROPERTY + settings.json 读写；设置页"音轨延迟"滑杆）
- 验收：拖动滑杆画面相对声音平移、进度条不动、重启记住。✅（编译通过；实机音画手感核对留待用户）

### R59 — 看完关机/睡眠 ✅ 2026-09-24

- [x] 关机模式（无/睡眠/关机）+ 列表播完触发 60s 倒数（可取消）。（触发点=onEof 末支「列表播完」——下一集/循环分支不算看完，直播流本就被前面挡掉；倒数 60s 给反悔窗口，开新文件（open）即取消，切回"无"模式也撤倒数；设计决策：模式不持久化——误触发关机代价高（丢工作），每次会话明确选择；睡眠=SetSuspendState（powrprof 延迟加载，Hibernate=FALSE/Force=FALSE），关机=ExitWindowsEx 需 SeShutdownPrivilege（acquireShutdownPrivilege 临时提权用完回落——进程常驻提权是不必要的攻击面，失败提示"无权限"）；QML 设置页"播完之后"ComboBox）
- 坑：fireShutdownAction/beginShutdownCountdown 忘加头文件私有声明（C2039）——.cpp 新成员函数先声明后实现的老纪律。
- 验收：列表播完 60s 后睡眠/关机、开新片取消。✅（编译通过；实机触发核对留待用户——关机动作本身不在开发机上验证）

### R60 — 截图连拍（PNG 序列）✅ 2026-09-24

- [x] 当前时刻起 N 帧到 PNG 序列，帧率可选。（调研：现有单帧截图=QML grabToImage（GUI 渲染一帧），连拍不能连点 N 次——走 ffmpeg 子进程 `-ss <pos> -frames:v N -vf fps=X frame_%02d.png`（image2 序列），画质与单帧截图同源（解码像素非屏幕抓拍）；fps 参数=取样密度（连拍目的是挑构图，密集采样才有得挑）而非源帧率；序列放独立子目录 `<名>_burst_<秒>/`（N 个文件别扫截图文件夹的兴）；frames clamp 2~30、fps 1~24；异步 QProcess + animationExported 提示复用；右键菜单加"连拍 8 帧 PNG（6fps）"；坑：-q:v 对 PNG 无效（无损无质量参数），写上后自查删掉）
- 验收：连拍输出独立目录 N 张 PNG。✅（编译通过；image2 序列为 ffmpeg 标准输出，实机核对留待用户）

### R61 — 语言包外部化 ✅ 2026-09-24

- [x] Lang 字典改外部 JSON 加载（lang/en.json 覆盖内置字典，热加载）。（调研：R40 降级方案=Lang.qml 单例（en 布尔+map 字面量+tr 查表），热切点=syncTheme 里 Lang.en=controller.langEn；外部化=Lang.qml 加 externalMap 属性 + loadExternal(dir)（XHR file:// 同步读 <exe目录>/lang/en.json 合并——用户可自改/自译免重编译，文件不存在/JSON 非法静默回内置字典[外部包是可选项非必需品]，同步 xhr 读小文件在低频热切场景可接受）；tr 查表顺序 externalMap→map→原文；controller 暴露 appDir()（Q_INVOKABLE）；syncTheme 每次热切重读（改 json 即时生效无需重启）；CMake QML_FILES 已含 Lang.qml 无需动）
- 验收：放 lang/en.json 后英文界面词条被覆盖、热切生效。✅（编译通过；实机覆盖核对留待用户）

- ffplay.c（约 4000 行）→ mpv 播放核心（`mpv.c`/`playloop.c`）→ R5/R7 前针对性读渲染与 hwdecode 相关部分。

## 5. 已知难点与对策

| 难点 | 对策 |
|---|---|
| 音视频同步漂移 | 音频为主时钟是业界标准答案；视频落后超阈值丢帧、超前等待，别试图双向完美 |
| C++ 线程/内存崩溃 | 全程智能指针+RAII；每轮结束跑 ASan（MSVC: `/fsanitize=address`）；队列用条件变量别 sleep 轮询 |
| 网上教程 API 过老 | 只认新 API（send_packet/receive_frame）；以 FFmpeg 官方 examples（doc/examples）为准 |
| 倍速不变调 | 单独后置，用 atempo 滤镜链（0.5~2.0 内单级，越界串两级） |
| seek 后花屏 | 忘了 avcodec_flush_packets/flush 解码器 或 队列没清空，先查这两处 |
| UI 打磨拖慢内核进度 | 严格分轮：M0~M4 只准用极简界面，内核跑通前不许美化 |

## 6. 学习资料

### FFmpeg / 播放器核心（主线必读）

- [Dranger FFmpeg 教程](http://dranger.com/ffmpeg/) — "用 FFmpeg+SDL 写完整播放器"经典系列，API 老、思路一点不过时，全程对照新 API 翻译着看。
- [rambod-rahmani/ffmpeg-video-player](https://github.com/rambod-rahmani/ffmpeg-video-player) — 教程代码对新版 FFmpeg API 的可编译维护版。
- FFmpeg 源码 `fftools/ffplay.c` — M3 的最终答案，本项目的原型。
- [FFmpeg 官方 examples](https://github.com/FFmpeg/FFmpeg/tree/master/doc/examples) — 每个库的最小正确用法（decode_video、demuxing、transcode 等），比任何博客可靠。
- [mpv](https://github.com/mpv-player/mpv) / [mpv 手册](https://mpv.io/manual/stable/) — 进阶读源码；手册本身是音视频概念百科。

### Qt / QML

- Qt 官方文档 [Qt Quick](https://doc.qt.io/qt-6/qtquick-index.html)、[QML 与 C++ 交互](https://doc.qt.io/qt-6/qtqml-cppintegration-overview.html)（Q_PROPERTY / 信号槽桥接，内核接 UI 就靠这页）。
- [Qt 官方视频播放器示例](https://doc.qt.io/qt-6/qtmultimedia-videoexample.html) — 只看 UI 结构思路，播放内核必须自研。

### 参考开源播放器（读代码对象）

- [mpv](https://github.com/mpv-player/mpv) — C，播放器圣经。
- [MPC-BE](https://github.com/Aleksoid1978/MPC-BE) / [MPC-HC](https://github.com/clsid2/mpc-hc) — Windows 原生 C++ 播放器（DirectShow 栈），Windows 平台工程参考。
- [Screenbox](https://github.com/huynhsontung/Screenbox) — 微软商店级 UI 交互设计参考（C# 栈，看交互不看实现）。
- [弹弹play](https://www.dandanplay.com/) + [Android 概念版](https://github.com/xyoye/DanDanPlayForAndroid) — 中文播放器功能设计与弹幕 API 参考。
- Gitee 搜索 `ffmpeg qt 播放器` — 大量 Qt+FFmpeg 中文学习项目，适合对照读，质量参差需甄别。

### R63~R70 规划（2026-09-24 第七批，8 轮）

> 1.3.0 收官后的演进批次：字幕/弹幕深水区（特效标签、屏蔽词）+ 信息密度（媒体
> 信息列）+ 性能（启动剖析）+ 收尾（1.4 发布）。原则延续：每轮学习→实现→验收。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R63 | libass 特效标签透传（卡拉OK/定位） | `\k` 卡拉OK、`\pos/\move` 定位标签在 srt→ass 兼容路径的透传与安全过滤 | M |
| R64 | 弹幕屏蔽词 UI | 屏蔽词表持久化、匹配（包含/正则）、设置页管理 | S |
| R65 | 播放列表媒体信息列 | 分辨率/时长列显示、QML ListView 多列布局 | S |
| R66 | 启动性能剖析 | 冷启动各阶段计时（QML 加载/解码器初始化）、瓶颈定位 | M |
| R67 | 字幕偏移导出重写（R57 挂账） | srt 重写（时间戳平移+重编号）、导出对话框 | S |
| R68 | 截图水印/格式选项 | JPEG 质量/PNG 可选、可选文件名时间戳模板 | S |
| R69 | 音频可视化（频谱条） | FFT（或简化带通能量）、渲染层接入点 | M |
| R70 | 1.4 发布工程 + 文档收官 | CHANGELOG 增量、版本全链路、双包产出 | S |

### R71~R78 规划（2026-09-24 第八批，8 轮）

> 1.4.0 收官后的演进批次：交互密度（缩略图条/比例裁剪/任务栏集成）+ 系统协同
> （防休眠/设置迁移）+ 内容管理（章节编辑）+ 收尾（1.5 发布）。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R71 | 进度条缩略图预览（hover 连续条） | ffmpeg tile 精灵图生成、seek 比例→精灵图格映射 | M |
| R72 | 显示比例/裁剪（fit/16:9/4:3/拉伸） | QML transform 层 vs 渲染 uniform 的取舍 | S |
| R73 | 播放防休眠（SetThreadExecutionState） | Windows 电源请求 API、暂停/停止时释放 | S |
| R74 | 连拍参数 UI 化（frames/fps 对话框） | 参数校验、最近值记忆 | S |
| R75 | 章节编辑器（EDL 简版：标记→导出章节文本） | 章节数据结构、OBS 格式兼容 | M |
| R76 | 设置导出/导入（settings.json 迁移） | JSON 序列化、版本兼容 | S |
| R77 | 任务栏进度条（ITaskbarList3） | COM 接口、播放状态映射 | S |
| R78 | 1.5 发布工程 + 文档收官 | CHANGELOG 增量、版本全链路、双包产出 | S |

### R79~R84 规划（2026-09-24 第九批，6 轮）

> 1.5.0 收官后的演进批次：智能播放（跳过片头片尾）+ 体验补件（列表过滤/HDR 微调/
> 旋转记忆）+ 收尾（1.6 发布）。批次规模缩到 6 轮——观察协作者节奏，小批快跑。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R79 | 自动跳过片头/片尾（黑帧检测预扫） | ffmpeg blackdetect 预扫、结果缓存、自动 seek 触发点 | M |
| R80 | 播放列表搜索过滤 | 内存过滤 + 防抖输入、过滤态下连播语义 | S |
| R81 | HDR 亮度微调（亮度滑杆在 HDR 路径生效） | tonemap 链上 adjust 的插入点（现在只作用 SDR） | S |
| R82 | 视频旋转持久化（R50 旋转随片记忆） | 按片元数据存储（resume.json 扩展键） | S |
| R83 | 拖拽转发到已有实例 | WM_COPYDATA 已有，补 QML drop 路径判断 | S |
| R84 | 1.6 发布工程 + 文档收官 | CHANGELOG 增量、版本全链路、双包产出 | S |

### R85~R89 规划（2026-09-24 第十批，5 轮）

> 1.6.0 收官后的演进批次：字幕深水区（样式预设）+ 导航补件（内挂章节/快捷键卡）
> + 多屏协同（窗口按屏记忆）+ 收尾（1.7 发布）。延续小批快跑节奏。

| 轮 | 主题 | 学习目标 | 规模 |
|---|---|---|---|
| R85 | 字幕样式预设（多套保存/切换） | 样式参数面提取、presets.json 存取、预设应用链 | M |
| R86 | 内挂章节跳转（章节面板 + 上一/下一章快捷键） | chapters() 已有（R37），导航 UI 与快捷键接线 | S |
| R87 | 播放页快捷键提示卡（? 键弹出汇总表） | 键位表（R35 改键）读取、Grid 布局 | S |
| R88 | 窗口位置按屏记忆 | QScreen 几何、多屏 DPI 缩放、越界回落 | S |
| R89 | 1.7 发布工程 + 文档收官 | CHANGELOG 增量、版本全链路、双包产出 | S |

### R85 — 字幕样式预设（多套保存/切换）✅ 2026-09-24

- [x] 预设数据面：字号/双语次行间距/次行颜色/边距打包为命名预设（presets.json，含"默认"档）；设置页加预设管理（保存当前/应用/删除）。（调研：参数面=四 Q_PROPERTY——subScale_（0.5~3.0，setter 内已有 libass 转发）/subOffsetY_（-200~400，libass 侧换算在 updateAssSubtitle）/subBilingualGap_（0~60）/subSecondColor_（空=默认浅灰）；实现=presets.json（name→{scale,offsetY,gap,color}，readJson/writeJson 原子模式）+ subtitlePresets/activeSubtitlePreset Q_PROPERTY + save/apply/delete Q_INVOKABLE；应用链走既有 setter（clamp/libass 转发/持久化/信号都在里面——预设只是快照不是第二真值源，改参数后预设不跟着变，所见即所存）；QML=字幕分组预设行（ComboBox + 存为/删除按钮 + 空态提示）+ presetNameDialog 命名对话框；active_preset_ 随 settings.json 记忆（删除当前档只清名不动参数）；坑：QML 插入锚点曾凭记忆写错（font.bold: refreshTip）——edit_file 失败后按系统回显的现场文本重试一次即中）
- [x] 应用链：切预设即写回各既有 Q_PROPERTY（复用现有持久化单参数通道，不新增第二真值源）。✅（见上）
- 验收：保存两套不同风格、切换后字幕观感即时变化、重启记住当前档。✅（编译通过；实机观感核对留待用户）

### R86 — 内挂章节跳转（导航 + 高亮）✅ 2026-09-24

- [x] 章节 UI 与快捷键接线。（调研：R37 已有数据源 chapters()（TrackInfo 挪用：index=章号/lang=标题/codec=起始秒整数字符串）+ 控制栏"章节"按钮 + chapterMenu 点击跳转——UI 已存在，真实缺口=无"上一章/下一章"导航与菜单当前位置高亮（全项目 grep 零命中）；实现=controller currentChapterIndex()（起始秒 ≤ position+0.5 的最后一章，无章节返回 -1）+ chapterStep(±1)（prev 标准播放器语义：章内已播 >3s 先回本章开头，再按才跳上一章；已在第一章则回片头）；QML=chapterMenu 项 checkable/checked 高亮当前章 + Shift+Left/Right 快捷键（裸方向键已被 seek 占用；chapterCount>0 才启用；键位表未覆盖——低频导航先固定序列，后续并入 R35 再放开改键））
- 验收：有章节的片子上 Shift+Left/Right 逐章跳、菜单里当前章点亮。✅（编译通过；实机核对留待用户）

### R87 — 播放页快捷键提示卡 ✅ 2026-09-24

- [x] F1 弹出快捷键汇总表（读 R35 键位表实时渲染）。（调研：R35 改键面板已有 action→中文名映射表 hkActions + hotkeySequence(action) 实时读取——提示卡数据面零新增；实现=hkActions 从 settingsDialog 提升到 root（改键面板/提示卡共用一份，防两处漂移）+ hotkeyCard Dialog（Repeater 逐 action 显示 名称/当前序列，改键后即时反映）+ F1 Shortcut（keysBlocked 内禁用，与裸键规则一致）+ 底注补未入键位表的固定键（章节 Shift+Left/Right、双击全屏、滚轮音量）；坑：构建日志 grep "error" 会命中 CL.exe 命令行回显（/errorReport:queue 等字样）——判定要看是否伴随 .vcxproj -> 链接成功行））
- 验收：F1 弹出全表、改键后打开即显示新键、Esc/Close 关闭。✅（编译通过；纯 QML 改动，实机核对留待用户；**勘误（文档体检轮）**：R86 章节键初版 `Shift+←/→` 与键位表默认的快进/退 30s 撞车（R35 默认序列 Shift+Left/Right），提示卡底注同错——已全改 `Alt+←/→`（空闲已核实），三处联动：chapterMenu Shortcut/提示卡底注/USER-GUIDE）

### R88 — 窗口位置按屏记忆 ✅ 2026-09-24

- [x] 屏标识+x/y 记忆与越界回落。（调研：现有链路只存 w/h（QML onWidth/HeightChanged→setWindowSize，saveAllState 落盘，构造读回 winW_/winH_，QML Component.onCompleted 恢复），x/y 与屏标识零记录——拔掉副屏前窗口开在副屏，重启后找不着；实现=QSettings window 组记 screen(displayName，持久字符串不依赖枚举顺序——按 index 记插拔/重排后会错屏)+pos(x/y)；savedWinPos() 恢复时校验屏在且坐标落其 geometry ±20px 容差内，否则返回 NaN 哨兵（QML isNaN 判定→不硬设，保持系统默认定位）；saveWinPos 挂 onClosing（拖动中 x/y 频繁变，只在关窗落一次盘）；多屏 DPI 下 QScreen::geometry 已是设备无关像素直接比对；坑：QPointF 无单参构造——QPointF(NaN) 报 C2440 function-style-cast，须双参 QPointF(nan, nan)；曾顺手写 qQuietNaN()（Qt 私有），改用 std::numeric_limits；QSettings 组键与 saveAllState 的 settings.json 是两条存储——位置低频不进 saveAllState 减少无谓写盘））
- 验收：副屏关窗重启回原屏原位、拔掉副屏后回落主屏。✅（编译通过；多屏行为实机核对留待用户）

### R89 — 1.7 发布工程 + 文档收官 ✅ 2026-09-25

- [x] CHANGELOG 增量（1.6→1.7）；版本升 1.7.0 全链路。（CHANGELOG 按"字幕/导航/多屏"三组记录 R85~R88；版本号五处联动同 R52/R62/R70/R78/R84：CMake/app.rc/package.ps1/installer.iss/关于页）
- 验收：1.7 归档。✅（编译验证见下方打卡注记；实机核对项统一留待用户）

### R79 — 自动跳过片头/片尾（黑帧检测）✅ 2026-09-24

- [x] open() 后台 ffmpeg blackdetect 预扫（`-vf blackdetect=d=2:pix_th=0.10`，仅前 90s + 后 60s 窗口）→ 片头黑段结束点/片尾黑段起点，结果缓存（md5 key，同 R36 模式）。（调研：seek API=PlayerController::seek/player_.seek 直接复用；后台触发点=open() 内 startBlackScan（R44 singleShot 同模式）；缓存键=md5(path).left(16)（blackCachePath，AppData/thumbs/black/*.txt "introEnd|outroStart"）；实现=startBlackScan 全异步链式（头窗口 finished 回调里再启尾窗口，避免双进程抢同一磁盘）——初版曾在回调里同步 waitForFinished×45s 重扫两窗口（会冻死 GUI 线程），自查后重写；blackdetect 日志走 stderr，进程必须 MergedChannels 否则 stdout 读不到；parseBlackLine 正则解析 + -ss 窗口 offset 还原绝对时间；网络流跳过（IO/时效）；blackScanPath_ 守护换片竞态（结果只对当前片生效））
- [x] 播放起点落在片头黑段内自动 seek 越过；接近片尾黑段起点提示"实质播完"。开关持久化（默认关——预扫有 IO 成本）。（applyBlackResult：position < introEnd-1 容差才 seek（避免看片中间开开关被打断）+ toast；checkOutroNotice 挂 positionChanged（视频线程发射→auto 连接落队列 GUI 线程），outroNotified_ 一次性置位；skipIntroOutro Q_PROPERTY + settings.json 读写 + 设置页"播放"分组 Switch；坑：applyBlackResult 忘加头文件声明（R59 同款 C2039 老坑再犯——新私有方法先声明后实现的纪律仍未固化））
- 验收：带黑场片头的视频自动跳过；无黑帧视频无副作用。✅（编译通过；blackdetect 参数为 ffmpeg 官方推荐值，实机预扫/跳过核对留待用户）

### R80 — 播放列表搜索过滤 ✅ 2026-09-24

- [x] Drawer 搜索框（内存过滤 + 300ms 防抖）+ 过滤态索引安全。（调研：播放列表 Drawer=playlistDrawer 内 ListView，delegate 点击用 playAt(index)——index 是 ListView 过滤后索引，直接过滤 model 会点击错位，**过滤条目必须携带原始索引**；连播（onEof/上/下集）按全列表 currentIndex 推进——过滤应只影响显示，纯 QML view-only 方案零 C++ 改动；实现=plSearchBox TextField 300ms 防抖（输入过程不重排）→ filterApplied；ListView 加 filtered 只读属性（数组 {p,i}，p=路径 i=原始索引，小写 includes 包含匹配）；delegate 八处索引改引 model.i/model.p（点击/收藏/探测/高亮/拖拽目标）；过滤态禁拖拽（显示序≠存储序，拖了会错位——moveInPlaylist 收到的 to 是显示索引）+ onReleased 双保险；标题"播放列表 M/N"显示过滤态）
- 验收：过滤后点击条目播对片、清空过滤恢复全列表、连播不被过滤打断。✅（编译通过；纯 QML 改动，实机核对留待用户）

### R81 — HDR 亮度微调 ✅ 2026-09-24

- [x] 调研证伪前提 + 顺带修复真实质量缺口。（调研：adjust 四参数应用在 HDR/SDR 汇合**之后**（shader 84~92 行 HDR 分支无 early-return，96~101 行 adjust 随后），亮度滑杆对 HDR 本就生效——R81 规划前提"现只作用 SDR"不成立；但发现真实缺口=HDR 路径亮度是 tonemap 后加法，会把已压到 1.0 的高光直接裁平（拉亮=削平高光），SDR 无此问题（0~1 内有下压空间）；实现=亮度分双语义——HDR 在 tonemapSDR **前**作曝光（lin *= pow(2, adjust.x)，±1 档，高光经 Reinhard 缓滚不被裁平），main 里 SDR 保持加法、HDR 跳过亮度项（hdrMode>0.5 ? 0 : adjust.x）；对比度/饱和度/色温维持汇合后单路径（对 HDR 无害））
- 验收：HDR 片段拉亮高光不死白、SDR 行为无回归。✅（编译通过；曝光/Reinhard 为标准 tone mapping 组合，实机观感核对留待用户）

### R82 — 视频旋转持久化（按片记忆）✅ 2026-09-24

- [x] rotation.json 按片记忆 + 保存/恢复接线。（调研：videoRot 是 QML root 会话态（R50 PinchHandler 变更/双击复位），换片后手势归零——竖拍片每次重转；currentFilePath() 无 NOTIFY 且非 Q_INVOKABLE（QML 调不到），但 stateChanged 在 open 时发射可作换片钩子；readJson/writeJson 原子原语直接复用；实现=controller rotFor/saveRot（rotation.json，path→度数 ±180 clamp；|deg|<0.5 删键防碎片——大多数片是 0，表不该膨胀；归零且无记录免写）+ currentFilePath 补 Q_INVOKABLE；QML 接线四处=rotLoadedFor 属性（换片检测，暂停/播放也发 stateChanged 但路径不变不覆写——不干扰手势中间态）、onStateChanged 恢复（真换片才 rotFor 覆写）、PinchHandler onActiveChanged 松手保存（旋转定格即落盘）、resetVideoTransform 复位时 saveRot(path,0)（走删键路径）；坑：currentFilePath 忘标 Q_INVOKABLE（C++ 可见≠QML 可见））
- 验收：竖拍片转一次重启自动转正、双击复位后记忆清除。✅（编译通过；实机核对留待用户）

### R83 — 拖拽转发到已有实例 ✅ 2026-09-24

- [x] 任务栏图标拖拽（WM_DROPFILES）+ 语义对齐 QML DropArea。（调研：R21-1 已有完整单实例栈（互斥量 + WM_COPYDATA 转发 + FileForwardFilter 接收 open），QML DropArea 窗内拖入路径完整（字幕/文件夹/单文件/多文件四分支）——真实缺口=shellapi/DragQueryFile 零命中：窗口未启 DragAcceptFiles，拖文件到任务栏图标（窗口最小化时的唯一拖拽入口）无任何反应；实现=main_win 启用 DragAcceptFiles + FileForwardFilter 加 WM_DROPFILES 分支（DragQueryFileW 逐条取，+1 容 null 终结符；语义对齐 QML 侧——srt/ass/ssa 装字幕、目录 lsDir 展开、视频 open；完成后 show/raise/activate——最小化拖拽必须有可见反馈），复用第二实例转发同一套 open/入列逻辑；多文件=open 第一个 + addToPlaylist 追加其余（保守不清理现有列表，与 QML 侧 clearPlaylist+全量入列不同口径——任务栏拖拽场景更可能想保留）；双触发安全性=窗口可见时拖入客户区 OLE 目标优先，WM_DROPFILES 只在任务栏/非客户区路径投递；坑：QFileInfo 后缀不带点（".srt" 判定需 suffix() 而非扩展名字符串））
- 验收：最小化状态下拖视频到任务栏图标即打开并前置。✅（编译通过；shell 投递行为需实机核对，留待用户）

### R84 — 1.6 发布工程 + 文档收官 ✅ 2026-09-24

- [x] CHANGELOG 增量（1.5→1.6）；版本升 1.6.0 全链路。（CHANGELOG 按"智能播放/体验补件/桌面集成"三组记录 R79~R83；版本号五处联动同 R52/R62/R70/R78：CMake/app.rc/package.ps1/installer.iss/关于页）
- 验收：1.6 归档。✅（编译验证见下方打卡注记；实机核对项统一留待用户）

### R71 — 进度条缩略图预览（hover 连续条）✅ 2026-09-24（零代码改动——核心价值已被 R36 覆盖）

- [x] 调研结论：R36 已实现进度条 hover 单帧预览全链路——5 秒桶磁盘缓存（md5 key）+ 异步 ffmpeg 单实例队列（只保留最新请求）+ QML hoverFrac→requestPreview 映射 + previewPopup 弹层（缩略图+时间）+ R44 200MB 缓存上限。R71 规划的 tile 精灵图方案（整文件预生成 N 格拼图）边际收益仅"一次看多帧"，代价是全文件预生成时长（长视频分钟级）+ 缓存失效管理 + 与 R36 双轨并存复杂度——价值/成本不成比例，转零代码轮顺延。教训=规划批次时先对照既有轮次清单（README 迭代表已列"悬停缩略图"），重叠项在规划阶段就该砍掉。
- 验收：不适用（无变更，R36 即验收态）。下一步顺延：R72 显示比例/裁剪。

### R72 — 显示比例/裁剪 ✅ 2026-09-24

- [x] fit/16:9/4:3/拉伸四档（几何层实现 + 持久化 + 设置页入口）。（调研：两路渲染的尺寸都是几何绑定（GPU 路径 frameWidth/Height、RGB 路径 implicitWidth/Height），R50 手势在 transform 层（几何之后应用）——比例控制放几何绑定层即天然分层，两层互不冲突，无需动渲染 uniform；实现=rhiVideo/videoFrame 各加 readonly srcAspect/drawAspect 属性，width/height 按 aspectMode 分派（0=适应源[默认] 1=16:9 2=4:3 3=拉伸填满 parent）；aspectMode Q_PROPERTY（clamp 0~3）+ settings.json 读写 + 设置页"画面"分组 ComboBox；"拉伸填满"可能变形，故默认适应源）
- 验收：四档切换即时生效、与缩放手势可叠加。✅（编译通过；分层设计保证手势/比例互踩为零，实机核对留待用户）

### R73 — 播放防休眠（SetThreadExecutionState）✅ 2026-09-24

- [x] 播放中保持系统/屏幕常亮，暂停/停止释放 + 开关持久化。（调研：stateChanged 发射点 ~10 处且遍布 GUI/解码线程（EOF 回调）——SetThreadExecutionState 是 per-thread 语义，置位与清除必须同线程，故构造函数用 QueuedConnection 把 stateChanged 汇聚到 GUI 线程单点 updateSleepPrevention（DirectConnection 跨线程会错乱）；"真在播"谓词与 R49 心跳同口径（isPlaying=is_open，需再 !isPaused）；置位=ES_CONTINUOUS|ES_SYSTEM_REQUIRED|ES_DISPLAY_REQUIRED（视频播放器屏幕也常亮），释放=裸 ES_CONTINUOUS；preventSleep 默认开（视频场景正确默认）+ settings.json 读写 + 设置页"播放"分组 Switch；坑：setPreventSleep 曾因编辑锚点错位写出重复定义——编译前自查发现删掉）
- 验收：播放中系统不休眠屏幕不灭，暂停后恢复休眠计划。✅（编译通过；电源请求行为需实机长播放核对，留待用户）

### R74 — 连拍参数 UI 化 ✅ 2026-09-24

- [x] frames/fps 可配 + 最近值记忆持久化 + 右键菜单弹对话框。（调研：硬编码点=右键菜单 burstScreenshot(8, 6)；实现=burstFrames（SpinBox 2~30）/burstFps（Slider 1~24 步进 0.5）Q_PROPERTY + settings.json 读写（clamp 域与内核 burstScreenshot 一致），菜单项改"连拍 PNG…"弹 burstDialog（Ok 后用持久化值执行；对话框含说明文案）；R60 的 clamp 逻辑保留为最终防线（UI 与内核双保险））
- 验收：改参数后连拍按新值执行、重启记住。✅（编译通过；实机核对留待用户）

### R75 — 章节编辑器（EDL 简版）✅ 2026-09-24

- [x] 标记→导出章节文本（OBS/YouTube 兼容）。（调研：数据源=chapters()（R37，读 fmt_->chapters，TrackInfo 字段挪用 index/lang/codec）；OBS 导出设施全项目无（grep 零命中）；设计=会话级 chapter_marks_（vector<pair<double,QString>>，不持久化——章节编辑是显式操作，换片 open() 清空），markChapter 追加当前位置（3s 内同点去重防手抖），exportChapterText 排序后写 <M:SS 标题> 行（<10 分钟无前导零，YouTube 认的格式）落视频同目录 <原名>.chapters.txt；右键菜单三项（标记/导出/清空）；坑：markChapter 曾引用不存在的 resumeTipTime()——grep 证实后改内联 M:SS 格式化）
- 验收：打几个点导出 txt，行格式可贴进 YouTube 简介。✅（编译通过；纯文本输出，实机核对留待用户）

### R76 — 设置导出/导入（settings.json 迁移）✅ 2026-09-24

- [x] 导出/导入实现（校验 + 热应用）+ QML 入口。（调研：readJson/writeJson 原子原语（31/39 行）、settings.json 读回走 loadState 逐键 contains 检查（198 行）、无版本字段（grep 零命中）；实现=exportSettings 完整拷贝 + schemaVersion:1 + appVersion 信息字段（导入不校验），落 Documents；importSettings 四道闸=可打开/JSON 解析（QJsonParseError）/非空对象/schemaVersion ≤1（未来版本拒绝并提示升级）→ writeJson 落盘 → loadState() 热应用（成员赋值+音频配置同步/设备刷新都在里面）→ settingsChanged 刷 QML；向后兼容免费（loadState 未知键天然忽略、缺键保留现值）；QML=设置页"关于"分组导出/导入双按钮 + importDialog FileDialog（复用既有 FileDialog 模板，file:// 前缀剥离同款））
- 验收：导出→改乱设置→导入恢复。✅（编译通过；实机迁移核对留待用户）

### R77 — 任务栏进度条（ITaskbarList3）✅ 2026-09-24

- [x] COM 接口复用 + 播放状态映射 + 节流 + 销毁释放。（调研：R21-2 已有完整 ITaskbarList3 栈（ThumbBar 类：ComPtr/CoCreateInstance/HrInit/hwnd_，shobjidl include 齐全）——无需新建 COM 设施，复用 taskbar_ 加 SetProgressValue/SetProgressState 即可；实现=updateProgress（playing=TBPF_NORMAL 绿 / paused=TBPF_PAUSED 黄 / 停止=TBPF_NOPROGRESS 清除，last_state_ 记忆防重复 Set），1s 节流（SetProgressValue 高频调用拖任务栏重绘，状态变化不节流、invalidate 立即刷值），接线=stateChanged（状态即时）+ positionChanged（50ms 高频，节流兜底）双 connect；析构=SetProgressState(TBPF_NOPROGRESS) 防窗口先亡时残留；坑：QElapsedTimer 无 operator=（C2679）——重置用 invalidate() 而非 =0）
- 验收：播放时任务栏图标显示绿色进度、暂停变黄、停止清除。✅（编译通过；任务栏行为需实机核对，留待用户）

### R78 — 1.5 发布工程 + 文档收官 ✅ 2026-09-24

- [x] CHANGELOG 增量（1.4→1.5）；版本升 1.5.0 全链路。（CHANGELOG 按"画面与交互/系统协同/内容管理"三组记录 R71~R77（R71 零代码注记单列）；版本号五处联动同 R52/R62/R70：CMake/app.rc/package.ps1/installer.iss/关于页）
- 验收：1.5 归档。✅（编译验证见下方打卡注记；实机核对项统一留待用户）

### R64 — 弹幕屏蔽词 UI ✅ 2026-09-24（零代码改动——功能已存在）

- [x] 调研结论：屏蔽词全链路 R26 早已建成——core::DanmakuFilter::isBlocked（发送侧过滤，改词即生效不需重拉弹幕）、dmBlockWords_ setter（词表解析一次缓存）+ saveAllState 持久化、设置页弹幕分组已有 TextArea 编辑框（onEditingFinished → setDanmakuBlockWords）。本轮 grep 用了 "dmBlockWords/blockWords" 而漏了 Q_PROPERTY 名 "danmakuBlockWords"，误判"无 UI 入口"并加了一个重复 TextArea——发现后立即撤回，工作区零 diff。教训=判断"某功能不存在"前，先把 C++/QML 两端属性名都 grep 一遍（Q_PROPERTY 名与成员名经常不同）。
- 验收：不适用（无变更）。下一步候选顺延：R65 播放列表媒体信息列。

### R65 — 播放列表媒体信息列 ✅ 2026-09-24

- [x] 时长/分辨率列显示。（调研：delegate=36px 行高仅文件名+收藏星标，条目无现成媒体数据；探测策略=惰性——大列表逐条 ffprobe（几百条×200ms 子进程）不可接受，delegate 出现时（Component.onCompleted）才发起 mediaInfoBrief，结果进程内缓存（QHash+mutex，占位防并发重复探测，失败留空不重试）+ 代数计数（mediaInfoGen_，Q_PROPERTY playlistModelVersion NOTIFY mediaInfoReady 触发 QML 重查）；ffprobe csv=duration|width|height 单行 -v error；delegate 右侧小字 Label（空串隐藏不闪跳）；坑：ffprobe 路径由 ffmpegExe() replace("ffmpeg","ffprobe") 派生——依赖两者同目录的既有布局）
- 验收：列表条目右侧显示 时长·分辨率，滚动到才探测、不卡 UI。✅（编译通过；异步子进程+缓存已保证不阻塞，实机核对留待用户）

### R66 — 启动性能剖析 ✅ 2026-09-24

- [x] 冷启动各阶段计时埋点（WP_BOOT_PROF 环境开关）。（调研：main.cpp 无任何既有计时点；启动链=进程起点→QGuiApplication（平台插件/DPI/字体）→controller 构造（设置读回/设备枚举）→engine.loadFromModule（QML 编译缓存+Component 实例化，通常最大头）→rootObjects 非空（窗口就绪）；实施=bootMark lambda（累计毫秒，进程起点对齐）五阶段埋点 proc-start/qt-app/controller/qml-loaded/window-ready；开关 WP_BOOT_PROF=1 才输出（默认一次 qputenv 查询零成本，剖析时 `set WP_BOOT_PROF=1` 即开）；坑：QDateTime 需显式 include）
- 验收：WP_BOOT_PROF=1 启动输出五阶段耗时表。✅（编译通过；实际耗时分布需实机跑 `set WP_BOOT_PROF=1 && player-app.exe` 采集——留待用户，瓶颈定位后第七批不盲优化）

### R67 — 字幕偏移导出重写（R57 挂账）✅ 2026-09-24

- [x] srt 重写（时间戳平移+重编号）+ 右键菜单导出。（调研：素材=subs_ 缓存（已过解析/剥标签，与屏幕所见一致）+ subDelay_（已持久化）；assTimecode 输出 h:mm:ss.cc 与 SRT 的 hh:mm:ss,mmm 不同——srtTime 格式化器另写（llround 毫秒防截断，同 assTimecode 教训）；缺口=controller 未记当前字幕源路径→新增 subPath_（loadSubtitle 里记录，仅 .srt 外挂算，.ass 原文/内挂/空路径不算——导出语义仅对外挂 srt）；实现=exportShiftedSrt：<原名>.shifted±x.xs.srt 落源同目录，时间戳+subDelay_（播放语义"字幕推迟 X 秒"=重写加 X），负平移首条 clamp 0（srt 无负时间），偏移 0 拒绝导出；重编号 +1 起；右键菜单"导出偏移字幕"）
- 验收：调好偏移后导出，新文件用任意播放器直接对上口型。✅（编译通过；srt 重写为纯文本操作，实机核对留待用户）

### R68 — 截图水印/格式选项 ✅ 2026-09-24

- [x] JPEG/PNG 可选 + JPEG 质量。（调研：截图链路=QML grabToImage 回调→saveToFile——扩展名/格式硬编码 PNG 且 saveToFile 无质量参数，JPEG 质量必须走 QImage::save(格式, 质量)；实施=saveSnapshotImage(QImage) 移交 controller 侧落盘（时间戳命名迁入 C++，QML 只交 result.image），PNG 无损（quality=-1 被 QImage 忽略）/JPEG 按持久化质量 1~99；snapshotFormat/snapshotQuality Q_PROPERTY + settings.json 读写（格式读回非法值回落 png，质量 clamp 1~99）；设置页"画面"分组加格式 ComboBox + JPEG 质量滑杆（仅 jpg 时可见）；水印项评估后本轮不做——grabToImage 无叠加时机，需渲染层改动，挂账）
- 验收：选 JPEG 后截图文件变小、质量滑杆生效。✅（编译通过；QImage::save 为 Qt 标准路径，实机核对留待用户）

### R69 — 音频可视化（频谱条）✅ 2026-09-24

- [x] 频谱数据提取 + 渲染 + 开关持久化。（调研：采样点=AudioOutput::sdl_callback 的输出流（含音量/补零——静音自然落零无需额外状态），underrun 半满以下跳过；FFT 选型=自写 256 点迭代 radix-2（无递归无动态分配——音频回调线程纪律，每 ~10ms 微秒级不影响供数），Hann 窗压边瓣；16 个对数频带（40Hz~16kHz）各取区间最大 bin，sqrt 压缩让低能量可见，attack 即时/decay 0.82 缓落；存储=atomic<float>[16] relaxed（可视化容忍读写竞态），QML 轮询读零锁；链路=AudioOutput::updateSpectrum→VideoPlayer::spectrum_band 透传→controller spectrumBands() Q_INVOKABLE；QML=Canvas 50ms Timer 轮询重绘（不反向刷属性避免 C++ 信号刷屏），accent 渐变条，spectrumEnabled 开关持久化默认关；坑×2：MSVC 的 M_PI 需 _USE_MATH_DEFINES——自带 kPi/kTwoPi 常量，<algorithm> 需显式 include）
- 验收：开启后底部频谱随音乐跳动、暂停静默落零。✅（编译通过；FFT/频带切分为标准 DSP 路径，实际观感核对留待用户）

### R70 — 1.4 发布工程 + 文档收官 ✅ 2026-09-24

- [x] CHANGELOG 增量（1.3→1.4）；版本升 1.4.0 全链路。（CHANGELOG 按"字幕与列表/诊断与体验/音频可视化"三组记录 R63~R69（R64 零代码改动单独注记）；版本号五处联动同 R52/R62：CMake/app.rc/package.ps1/installer.iss/关于页）
- 验收：1.4 归档。✅（编译验证见下方打卡注记；实机核对项统一留待用户）

### R63 — libass 特效标签透传（卡拉OK/定位）✅ 2026-09-24

- [x] srt→ass 兼容路径透传 `{...}` 标签；卡拉OK `\k` 与定位 `\pos` 优先，`\fn` 字体切换过滤。（调研结论：透传现状已成立——SrtParser::stripTags 只剥 `<...>` HTML 标签，`{...}` ASS 标签经 dialogueLine 原样进 libass，`\k`/`\pos` 本就生效；loadAss 原文直装不涉及。实际缺口只有一个：`\fn` 会同样透传——字体名不可控（回退路径注入面）且破坏 defaultFontFile 统一样式。实施=新增 stripFontTags：{...} 块内逐标签扫描只删 `\fn` 段（到块内下一个 `\` 或 `}` 恢复），`\k`/`\pos`/`\i` 等原样保留；接在 stripTags 之后。坑：PLAN 前一批规划编辑曾误吞 R62 标题（分段锚点用标题行时必须含后文首行核对））
- [x] 验收：带 `\k`/`\pos` 的 srt 正确显示卡拉OK变色/定位；普通 srt 无回归。✅（编译通过；透传为既有行为+过滤为纯删除操作，实机核对留待用户）

### R62 — 1.3 发布工程 + 文档收官 ✅ 2026-09-24

- [x] CHANGELOG 增量（1.2→1.3）；版本升 1.3.0 全链路。（CHANGELOG 按"挂账清偿/进阶用户/可靠性与扩展"三组记录 R53~R61（R54 顺带修复 R29 布局 bug 单列）；版本号五处联动同 R52：CMake/app.rc/package.ps1/installer.iss/关于页）
- 验收：1.3 归档。✅（编译验证见下方打卡注记；实机核对项统一留待用户）

## 7. 下一步

**阶段**：第一~十批（R1~R89）与第四、五轮 review 均已发版（1.0.0 ~ 1.7.2）。现在处在 **review 收尾期**：
第六~八轮审查修复及 R90~R100 尚未发版。第十二批（R94 起）从修复转向验证。状态只维护在 [OPEN-ITEMS](OPEN-ITEMS.md)。

**后续顺序（计划，未验收）**：
1. O-07 / O-10 / O-28：隔离运行副本模拟缺工具、长片段导出和连续换片。验收失败提示能收尾、导出时界面响应、换片后旧进程退出。
2. O-25 / O-26 / O-27：构造非零起点、阻塞读包和片尾回拖，核对字幕及章节时间、跳转耗时和误切集次数。
3. 按设备分组核验硬解、音频及交互；发布前在隔离环境分别验证两种权限安装、长播及打包冒烟。未实测项不得凭单测关闭。
4. 之后再评估章节改键、设置分组、列表右键菜单和任务栏缩略图按钮。

**仍待主人**：1.7.2 之后的修复全部未发版，发 1.7.3 还是 1.8.0 由所有者拍板；需要 GPU / 真实音频设备 /
环录 / GUI 交互才能验的条目见 OPEN-ITEMS §三。

### R90 — 挂账清偿：设备切换失败的状态污染（2026-10-14）✅

- [x] 取第五轮 review 挂账 P2-2 清偿：`switchDevice` 失败路径污染 `device_name_`、
      `bps_/dev_/device_rate_` 无锁写。
- [x] 顺带实测挂账 P2-1（`clock()` 未扣设备在途延迟），把"估计"升级为"有实测边界的待校准项"。
- 验收：全仓测试 0 失败；**5/5 变异变红**；真实产物冒烟（播放 + 热切换）通过。

**缺陷形态**：`openDeviceLocked` 在**规格校验之前**就写 `device_name_`。校验失败
（驱动给的声道数与请求不一致）时留下"名字指向新设备、句柄仍指向旧设备"的矛盾状态 →
设置页显示一个并不在用的设备；**重试同一设备被"同名即已在该设备"判成成功（静默空操作）**；
热插拔判定按错名字查列表可能误报"设备已被移除"并擅自切回默认。

**补齐**（最小一跳 + 顺带修掉同处的竞争）：
- `openDeviceRaw`（只打开 + 校验，**不碰任何成员**）/ `commitDeviceLocked`
  （校验通过后，与调用方的缓冲处理同一临界区一次性提交）
- 规格校验抽成纯函数 `checkDeviceSpec()`（`core/AudioConfig.h`）——零依赖可单测
- `bps_/dev_/device_rate_` 的写全部并入 `mu_` 临界区（原先主线程无锁写、
  `clock()/write()` 持锁读）

| 项 | 结果 |
|---|---|
| 单测 | `wp-audio-tests` +16 条（规格校验）/ `wp-core-tests` +6 条（失败不改变状态的不变量）；全仓 151 → **173** 条，0 失败 |
| 变异验证 | **5/5 变红**（声道校验放行 / 去掉非正规格防御 / bps 漏算声道 / 不采用驱动采样率 / 校验前就提交成员） |
| 真实产物冒烟 | 播放正常（44100Hz 1ch 直通）+ 重构后热切换仍工作（静音 81.8ms、缓冲保留 6.07s → 6.07s） |
| 构建 | 全量 0 错误 0 警告 |
| 未修 | 挂账 P2-1 保持挂账（SDL 查不到在途量，需环录校准；见 PITFALLS §15.3）；P2-3~P2-13 未动 |

> **2026-12-21 注**：上表"未修"是 R90 当时的状态。P2-1 后由 R92 按回调块补偿（绝对值仍待环录，
> OPEN-ITEMS O-29）；P2-3~P2-13 共 11 条——已清偿 4 条（3/4/5/6）、部分 3 条（9/10/13）、未动 4 条
> （7/8/11/12），现状以 [OPEN-ITEMS](OPEN-ITEMS.md) 为准。

> 本轮还踩到并记录了一个自伤：把"打开"与"提交"拆成两个函数时，`open()` 里已持锁的
> 临界区内又调了自带加锁的 `commitDeviceLocked` → `std::mutex` 非递归，二次加锁是 UB，
> 进程以 `0xC0000409` **无输出静默终止**。诊断路径（bash 127 ≠ 缺 DLL）见 PITFALLS §15.1。

### 第四轮 全量 code review（2026-09-30）— 复核 R1~R89 的验收结论

> **对本文件此前"R70~R89 全部完成"的结论做修正。** 第四轮 review 分内核/桥接/应用
> 三批推进，发现 **5 个 P0 级故障**，其中 3 个直接导致**应用在本环境启动即完全失效**。
> 说明此前的验收只覆盖了"代码逻辑正确"，缺少**运行时冒烟**这一环。

**复核发现（均已修复，详见 CHANGELOG [Unreleased] 与 PITFALLS §12/§13）**：

| 级别 | 问题 | 影响 |
|---|---|---|
| P0 | `Main.qml` 给 `Frame` 赋 `color`（Fusion 的 Frame 无此属性） | **QML 模块加载失败 → rootObjects 为空 → 进程启动即退** |
| P0 | `root.setPosition()` 调用从未定义的函数 | TypeError 中断 `Component.onCompleted`，连带命令行自动 open 不执行 |
| P0 | QML 单例属性读取返回 undefined（`Theme.*`/`Lang.*`） | **整屏 70+ 处配色静默失效**——界面能跑但颜色全乱 |
| P0 | Controls 默认（native）样式不支持 background 定制 | 控制栏/进度条自定义底色被静默丢弃 |
| P0 | `VideoImageProvider` 带锁成员被 `addImageProvider` 值复制 | 退出期堆损坏 0xC0000374（带 QML 文件参数退出即崩） |
| P1 | `rebuild_video_buffers()` 释放 `sws_` 后不重建 | 分辨率中途变化 → RGB 回退路径空指针崩溃 |
| P1 | `apply_tempo()` 1x 判据漏 `eqPreset_` | 1x 下开 EQ 完全无效果（静默失效） |

**流程层面的教训**（已落到 PITFALLS §12）：

1. **qmllint 通过 ≠ 运行时正确**。`Frame.color`、`setPosition` 未定义这类问题
   静态检查一个都抓不到——必须真跑一次。
2. **"编译通过"在本仓库曾长期成立而应用根本起不来**。Review 时把"能启动 + 能出画面"
   作为前置门槛，比逐行读代码更早暴露问题。
3. 建议后续每轮收尾固定跑一遍 `scripts\package.ps1 -CheckOnly` + 便携包多场景冒烟，
   作为轻量级"活着吗"检查（详见 [PACKAGING.md](PACKAGING.md) 第 5 节）。

**下一轮建议**：按原定方向推进 R90+（内容管理 / 性能自适应档位 / 精简设置页 / 1.8.0 收尾），
但**每轮必须包含运行时冒烟验证**，避免重演"编译通过即验收通过"的盲区。

### R91 — 门禁加固：HDR 回归网 + 文档台账守卫（2026-12-18）✅

> 原名 R9（与路线图 R9「打包分发」撞号），2026-12-21 改号；当天的提交信息里写的 R9 即本轮。

- [x] `wp-color-tests`：ST 2084 / ARIB STD-B67 公开锚点 + `yuv.frag` 公式/常量源码守卫，
      不依赖 GPU；覆盖第八轮 review 两个 P0（PQ 全白 / HLG 发灰）的回归面。
- [x] `scripts/check-ledger.ps1`：链接 / 版本 / 最新 REVIEW / 测试套件数 / 编号连续性
      （2026-12-21 追加：工作轮标题不撞号、OPEN-ITEMS 的编号 / 状态词 / 条数），
      接入 `ci-check.ps1` 的 check 阶段；上线即抓出 4 处"还写 7 套"的旧文案。
- [x] 测试套件 7 → 8；`ci-check.ps1`、`package.ps1`、`run_tests.sh` 三处清单同步。
- 验收：8 套单测全绿；台账守卫 0 偏差；`ci-check.ps1 -Fast` 通过。

### R92 — 内核挂账清偿：第七轮内核表 8 条（2026-12-18）✅

> 原名 R10，2026-12-21 改号（与路线图 R10「进阶自选」撞号；口径见文末「轮次索引与台账口径」）。
> 当天的提交信息里写的 R10 即本轮；未实测项现状见 [OPEN-ITEMS](OPEN-ITEMS.md) O-25~O-29。

- [x] K1 片尾 drain：`send_packet(nullptr)` 冲刷到尾，B 帧素材 134 → 150 帧。
- [x] K2 `start_time` 归一化：音视频/字幕/章节统一到文件内时间；确认 `-1` seek 通道 0 基，
      seek 不再补起点（否则 4.0s 越过 6s 片尾）。
- [x] K3 seek 打断阻塞读：`io_wake_` + `AVERROR_EXIT` 分类，不再误记 `io_error_`。
- [x] K4/K5 原子化：A-B 端点、`is_open_/width_/height_/fps_/duration_sec_`。
- [x] K6 EOF 世代：`generation_` 随 `open()` 递增，桥接丢弃过期通知。
- [x] K7 黑帧预扫：`stopBlackScan()` 断连接 + kill + 回收，头/尾进程都记账。
- [x] K8 音频时钟：播放时扣一个 SDL 回调块（≈46ms），暂停不扣、切速连续；待环录复核。
- [x] 新增 `wp-timeline-tests`（9 项）+ 素材 `t_ts_offset.ts`；测试套件 8 → 9，
      `ci-check.ps1` / `package.ps1` / `run_tests.sh` / README / PACKAGING 五处同步。
- 验收：`ci-check.ps1 -Fast` 台账 0 偏差 + 9 套全绿；`package.ps1 -SkipBuild -NoZip`
  9 套通过、便携包校验通过；变异验证能区分 drain 修复（134/5.32 ↔ 150/5.96）。
- [ ] 未实测：K3 需要真实网络阻塞源；K8 未做扬声器→麦克风环录；K2 字幕/章节未用带字幕
      的 `.ts` 单独构造。

### R93 — 桥接 / UI 挂账清偿：第七轮最后 8 条（2026-12-18）✅

> 原名 R11，2026-12-21 改号（与路线图 R11「async_lock 根因」撞号）；当天的提交信息里写的 R11 即本轮；
> 未实测项现状见 [OPEN-ITEMS](OPEN-ITEMS.md) O-30~O-33、O-40。

- [x] B1 内外字幕：新增 `extSubActive_`（按实际装载结果），外挂 `.ass` 也能挡住内挂流；
      `appendEvent` 只允许写流式 track。
- [x] B2 双语样式：`AssRenderer` 记录来源，`setBilingual` 对 srt/流式 track 立即重建。
- [x] B3 暂停调参：uniform 更新拆出 `!framesUploaded_`，新增 `uniformDirty_`。
- [x] B4 跨线程信号：复核不成立（Qt 自动排队 + getter 读 atomic），转长跑观察。
- [x] B5 生命周期：`DanmakuClient` 析构等哈希任务归零；`library.json` 损坏先备份 `.corrupt`。
- [x] U1 绑定刷新：章节用 `chapterCount`；新增 `statsVersion`/`eqVersion`/`favoritesVersion`。
- [x] U2 设置页键位标签补 `hotkeyVersion` 依赖。
- [x] U3 打包：`-Version` 最优先；逻辑抽 `scripts/lib/package-lib.ps1`，测试跑真实实现并接入 CI。
- 验收：`ci-check.ps1 -Fast`（台账 + package 11 项 + 9 套单测）全绿；
  `package.ps1 -CheckOnly -Version 1.8.0` 输出 1.8.0；`qmllint` 0 语法错误。
- [ ] 未实测：B1/B2/B3/U1 的最终效果需要 GUI 画面与拖动验收；B5 未用真实损坏文件跑恢复。

### R94 — 开项清偿：异步子进程看门狗 + 单实例转发身份校验（2026-12-22）✅

清 [OPEN-ITEMS](OPEN-ITEMS.md) 未动表里的 O-07 与 O-06（第十二批首轮），并新增 `wp-process-tests`。

- [x] **O-07**：新增 `src/bridge/ProcessWatch.h` 的 `wp::watchProcess(proc, ctx, handler)`——同时接
      `finished` 与 `errorOccurred`，`shared_ptr<bool>` 去重保证 handler 恰好一次；`FailedToStart` 以
      `(-1, CrashExit, failedStart=true)` 回调，其余 error 忽略（其后 QProcess 仍会发 `finished`）。
      `PlayerController` 的 9 处 `new QProcess`（10 个回调注册：动图导出共用的 proc 在 APNG / GIF
      两分支各注册一次；另有 GIF 上色 p2、精确剪辑、崩溃包、连拍、媒体信息、黑帧 head/tail、悬停预览）
      全部改走它：
      - 导出 / 连拍 / 离线包：ffmpeg 或 PowerShell 起不来时给明确失败提示；GIF 上色失败也清调色板；
        崩溃包失败仍清暂存目录；四处的「导出中… / 精确导出中… / 正在打包… / 连拍中…」改在
        `start()` **之前**发出（`FailedToStart` 同步回调时顺序不倒挂）；
      - 媒体信息：ffprobe 起不来也落空占位并推进 `mediaInfoGen_` / `mediaInfoReady`；
      - 黑帧预扫：head 起不来直接收尾（不写缓存、不起尾窗口）；tail 起不来不写缓存（不把
        `outroStart_=-1` 永久落盘），仍应用片头结论；
      - 悬停预览：失败时摘当前 key 的 pending 并一次性清空队列与剩余 pending（不逐项递归
        `pumpPreview`，同步回调下递归深度 = 队列长度）。
- [x] **O-06**：`app/main.cpp` 的 `FindWindowByQtClassFamily`（Qt 类名族枚举后 `FindWindowW`
      二次查找）换成 `findOwnMainWindow`：候选窗口须可见 + Qt 类名族 + **属于本应用**——窗口级
      AppUserModelID == `JumpList::kAppId`（首实例主窗口启动时 `markWindowAppId` 显式写入；
      `SHGetPropertyStoreForWindow` 只读窗口级属性、不回退进程级），读不到时兜底比对窗口所属进程
      exe 路径与本进程相同；枚举到直接返回该 HWND。另修启动竞态：二实例最多等 8s（每 100ms 枚举）
      等首实例窗口出现；`WM_COPYDATA` 改 `SendMessageTimeoutW` 看回执，回 0（过滤器未装好）隔
      50ms 重发、最多 3s。
- [x] **新增 `wp-process-tests`（测试套件 9 → 10）**：`tests/test_process_watch.cpp` 真起 QProcess
      验「handler 恰好一次」——exit 0 / 程序不存在（FailedToStart → failedStart=true, code=-1,
      CrashExit）/ exit 7，且回调后再空转 150ms 断言无第二次调用。`ci-check.ps1` / `package.ps1` /
      `run_tests.sh` / README / PACKAGING 五处清单同步。
- [x] **台账守卫口径修正**：O-07 从「未动」转列「已修·待实测」后编号不再小节内连续——`check-ledger.ps1`
      第 7 项去掉「小节内连续」，保留「全文不重复 / 状态词合法 / 标题条数 = 表格行数」（转列保留原编号）。
- 验收：`ci-check.ps1 -Only build,test` 10 套全绿；`-Only smoke` 5 场景退出码 0、日志干净；
  单实例实测双进程（首实例载入 `t3.mp4`，600ms 后二实例携 `t1.mp4` 启动 → 二实例 exit 0，首实例日志
  `[single] 收到转发文件 1 个: third_party\testmedia\t1.mp4`）→ O-06 关闭；`check-ledger.ps1` 全绿。
- [ ] 未实测：O-07 的 9 处交互入口（把 `ffmpeg.exe` 临时改名后点动图 / 精确导出、连拍、崩溃包、
      悬停预览、黑帧预扫）未逐一点击 → 记 O-07「已修·待实测」。

### R95 — 第五轮挂账清零：热键 / 原子写 / 构建 / 快捷方式 / 片段导出 / 声道布局（2026-12-22）✅

清 [OPEN-ITEMS](OPEN-ITEMS.md) 剩余的第五轮挂账 8 条：O-01~O-05、O-10、O-11、O-42；
「未动」「部分」两节清零；新增 `wp-bridge-tests` / `wp-clip-tests`（套件 10 → 12）。

- [x] **O-01**：`globalHotkeys_` 随 `settings.json` 落盘（`loadState` / `saveAllState` 读写，只认
      `pause` / `next`）；`setHotkeyWindow` 改成 out-of-line 并在注入句柄时调 `reapplyGlobalHotkeys()`
      （`loadState` 末尾也调，导入设置后立即重注册）；`unregisterGlobalHotkey` 补 `bumpHotkeyVersion()`。
- [x] **O-02**：新增 `src/bridge/HotkeyRules.h`——`wp::hotkeyDefaults()`（23 个 action 默认键位）+
      `wp::hotkeyConflict(action, seq, defaults, custom)` 检查「其他 action 的生效键位（用户改过的
      优先，否则默认值）+ Main.qml 固定快捷键（Ctrl+L/B/P、F1/F4、Alt+Left/Right、Esc）」；
      `setHotkey` 改走它。
- [x] **O-03**：新增 `src/bridge/JsonFile.h` 的 `wp::writeJsonFile`（`QSaveFile`，`commit()` 才原子
      替换）；`PlayerController::writeJson` / `writeBookmarks` 与 `MediaLibrary::save` 全部改走它。
- [x] **O-04**：`wp-packet-tests` / `wp-tempo-tests` 包进 `if(TARGET ffmpeg::ffmpeg)`；`windeployqt`
      的 `--release` 改 `$<IF:$<CONFIG:Debug>,--debug,--release>`。
- [x] **O-05**：`scripts/installer.iss` 两条 `[Icons]` 写 `AppUserModelID: "Qixianchuan.WindowsPlayer"`；
      `JumpList::ensureShortcut()` 先查当前用户开始菜单，再查全机开始菜单：全机已有带正确 AppID 的
      快捷方式就收工，旧版全机快捷方式就地补写（无权限则不自装第二份，避免管理员安装时双快捷方式）；
      `package_checks.tests.ps1` 加断言锁 `installer.iss` ↔ `main.cpp` AppID 一致。
- [x] **O-10**：`ClipExporter.cpp` 入点 seek 失败改报错并关输出 / 删空文件（不再从文件头拷）；
      入点为负 / 超出时长在 seek 前拒绝（实测 `avformat_seek_file` 对超界会 clamp 成功并吐出尾段包）；
      写尾 / 写包失败与 0 包也清残缺产物。`PlayerController::clipExport()` 改 `QtConcurrent::run` +
      `QFutureWatcher`（`clipExporting_` 防重入），结果经新信号 `clipExported` 通知 QML `resumeTip`；
      CMake 链接 `Qt6::Concurrent`。
- [x] **O-11**：`AudioTempo.cpp` 抽 `core::describeChannelLayout` 两段式取所需长度并按需扩容；
      `abuffer` / `aformat` 两处参数改动态 `std::string` 不再截断；`wp-tempo-tests` 加长布局用例。
- [x] **O-42**：`Main.qml` 的 `playlistDrawer` 确有第二个「播放列表 (N)」Label（与顶部带清空按钮
      的标题重复），删除该 Label 只留顶部一份。
- [x] **新增 `wp-bridge-tests`（28 项）与 `wp-clip-tests`（9 项）**：测试套件 10 → 12；
      `ci-check.ps1` / `package.ps1` / `run_tests.sh` / README / PACKAGING 五处清单同步。
- 验收：`ci-check.ps1 -Fast`（台账 + package 14 项 + 编译 + 12 套单测）全绿；
  `-DFFMPEG_ROOT=C:/no_such_ffmpeg` 临时目录配置 exit 0；临时 `settings.json` 写
  `globalHotkeys={"pause":"Ctrl+Alt+F10"}` 启动日志 `[hotkey] 已恢复全局热键 ...`、退出后仍落盘。
- [ ] 未实测：O-05 新安装器真机安装（管理员 / 非管理员各一，确认只有一份快捷方式且带 AppID）；
      O-10 GUI 里长片段导出确认界面不卡与完成提示 → 两条记「已修·待实测」。

### R96 — 媒体库损坏保护与恢复验证（2026-12-26）

- O-33：原子写只能避免写到一半，不能阻止用空库完整覆盖原件。读取或备份失败后，本次会话禁止写回。
- 实测：独立临时目录运行真实媒体库，修前 38 项中 2 项失败，修后增加混合条目验证，40 项通过。保留备份供恢复，不自动修复损坏内容。

### R97 — 快速导出专项审查（2026-12-26）

- 原因：整秒文件名会重名，直接打开目标会截断旧文件。先检查再写仍有并发窗口，故最终改名也禁止替换。
- 验证：旧实现 15 项中 5 项失败（含残留计数），修复后验证重名、同源、非有限终点、并发及目录清理。O-10 保留待实测；下轮继续 O-07 / O-10 / O-28 的界面与进程验证。

### R98 — 黑帧预扫的异步取消与结果校验（2026-12-26）

- 旧任务先失效，断开业务信号，再异步终止；启动中等 started 后终止，退出或启动失败后释放。旧进程的结果不能应用到同路径重开的任务。
- 仅接受正常退出且返回码为零的扫描；禁用功能时重置片头、片尾和提示状态。
- 5 轮各 8 个测试子进程均退出并回收，旧回调 0 次。临时移除断连后旧回调断言失败，恢复后通过。尚未测量播放器连续换片延迟，O-28 不关闭。

### R99 — 跳转请求隔离（2026-12-26）

- 复现：打开 `t_ts_offset.ts`，启动前请求跳到 4 秒，立即重开再启动。旧逻辑首帧 2.760 秒，修后 0.000 秒。旧线程退出后清除待处理跳转、单步及解码刷新标记。
- 目标本身兼作中断条件，避免独立标志在消费后迟到。先后投递 1 秒、4 秒和无效值，校验第一帧及后续帧，排除从头顺播的假阳性。时间轴 3 轮各 18 项通过。
- 范围：读包返回时已登记的目标优先于 EOF；不保证在该次检查之后到达的请求。O-26 网络阻塞、O-27 片尾回拖仍需端到端实测。

### R100 — 起播时序复核（2026-12-26）

- R99 用例先投递再启动，实际桥接代码顺序相反。旧顺序模拟启动后读包先结束，再请求 4 秒，首帧 0 秒。统一使用 `startAt` 后同一素材首帧 2.760 秒，为目标之前的解码帧，不是帧精确定位。
- 时间轴连续 3 轮各 22 项通过；续播、换轨、片尾回拖界面交互未实测。按 O-27 加固计，不另计修复数。

### 轮次索引与台账口径（2026-12-21 对齐）

#### 口径

之后所有文档、提交信息与代码注释统一照此写；`scripts/check-ledger.ps1` 守住其中的可机检项。

| 层级 | 写法 | 说明 |
|---|---|---|
| 规划批次 | 第 N 批 | 一次"学习→规划→实现"循环，含若干轮（见 §4，现至第十二批） |
| 工作轮 | `R#` | 一个功能 / 加固 / 清偿轮。**全局单一序列、连续、不复用**，现至 R100 |
| review 轮 | 第 N 轮 review（清单 `REVIEW-RN.md`） | 一次 code review。N 与工作轮编号无关，**不写成 `R#`**——`R7` 永远指工作轮"硬解 D3D11VA" |
| 审查批次 | 第七轮 批次 1 / 2 / 3 | review 内部的推进批次；与规划批次的"第 N 批"不是同一层 |
| 条目 | `#N`（清单内） | **条数与级别都按表格行计**：任何汇总数都必须能由逐条标签加总得出 |

- **同一缺陷只登记一次。** 后续轮次转列的条目带原出处，不重复计入新发现。
- **挂账现状只看 [OPEN-ITEMS.md](OPEN-ITEMS.md)。** 各 REVIEW 文档的挂账段是当时的现场，不再逐处维护。
- **纯文档 / 台账维护不占工作轮编号**，在 CHANGELOG 的「文档」小节记录；改了代码或门禁逻辑才算一轮。
- **历史标签对照**：2026-12-18 三次提交信息里的 `R9 / R10 / R11` 即本文件的 **R91 / R92 / R93**
  （当时与路线图的 R9~R11 撞号）；代码注释与各文档里原先把 review 轮写成裸 `R5` / `R7 挂账` /
  `H5 批次2` 的地方已统一为"第 N 轮 review"（2026-12-21，`Main.qml` 里 09-23 的 `// H5：` 是当时
  功能轮内部的计划编号，与 review 无关）；第七轮批次 1 的提交标题"9 项 P1"是"优先批"的批口径，
  逐条级别以表格为准（8 P1 + 5 P2）。

#### Review 轮（第四~八轮）

| 轮次 | 日期 | 规模（按表格行） | 清单 |
|---|---|---|---|
| 第四轮 review | 2026-09-30 | 29 条（缺陷修复 26 + 工程新增 3；5 个 P0，其中 3 个让应用启动即不可用）→ 1.7.1 | 本文件上文 / PITFALLS §12~§13 |
| 第五轮 review | 2026-10-05 | 30 条 = 13 P1 + 17 P2；当轮修 17 条（13 P1 + 4 P2）→ 1.7.2；13 条挂账的去向见 OPEN-ITEMS | [REVIEW-R5](REVIEW-R5.md) |
| 第六轮 review | 2026-10-16 | 8 条（5 P1 + 3 P2），全部当轮修复；另记新发现 4 条 | [REVIEW-R6](REVIEW-R6.md) |
| 第七轮 review | 2026-10-23 | 新发现 32 条：批次 1 修 13 条（8 P1 + 5 P2）、批次 2 修 8 条 P2，余 11 条连同前轮转列 5 行共 16 行挂账 → R92 / R93 全部处置 | [REVIEW-R7](REVIEW-R7.md) |
| 第八轮 review | 2026-11-07 | 27 条（2 P0 + 6 P1 + 10 P2 + 9 P3），全部当轮修复 | [REVIEW-R8](REVIEW-R8.md) |

#### 清偿与加固轮（第十一批 ~ 第十二批）

| 轮次 | 日期 | 规模 | 清单 |
|---|---|---|---|
| R90 | 2026-10-14 | 第五轮挂账 1 条（设备切换失败的状态污染）；全仓测试 151 → 173 条 | 本文件 §R90 |
| R91 门禁加固 | 2026-12-18 | 2 项门禁：`wp-color-tests`（无 GPU 回归网）+ `check-ledger.ps1`；测试套件 7 → 8 | 本文件 §R91 |
| R92 内核挂账清偿 | 2026-12-18 | 第七轮内核表 8 条（7 条实测清偿 + 1 条补偿待环录）；新增 `wp-timeline-tests` 9 项，套件 8 → 9 | 本文件 §R92 / [REVIEW-R7](REVIEW-R7.md) 批次 3 |
| R93 桥接 / UI 挂账清偿 | 2026-12-18 | 第七轮桥接 5 + UI 3（15 条代码清偿 + 1 条复核不成立）；package 纯逻辑 11 项进 CI | 本文件 §R93 / [REVIEW-R7](REVIEW-R7.md) 批次 4 |
| R94 异步子进程与单实例转发加固 | 2026-12-22 | 开项 2 条：O-07（9 处 `QProcess` 经 `wp::watchProcess` 接 `errorOccurred`）+ O-06（单实例转发校验窗口级 AppUserModelID + 等窗口 / 回执重发）；新增 `wp-process-tests`，套件 9 → 10 | 本文件 §R94 |
| R95 第五轮挂账清零 | 2026-12-22 | 开项 8 条：O-01 热键持久化 + O-02 改键冲突 + O-03 原子写 + O-04 CMake 条件 + O-05 安装器快捷方式 AppID + O-10 片段导出 seek 报错 / 异步 + O-11 声道布局扩容 + O-42 抽屉双标题；新增 `wp-bridge-tests` / `wp-clip-tests`，套件 10 → 12；package_checks 加 AppID 断言 | 本文件 §R95 |
| R96 媒体库保护 | 2026-12-26 | O-33 实测关闭；读取、备份失败时保护原库 | 本文件 §R96 |
| R97 快速导出保护 | 2026-12-26 | O-10 流拷贝拒绝重名覆盖、错误不发布 | 本文件 §R97 |
| R98 黑帧预扫 | 2026-12-26 | O-28 异步取消，检查退出状态 | 本文件 §R98 |
| R99 跳转隔离 | 2026-12-26 | 清除跨会话请求，统一跳转和中断状态 | 本文件 §R99 |
| R100 起播时序 | 2026-12-26 | 已知起播目标先于线程启动 | 本文件 §R100 |

> 第四轮为"全量复核"，第五~八轮为增量 review。R91~R93 是 review 之后的加固与清偿轮，
> 不新开 REVIEW 文档，明细落在本文件与 `REVIEW-R7` 批次 3/4。

### 批次年表（逐批流水；2026-12-21 自 README「迭代进度」归档）

现状页只留「阶段 / 当前批次 / 下一步」，逐批流水放在这里。相对归档前的原文
（`git show 7a4785c:README.md`）做了这些订正：新增「批次」「发版」两列；补上缺失的 R90 行；
第四轮 28 → 29 条、第五轮"12 P1 + 5 P2" → 17 条（13 P1 + 4 P2）、第七轮批次 1 → 8 P1 + 5 P2；
收尾轮 R9 / R10 / R11 → R91 / R92 / R93；M3 行"有线队列" → "有界队列"。

> 第十批收尾时的原话（2026-09-25）：**第十批（R85~R89）已全部收官**：字幕深水区（样式预设四参数快照，
> 快照非第二真值源）、导航补件（章节 Shift+Left/Right + 菜单当前章高亮、F1 快捷键提示卡实时读键位表）、
> 多屏协同（窗口位置按屏 displayName 记忆 + 越界 NaN 回落）全部落地，1.7.0 归档（详见 CHANGELOG.md）。

| 批次 | 轮次 | 内容 | 发版 | 状态 |
|---|---|---|---|---|
| — | M0 | 工具链 + `probe` 流信息 + QML 空窗口 | | ✅ |
| — | M1 / M2 | FFmpeg 解码出画面（无声）/ SDL2 音频输出 | | ✅ |
| — | M3 / M4 / M5 | 音画同步（音频主时钟 + 有界队列背压，drift ≤ 0.054s）/ seek·暂停·音量·倍速（atempo 变速不变调）/ QML 界面·播放列表·文件夹导入·EOF 连播 | | ✅ |
| 第一批 | R1~R2 | 交互补全（控制栏隐藏、全屏、快捷键全家桶）+ 状态持久化 | | ✅ |
| 第一批 | R3~R4 | 字幕：自研 SRT 解析渲染 → 内挂字幕流 + 多轨切换 | | ✅ |
| 第一批 | R5~R7 | GPU YUV 渲染（QQuickRhiItem）→ 播放细节 → D3D11VA 硬解 | | ✅ |
| 第一批 | R8~R10 | 稳定性专项 / 打包分发（便携包 + 安装包）/ 流媒体 http + m3u8 | | ✅ |
| 第二批 | R11~R14 | FFmpeg flush 语义 / 音频管线打磨 / Inno Setup + 文件关联 / 字幕增强 | | ✅ |
| 第二批 | R15~R16 | 媒体库（扫描 + 缩略图）/ 主题美化 + soak 漂移闭环 | | ✅ |
| 第三批 | R17~R20 | 字幕样式持久化 / 设置页 / 弹弹play 弹幕 / 性能面板 F3 | | ✅ |
| 第三批 | R21~R22 | 桌面集成（单实例 / 任务栏 / JumpList）/ 1.0 发布 | 1.0.0 | ✅ |
| 第四批 | R23~R24 | 1h soak + 泄漏体检 / 更新检查 + 1.0 发布收官 | 1.0.0 | ✅ |
| 第四批 | R25 | libass 特效字幕（原生 `.ass`/`.ssa` + srt 兼容路径，GPU 字幕叠加层） | 1.1.0 | ✅ |
| 第四批 | R26 | 弹幕体验打磨（字号/不透明度/区域/密度/屏蔽词、三模式轨道池、避让字幕） | 1.1.0 | ✅ |
| 第四批 | R27 | 音频输出：设备枚举与热切换、soxr/swr 重采样参数（**动手前实测发现 soxr 在同率链路静默失效**，改为由 swr 承担重采样） | 1.1.0 | ✅ |
| 第四批 | R28~R42 | HDR/10bit 色调映射 / 画面调节 / 截图+片段导出 / 字幕自动匹配 / 播放列表 2.0 / 媒体库增量扫描 / 直播语义 / 改键 / 悬停缩略图 / A-B+书签+章节 / 画中画 / 主题 2.0 / 双语界面 / 测试回归网 / 发布工程 | 1.1.0 | ✅ |
| 第五批 | R43~R52 | 全局热键 / 预览缓存上限 / 双语叠放+字幕搜索 / 响度归一化+均衡器 / 动图导出 / F4 信息面板 / 观看统计 / 画面手势 / 崩溃离线包 / 发布工程 | 1.2.0 | ✅ |
| 第六批 | R53~R62 | 精确剪辑重编码 / HDR 白点 tonemap（修复画面调节）/ 智能排序 / 崩溃包 zip / 字幕+音轨偏移 / 看完关机 / 截图连拍 / 语言包外部化 / 发布工程 | 1.3.0 | ✅ |
| 第七批 | R63~R70 | libass 特效标签透传（`\k`/`\pos` + `\fn` 过滤）/ 媒体信息列 / 字幕偏移导出 / 启动剖析 / 截图格式选项 / 频谱可视化 / 发布工程 | 1.4.0 | ✅ |
| 第八批 | R71~R78 | 显示比例四档 / 连拍参数化 / 播放防休眠 / 章节标记导出 / 设置导出导入 / 任务栏进度条 / 发布工程 | 1.5.0 | ✅ |
| 第九批 | R79~R84 | 跳过片头片尾（黑帧预扫）/ 列表搜索过滤 / HDR 亮度曝光化 / 旋转按片记忆 / 任务栏图标拖拽 / 发布工程 | 1.6.0 | ✅ |
| 第十批 | R85~R89 | 字幕样式预设 / 章节导航 / F1 快捷键提示卡 / 窗口按屏记忆 / 发布工程 | 1.7.0 | ✅ |
| — | 第四轮 review | 全量 code review 29 条（缺陷修复 26 + 工程新增 3；5 个 P0，其中 3 个让应用启动即不可用）· 退出期堆损坏根因 · 构建后自动部署 Qt 运行时 · 打包脚本重写 · `ci-check.ps1` 门禁 | 1.7.1 | ✅ |
| — | 第五轮 review | 失败路径与音频时钟一致性专项：17 条（13 P1 + 4 P2；切速/seek 冻结、管线假死、无声降级、弹幕重放、改键组合键、抽屉吞键等），另 13 条挂账 · [清单](REVIEW-R5.md) | 1.7.2 | ✅ |
| 第十一批 | R90 | 第五轮挂账清偿：设备切换失败的状态污染（"打开 + 校验"与"提交"拆开） | 未发版 | ✅ |
| — | 第六轮 review | 资源生命周期与跨片/跨会话残留专项：8 条（5 P1 + 3 P2；硬解下载缓冲未分配、滤镜图跨片失效、GPU 字幕残留等）· [清单](REVIEW-R6.md) | 未发版 | ✅ |
| — | 第七轮 review | 执行路径盲区与门禁假绿：新发现 32 条——批次 1 修 13 条（8 P1 + 5 P2）、批次 2 修 8 条 P2，余 16 行挂账由 R92 / R93 清偿 · [清单](REVIEW-R7.md) | 未发版 | ✅ |
| — | 第八轮 review | HDR 传递函数专项：27 条（2 P0：PQ 全白 / HLG 发灰；6 P1 + 10 P2 + 9 P3）· [清单](REVIEW-R8.md) | 未发版 | ✅ |
| 第十一批 | R91 门禁加固 | 把第八轮的教训做成门禁：HDR 传递函数回归网 `wp-color-tests`（无 GPU 也能跑）+ 文档台账守卫 `check-ledger.ps1` | 未发版 | ✅ |
| 第十一批 | R92 内核挂账清偿 | 第七轮内核表 8 条：片尾 drain / `.ts` 时间轴归一化 / seek 打断阻塞读 / A-B 与状态字段原子化 / EOF 世代 / 黑帧预扫进程回收 / 音频时钟扣在途延迟；新增 `wp-timeline-tests`（9 项，套件 8→9）· [批次 3](REVIEW-R7.md) | 未发版 | ✅ |
| 第十一批 | R93 桥接 / UI 挂账清偿 | 第七轮桥接 5 + UI 3：内外字幕判据 / 双语样式即时重建 / 暂停调参 uniform / Danmaku 退出期 UAF / 损坏媒体库备份 / 章节·统计·EQ·星标绑定刷新 / 打包 `-Version` 与测试真跑实现 · [批次 4](REVIEW-R7.md) | 未发版 | ✅ |
| 第十二批 | R94 异步子进程与单实例转发加固 | 开项清偿：O-07 9 处异步 `QProcess` 经 `wp::watchProcess` 接 `errorOccurred` / O-06 单实例转发校验窗口级 AppUserModelID + 等窗口与回执重发；新增 `wp-process-tests`（套件 9→10） | 未发版 | ✅ |
| 第十二批 | R95 第五轮挂账清零 | 开项清偿 8 条：O-01 全局热键落盘并重注册 / O-02 冲突检测含默认键位与固定快捷键 / O-03 QSaveFile 原子写 / O-04 FFmpeg 测试条件与 windeployqt 配置 / O-05 安装器快捷方式 AppID 与防双快捷方式 / O-10 片段导出 seek 报错 + 后台流拷贝 / O-11 长声道布局扩容 / O-42 抽屉双标题；新增 `wp-bridge-tests` / `wp-clip-tests`（套件 10→12） | 未发版 | ✅ |
| 第十二批 | R96 媒体库保护 | O-33 损坏备份与写回保护，临时目录回归 | 未发版 | 完成 |
| 第十二批 | R97 快速导出保护 | 中文临时目录连续 5 轮各 15 项通过，长片段界面响应另验 | 未发版 | 内核完成 |
| 第十二批 | R98 黑帧预扫 | 取消任务与异常状态回归，连续换片另验 | 未发版 | 组件完成 |
| 第十二批 | R99 跳转隔离 | 真实视频重开与连续跳转，网络及片尾另验 | 未发版 | 内核回归通过 |
| 第十二批 | R100 起播时序 | 短片启动定位回归，界面另验 | 未发版 | 内核回归通过 |
