# windows-player

Windows 本地视频播放器，**C++20 + Qt(QML) + FFmpeg 自研内核**，学习优先项目——解码、音视频同步、渲染、多线程全部自己写，Qt 只做界面层。

**当前版本 1.7.2**（2026-10-05 发布）—— 第五轮 review 修复版；R6~R10 的修复与加固已进主干，**尚未发版**。
1.7.1 修掉了 1.7.0 自身的 4 个 P0 级启动故障；1.7.2 专攻**失败路径与音频时钟
一致性**：倍速切换/大幅 seek 后的画面冻结、损坏文件导致的管线假死、无音频
设备时视频也打不开、换片后旧弹幕重放、改键绑不上组合键、媒体库抽屉吞按键等
12 项 P1。最新一轮 R8 修掉 HDR 传递函数 2 个 P0（PQ 全白 / HLG 发灰）；R9 把这两类
教训做成门禁，R10 清偿了 R7 内核表 8 条挂账（片尾丢帧 / `.ts` 时间轴 / seek 打断等），
R11 清掉桥接/UI 剩余 8 条（内外字幕叠画 / 双语样式 / 暂停调参 / 绑定刷新 / 打包脚本）。
功能清单见 [CHANGELOG](CHANGELOG.md)，最新一份 REVIEW 清单见
[docs/REVIEW-R8.md](docs/REVIEW-R8.md)（R9/R10 为收尾批次，明细见
[docs/PLAN.md](docs/PLAN.md) 与 REVIEW-R7 批次 3），迭代历史见 [docs/PLAN.md](docs/PLAN.md)

## 文档导航

| 我想… | 看这份 |
|---|---|
| **打包发布**（环境准备、依赖安装、打包流程、产物验证、报错排查）、CI 流水线 | [docs/PACKAGING.md](docs/PACKAGING.md) |
| **用这个播放器**（快捷键、设置项、各功能怎么用、故障速查） | [docs/USER-GUIDE.md](docs/USER-GUIDE.md) |
| **改代码 / 排查问题**（构建、诊断日志、自动化钩子、soak、崩溃定位） | [docs/DEBUGGING.md](docs/DEBUGGING.md) |
| **避开已知的坑**（线程铁律、FFmpeg/Qt/构建踩坑、待修清单） | [docs/PITFALLS.md](docs/PITFALLS.md) |
| **理解分层与线程模型** | [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) |
| **看迭代规划与每轮验收标准** | [docs/PLAN.md](docs/PLAN.md) |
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

# 提交前自查（约 1 分钟：环境体检 + 台账守卫 + 编译 + 9 个单元测试）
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

## 迭代进度

