<!-- HERO -->
<p align="center">
  <img src="assets/banner.svg" alt="windows-player" width="100%" />
</p>

<div align="center">

### ▶ windows-player — 自研内核的 Windows 本地视频播放器

> **C++20 + Qt 6.8 (QML) + FFmpeg + SDL2**。解码、音视频同步、GPU 渲染、多线程全部自己写，Qt 只做界面层 —— 一个把播放器当系统性工程来做的学习项目。

![C++20](https://img.shields.io/badge/C%2B%2B20-MSVC-00599C?style=flat-square&logo=cplusplus&logoColor=white)
![Qt 6.8](https://img.shields.io/badge/Qt-6.8.3-41CD52?style=flat-square&logo=qt&logoColor=white)
![FFmpeg](https://img.shields.io/badge/FFmpeg-Core-007808?style=flat-square&logo=ffmpeg&logoColor=white)
![SDL2](https://img.shields.io/badge/SDL2-Audio-FFA500?style=flat-square)
![Tests](https://img.shields.io/badge/Tests-12%20suites%20green-10B981?style=flat-square&logo=cmake&logoColor=white)
![Version](https://img.shields.io/badge/Release-v1.7.2-38BDF8?style=flat-square)

[⚡ 快速开始](#-快速开始) · [🎬 能力一览](#-能力一览) · [📊 状态速览](#-状态速览) · [📖 完整文档](#-完整文档原样保留)

</div>

## ⚡ 快速开始

```powershell
# 直接跑打包版（自带 Qt / FFmpeg / SDL2 运行时）
dist\windows-player-1.7.2-portable\player-app.exe "D:\video\某片.mkv"

# 或从源码构建（VS2022 + CMake 3.24+）
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target player-app

# 提交前自查门禁（约 1 分钟：环境体检 + 编译 + 12 套单元测试）
powershell -ExecutionPolicy Bypass -File scripts\ci-check.ps1 -Fast
```

## 🎬 能力一览

| 模块 | 做了什么 |
|---|---|
| 🖥️ **画面** | **GPU YUV 渲染**（QQuickRhiItem + shader）· **D3D11VA 硬解**（可关、失败回退软解）· 逐帧前进/后退 · 全屏 |
| 🔊 **声音** | SDL2 输出、设备热切换不断播 · 音量/静音 · **倍速 0.25~4.0（atempo 变速不变调）** |
| 📝 **字幕与弹幕** | 内挂多轨 / 外挂 SRT 拖入、字号/延迟/位置可调 · 弹弹play API 匹配（前 16MB hash）+ 弹幕时间轴叠加 |
| 📚 **播放与库** | 本地文件/目录/网络流（http、m3u8）· 播放列表连播与续播记忆 · 媒体库缩略图网格 · 单实例转发 · 任务栏缩略图 & JumpList |
| 🛡️ **工程门禁** | `ci-check.ps1` 真跑一次应用、同时查退出码与 stderr QML 错误；12 套单元测试 + 文档台账守卫 + 1h soak / 泄漏体检 |

## 📊 状态速览

| `v1.7.2` | `R100` | `79` | `12` | `Qt 6.8.3` |
|---|---|---|---|---|
| 已发布（2026-10-05）| 主干推进轮次（2026-12-26） | 主干领先修复条数（未发版） | 单元测试套件（0 失败） | 界面框架 LTS |

> 文档入口：[用户手册](docs/USER-GUIDE.md) · [打包发布](docs/PACKAGING.md) · [调试手册](docs/DEBUGGING.md) · [踩坑集](docs/PITFALLS.md) · [架构](docs/ARCHITECTURE.md) · [挂账唯一来源 OPEN-ITEMS](docs/OPEN-ITEMS.md)

---

<details>
<summary>📖 完整文档（原样保留：文档导航、现在能做什么、路线图、技术栈、目录结构、构建与测试、参考）</summary>

# windows-player

Windows 本地视频播放器，**C++20 + Qt(QML) + FFmpeg 自研内核**，学习优先项目——解码、音视频同步、渲染、多线程全部自己写，Qt 只做界面层。

> 当前状态：**1.7.2 已发布（2026-10-05）· 第十二批推进至 R100（2026-12-26）· 主干领先 79 条修复 + 5 项门禁，未发版** · Qt 6.8.3 · 12 套单元测试 · 0 失败

**当前版本 1.7.2**（2026-10-05 发布，第五轮 review 修复版）。此后的第六~八轮 review 与清偿轮
R90~R100 都已进主干、**尚未发版**——现在处在哪个阶段、下一步做什么见下方[路线图](#路线图)；
还没关闭的条目只见 [docs/OPEN-ITEMS.md](docs/OPEN-ITEMS.md)（挂账唯一来源）。功能清单见
[CHANGELOG](CHANGELOG.md)，最新一份 REVIEW 清单见 [docs/REVIEW-R8.md](docs/REVIEW-R8.md)，
轮次编号口径见 [docs/PLAN.md](docs/PLAN.md) §7。

## 文档导航

| 我想… | 看这份 |
|---|---|
| **打包发布**（环境准备、依赖安装、打包流程、产物验证、报错排查）、CI 流水线 | [docs/PACKAGING.md](docs/PACKAGING.md) |
| **用这个播放器**（快捷键、设置项、各功能怎么用、故障速查） | [docs/USER-GUIDE.md](docs/USER-GUIDE.md) |
| **改代码 / 排查问题**（构建、诊断日志、自动化钩子、soak、崩溃定位） | [docs/DEBUGGING.md](docs/DEBUGGING.md) |
| **避开已知的坑**（线程铁律、FFmpeg/Qt/构建踩坑、各轮教训索引） | [docs/PITFALLS.md](docs/PITFALLS.md) |
| **理解分层与线程模型** | [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) |
| **看迭代规划与每轮验收标准** | [docs/PLAN.md](docs/PLAN.md) |
| **接手 / 找活干**（哪些缺陷还没关、哪些修了没实测、发版欠账——挂账唯一来源） | [docs/OPEN-ITEMS.md](docs/OPEN-ITEMS.md) |
| **看稳定性结论**（1h soak + 泄漏体检） | [docs/SOAK-R23.md](docs/SOAK-R23.md) |

## 现在能做什么

| 分类 | 能力 |
|---|---|
| 播放 | 本地文件 / 整目录入列 / 网络流（http、m3u8）/ 播放列表连播与循环 / 最近播放 / **续播记忆** |
| 画面 | **GPU YUV 渲染**（QQuickRhiItem + shader）、**D3D11VA 硬解**（可关、失败自动回退软解）、逐帧前进/后退、控制栏自动隐藏、全屏 |
| 声音 | SDL2 输出、软件音量 + 静音、**倍速 0.25~4.0（atempo 变速不变调）**、内挂音轨切换 |
| 字幕 | 内挂多轨切换、外挂 SRT（拖入）、字号 / 延迟 / 垂直位置可调 |
| 弹幕 | 弹弹play API 匹配（文件前 16MB hash）+ 时间轴叠加 |
| 列表与库 | 播放列表抽屉、媒体库（目录扫描 + 缩略图网格 + 点击续播） |
| 桌面集成 | 单实例（第二次启动转发文件）、任务栏缩略图按钮、JumpList 最近播放、安装包温和文件关联 |
| 工具 | 性能面板（F3）、截图（S）、设置页（Ctrl+,）、启动时更新检查 |

## 快速开始

```powershell
# 直接用打包好的版本（推荐，自带 Qt/FFmpeg/SDL2 运行时）
dist\windows-player-1.7.2-portable\player-app.exe "D:\video\某片.mkv"
# 或装安装包（含"打开方式"关联）
dist\windows-player-1.7.2-setup.exe

# 从源码跑（构建时已自动部署 Qt 运行时，直接双击 exe 即可）
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target player-app
build\Release\player-app.exe "D:\video\某片.mkv"

# 一次性安装提交门禁（装完每次 commit 自动跑上面这条）
powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1

# 提交前自查（约 1 分钟：环境体检 + 台账守卫 + 编译 + 12 个单元测试）
powershell -ExecutionPolicy Bypass -File scripts\ci-check.ps1 -Fast

# 完整门禁（追加打包校验 + 便携包多场景冒烟）
powershell -ExecutionPolicy Bypass -File scripts\ci-check.ps1
```

拖文件/文件夹进窗口也能打开；快捷键与设置见 [USER-GUIDE](docs/USER-GUIDE.md)。

> **为什么需要 ci-check**：编译通过 ≠ 应用能跑。第四轮 review 发现 4 个 P0 级
> 故障会让 QML 模块加载失败、进程启动即退，而编译与 qmllint 全程零告警。
> `ci-check.ps1` 就是那道"必须真跑一次"的门禁 —— 它同时检查**退出码**与
> **stderr 里的 QML 错误**，能抓住"跑起来了但功能不对"（如配色静默失效、
> 附加属性附着失败）。
>
> 装上 `install-hooks.ps1` 后，每次 `git commit` 会自动跑它的一半（约 1 分钟）。
> 不通过就拦下提交 —— 让"编译过"不再等于"能跑"。详见
> [PITFALLS §12](docs/PITFALLS.md)。

## 路线图

**阶段**：内核与界面（M0~M5）→ 第一~三批 R1~R22 出 1.0.0 → 第四~十批 R23~R89 出 1.1.0~1.7.0 →
第四、五轮 review 出 1.7.1、1.7.2（[第五轮清单](docs/REVIEW-R5.md)），以上都已发版。现在处在 **review 收尾期**：第六~八轮 review
的修复与清偿轮 R90~R100 已进主干，发版前仍需实测。

- **R100 起播时序**：续播、读包结束后回拖及切轨恢复位置先登记目标再启动，避免短片跳转请求无人消费。
- **R99 跳转隔离**：重开不再继承上一会话尚未执行的跳转，保留主动续播。
- **R98 黑帧预扫**：换片或关闭功能时异步取消，异常退出不缓存；连续换片仍待界面实测。
- **R97 快速导出保护**：流拷贝重名拒绝覆盖，同目录临时文件写完并关闭后才发布。长片段界面响应仍待实测。
- **R96 媒体库保护**：O-33 实测关闭。损坏文件按 `.corrupt`、`.corrupt.1` 顺序保留；读取或备份失败时，本次会话不保存媒体库改动。

**当前批次**（第十二批，R94 起，2026-12-22 开工；逐轮明细见 [PLAN.md §7](docs/PLAN.md)）：

- **R95 第五轮挂账清零**：**O-01** 全局热键随 `settings.json` 落盘并在窗口就绪 / 导入设置后
  重注册；**O-02** 改键冲突检测改查「其他 action 生效键位（含默认值）+ 固定快捷键」；
  **O-03** `writeJson` / `writeBookmarks` / `MediaLibrary::save` 改 `QSaveFile` 原子替换；
  **O-04** FFmpeg 测试目标包进 `TARGET ffmpeg::ffmpeg`、windeployqt 按配置选 `--debug/--release`；
  **O-05** 安装器快捷方式写 `AppUserModelID`、`ensureShortcut` 不再在全机安装时自装第二份；
  **O-10** 片段流拷贝入点 seek 失败如实报错 + 清残缺输出，导出改 `QtConcurrent` 后台执行；
  **O-11** 长声道布局描述按需扩容不截断；**O-42** 删除播放列表抽屉重复的第二个标题。
  新增 `wp-bridge-tests` / `wp-clip-tests`（套件 10 → 12），`package_checks` 锁
  `installer.iss` ↔ `main.cpp` 的 AppID 一致。
- **R94 异步子进程与单实例转发加固**：**O-07** `PlayerController` 9 处异步 `QProcess` 统一经
  `wp::watchProcess` 接 `errorOccurred`——ffmpeg 起不来（`FailedToStart` 不发 `finished`）时导出 /
  媒体信息 / 黑帧预扫 / 悬停预览不再卡死；**O-06** 单实例转发只认带本应用窗口级
  AppUserModelID（或同 exe）的窗口，并等首实例窗口就绪 + 按回执重发；新增 `wp-process-tests`
  用真 `QProcess` 验「回调恰好一次」。

**上一批**（第十一批，R90~R93，2026-10-14 ~ 12-18，已收官；逐轮明细见 [PLAN.md §7](docs/PLAN.md)）：

- **R90 设备状态提交**：音频设备切换失败不再污染设备名——"打开 + 校验"与"提交"拆开，5/5 变异变红。
- **R91 门禁加固**：HDR 传递函数回归网 `wp-color-tests`（无 GPU 也能跑）+ 文档台账守卫 `check-ledger.ps1`。
- **R92 内核挂账清偿**：第七轮内核表 8 条——片尾 drain、`.ts` 时间轴归一化、seek 打断阻塞读、
  A-B 与状态字段原子化、EOF 世代、黑帧预扫进程回收、音频时钟扣在途延迟；新增 `wp-timeline-tests`。
- **R93 桥接 / UI 挂账清偿**：第七轮最后 8 条——内外字幕判据、双语样式即时重建、暂停调参、
  Danmaku 退出期 UAF、损坏媒体库备份、绑定刷新、打包脚本。
- 同期进主干的还有第六~八轮 review 的 68 条修复（[第六轮](docs/REVIEW-R6.md) / [第七轮](docs/REVIEW-R7.md) /
  [第八轮](docs/REVIEW-R8.md)；三轮共登记 71 条、去重 70 条，余 1 条仍开（O-41）、1 条复核不成立，账目见
  [OPEN-ITEMS §五](docs/OPEN-ITEMS.md)），其中第八轮的两个 P0（HDR PQ 全白 / HLG 发灰）影响最大。

**下一步**（开项账本：[docs/OPEN-ITEMS.md](docs/OPEN-ITEMS.md)；原候选方向见 [PLAN.md §7](docs/PLAN.md)）：

- **未动 0 条 / 部分 0 条**：第五轮 13 条挂账在 R90~R95 清零（12 条已修/关闭 + O-29 待环录校准）。
- **已修·待实测 16 条**：缺的是 GPU、真实音频设备、网络阻塞源、GUI 交互这类自动化给不了的条件，
  发版前先把本机能验的过一遍（R95 新增 O-05 安装器真机安装、O-10 GUI 长片段导出不卡界面）。
- **观察 2 条**：O-40（跨线程信号，复核不成立）、O-41（ffmpeg 外部崩溃后 `finished` 假设待实证）。
- **后续候选**：章节快捷键并入 R35 键位表、设置页分组导航瘦身、播放列表右键菜单、
  任务栏缩略图按钮、1.8 发布。

**仍待主人**（逐条见 [OPEN-ITEMS §五](docs/OPEN-ITEMS.md)）：

- **发版**：1.7.2 之后的修复全部未发版——发 1.7.3 还是直接 1.8.0，由所有者拍板。
- **真机验收**：HDR 与硬解路径、音频时钟的环录校准、GUI 绑定刷新，清单在 OPEN-ITEMS §三。

〔历史〕旧「迭代进度」的逐批清单（M0 ~ R93，含发版对应）在订正计数与轮号后归档为
[PLAN.md §7「批次年表」](docs/PLAN.md)；订正前的原文见 `git show 7a4785c:README.md`，不再当作当前待办。

## 技术栈

- **C++20 / MSVC (VS2022) / CMake 3.24+**
- **Qt 6.8 LTS**（Qt Quick/QML 界面 + `QQuickRhiItem` GPU 渲染，不使用 QtMultimedia）
- **FFmpeg**（avformat / avcodec / swscale / swresample / avfilter）
- **SDL2**（音频输出；R27 起设备可选、可热切换不断播）
- **libsoxr**（可选高质量重采样器，R27 接入 `swresample` 的 `resampler=soxr`；
  同率直通链路上它不会参与——实测依据与 CPU 对照见 [PITFALLS](docs/PITFALLS.md) §8.1，
  基准工具 `src/tools/swr_bench.cpp`）
- **Inno Setup**（安装包）、**libass 0.17.5**（`.ass`/`.ssa` 特效字幕 + srt 兼容路径，
  R25 已落地；运行时依赖链的获取与导入库重建见
  [scripts/fetch-libass-runtime.ps1](scripts/fetch-libass-runtime.ps1)，坑位见
  [PITFALLS](docs/PITFALLS.md) §6）

## 目录结构

```
windows-player/
├── app/                    # 界面层：main.cpp（装配 + Windows 集成）+ qml/Main.qml（全部 UI）
├── src/core/               # 播放内核（纯 C++，不含 Qt 头，可命令行驱动）
│   ├── VideoPlayer         # 三线程管线 + 同步策略 + 硬解/字幕流/seek/倍速
│   ├── AudioOutput         # SDL2 设备 + 环形缓冲 + 音频主时钟
│   ├── AudioTempo          # atempo 变速链（变速不变调）
│   ├── PacketQueue         # 有界 packet 队列（背压）
│   └── SrtParser           # 自研 SRT 解析
├── src/bridge/             # 桥接层：PlayerController / VideoRhiItem(GPU YUV)
│                           #   DanmakuClient(弹幕) / MediaLibrary(媒体库) / UpdateChecker
├── src/tools/probe.cpp     # 流信息查看工具
├── tests/                  # 12 套单元测试（core / audio / packet / tempo / srt / ass / danmaku / color / timeline / process / bridge / clip）
├── scripts/                # ci-check.ps1(门禁) fetch-deps.ps1(依赖) package.ps1(打包) installer.iss(安装包) + soak/泄漏体检 runner
├── docs/                   # 本目录：用户手册 / 调试手册 / 踩坑集 / 架构 / 规划 / 开项账本 / soak
└── third_party/            # FFmpeg / Qt / SDL2 开发包 + 复现用测试素材（不入库）
└── .workflow/               # CI 流水线定义
```

## 构建与测试

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release                          # probe + player-app

# 单元测试（EXCLUDE_FROM_ALL，必须显式指定 target，否则不会重建）
cmake --build build --config Release --target wp-core-tests   # 倍速时钟契约（SDL dummy，免声卡）
cmake --build build --config Release --target wp-srt-tests    # SRT 解析
$env:SDL_AUDIODRIVER="dummy"; build\Release\wp-core-tests.exe

# 打包（→ dist\windows-player-<版本>-portable + .zip）
#   一条命令搞定：环境体检 → 构建 → 跑单元测试 → 部署 Qt 运行时 → 组装 → 校验
# 常用参数：-SkipBuild 跳过编译 / -NoZip 不压缩 / -Installer 出安装包
#           -CheckOnly 只体检 / -Manual 导出等价的手工分步命令
powershell -ExecutionPolicy Bypass -File scripts\package.ps1
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -Help
```

完整打包流程（含环境准备、依赖下载、产物验证、报错排查）见 **[docs/PACKAGING.md](docs/PACKAGING.md)**。

依赖获取（第三方包不入库）：FFmpeg 用 BtbN/FFmpeg-Builds 的 `win64-lgpl-shared` 解压到
`third_party/ffmpeg/`；Qt 用 `aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 --archives qtbase qtdeclarative -O third_party/qt`；SDL2 解压到 `third_party/sdl2/`；
libass 用 `scripts\fetch-libass-runtime.ps1`。

> 详细的构建坑（`/utf-8`、`EXCLUDE_FROM_ALL`、MSBuild 环境变量重名）与验证钩子全集见 [DEBUGGING.md](docs/DEBUGGING.md)。

## 参考

- 学习资料与开源参考项目清单（ffplay.c、Dranger 教程、mpv 源码等）：[PLAN.md](docs/PLAN.md) 第 6 节
- 每轮任务与验收标准：[PLAN.md](docs/PLAN.md) 第 4 节
</details>

<p align="center">▶ DECODE · SYNC · RENDER · 编译通过 ≠ 应用能跑，所以每次真跑一次</p>