| 阶段 | 内容 | 状态 |
|---|---|---|
| M0 | 工具链 + `probe` 流信息 + QML 空窗口 | ✅ |
| M1 / M2 | FFmpeg 解码出画面（无声）/ SDL2 音频输出 | ✅ |
| M3 | 音画同步（音频主时钟 + 有线队列背压），drift ≤ 0.054s | ✅ |
| M4 | seek / 暂停 / 音量 / 倍速（atempo 变速不变调） | ✅ |
| M5 | QML 界面 / 播放列表 / 文件夹导入 / EOF 连播 | ✅ |
| R1~R2 | 交互补全（控制栏隐藏、全屏、快捷键全家桶）+ 状态持久化 | ✅ |
| R3~R4 | 字幕：自研 SRT 解析渲染 → 内挂字幕流 + 多轨切换 | ✅ |
| R5~R7 | GPU YUV 渲染（QQuickRhiItem）→ 播放细节 → D3D11VA 硬解 | ✅ |
| R8~R10 | 稳定性专项 / 打包分发（便携包 + 安装包）/ 流媒体 http + m3u8 | ✅ |
| R11~R14 | FFmpeg flush 语义 / 音频管线打磨 / Inno Setup + 文件关联 / 字幕增强 | ✅ |
| R15~R17 | 媒体库（扫描 + 缩略图）/ 主题美化 + soak 漂移闭环 / 字幕样式持久化 | ✅ |
| R18~R20 | 设置页 / 弹弹play 弹幕 / 性能面板 F3 | ✅ |
| R21~R24 | 桌面集成（单实例 / 任务栏 / JumpList）/ 长跑崩溃根因 / 1h soak + 泄漏体检 / 更新检查 + 1.0 发布 | ✅ |
| R25 | libass 特效字幕（原生 `.ass`/`.ssa` + srt 兼容路径，GPU 字幕叠加层） | ✅ |
| R26 | 弹幕体验打磨（字号/不透明度/区域/密度/屏蔽词、三模式轨道池、避让字幕） | ✅ |
| R27 | 音频输出：设备枚举与热切换、soxr/swr 重采样参数（**动手前实测发现 soxr 在同率链路静默失效**，改为由 swr 承担重采样） | ✅ |
| R28~R42 | HDR/10bit 色调映射 / 画面调节 / 截图+片段导出 / 字幕自动匹配 / 播放列表 2.0 / 媒体库增量扫描 / 直播语义 / 改键 / 悬停缩略图 / A-B+书签+章节 / 画中画 / 主题 2.0 / 双语界面 / 测试回归网 / 1.1 发布 | ✅ |
| R43~R52 | 全局热键 / 预览缓存上限 / 双语叠放+字幕搜索 / 响度归一化+均衡器 / 动图导出 / F4 信息面板 / 观看统计 / 画面手势 / 崩溃离线包 / 1.2 发布 | ✅ |
| R53~R62 | 精确剪辑重编码 / HDR 白点 tonemap（修复画面调节）/ 智能排序 / 崩溃包 zip / 字幕+音轨偏移 / 看完关机 / 截图连拍 / 语言包外部化 / 1.3 发布 | ✅ |
| R63~R70 | libass 特效标签透传（\k/\pos + \fn 过滤）/ 媒体信息列 / 字幕偏移导出 / 启动剖析 / 截图格式选项 / 频谱可视化 / 1.4 发布 | ✅ |
| R71~R78 | 显示比例四档 / 连拍参数化 / 播放防休眠 / 章节标记导出 / 设置导出导入 / 任务栏进度条 / 1.5 发布 | ✅ |
| R79~R84 | 跳过片头片尾（黑帧预扫）/ 列表搜索过滤 / HDR 亮度曝光化 / 旋转按片记忆 / 任务栏图标拖拽 / 1.6 发布 | ✅ |
| R85~R89 | 字幕样式预设 / 章节导航 / F1 快捷键提示卡 / 窗口按屏记忆 / 1.7 发布 | ✅ |
| 第四轮 review | 全量 code review 28 项修复（含 4 个启动即退的 P0）· 退出期堆损坏根因 · 构建后自动部署 Qt 运行时 · 打包脚本重写 · `ci-check.ps1` 门禁 | ✅ |
| 第五轮 review | 失败路径与音频时钟一致性专项：12 项 P1（切速/seek 冻结、管线假死、无声降级、弹幕重放、改键组合键、抽屉吞键等）· [清单](docs/REVIEW-R5.md) | ✅ |
| 第六轮 review | 资源生命周期与跨片/跨会话残留专项：5 项 P1 + 3 项 P2（硬解下载缓冲未分配、滤镜图跨片失效、GPU 字幕残留等）· [清单](docs/REVIEW-R6.md) | ✅ |
| 第七轮 review | 执行路径盲区与门禁假绿：批次 1 13 条（9 P1 + 4 P2）+ 批次 2 8 条 P2；批次 2 后仍挂 16 条（15 未动 + 1 部分修复）· [清单](docs/REVIEW-R7.md) | ✅ |
| 第八轮 review | HDR 传递函数专项：2 项 P0（PQ 全白 / HLG 发灰）+ 6 P1 + 19 项 P2/P3（含 2 条文档），共 27 条 · [清单](docs/REVIEW-R8.md) | ✅ |
| R9 门禁加固 | 把 R8 的教训变成门禁：HDR 传递函数回归网 `wp-color-tests`（无 GPU 也能跑）+ 文档台账守卫 `check-ledger.ps1` | ✅ |
| R10 内核挂账清偿 | R7 内核表 8 条：片尾 drain / `.ts` 时间轴归一化 / seek 打断阻塞读 / A-B 与状态字段原子化 / EOF 世代 / 黑帧预扫进程回收 / 音频时钟扣在途延迟；新增 `wp-timeline-tests`（9 项，测试 8→9）· [批次 3](docs/REVIEW-R7.md) | ✅ |
| R11 桥接/UI 挂账清偿 | R7 桥接 5 + UI 3：内外字幕判据 / 双语样式即时重建 / 暂停调参 uniform / Danmaku 退出期 UAF / 损坏媒体库备份 / 章节·统计·EQ·星标绑定刷新 / 打包 `-Version` 与测试真跑实现 · [批次 4](docs/REVIEW-R7.md) | ✅ |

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
├── tests/                  # 9 套单元测试（core / audio / packet / tempo / srt / ass / danmaku / color / timeline）
├── scripts/                # ci-check.ps1(门禁) fetch-deps.ps1(依赖) package.ps1(打包) installer.iss(安装包) + soak/泄漏体检 runner
├── docs/                   # 本目录：用户手册 / 调试手册 / 踩坑集 / 架构 / 规划 / soak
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
