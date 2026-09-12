# windows-player

Windows 本地视频播放器，**C++ + Qt(QML) + FFmpeg 自研内核**，学习优先项目——解码、音视频同步、渲染、多线程全部自己写，Qt 只做界面层。

> 完整的选型分析与迭代规划见 [docs/PLAN.md](docs/PLAN.md)。

## 当前进度

**M0 技术预研阶段** — 工具链搭建 + `probe` 流信息工具。

| 里程碑 | 内容 | 状态 |
|---|---|---|
| M0 | 环境 + probe 读流信息 + QML 空窗口 | ✅ 完成（2026-09-12） |
| M1 | FFmpeg 解码出画面（无声） | ✅ 完成（2026-09-12） |
| M2 | SDL2 音频输出 | ✅ 完成（2026-09-12） |
| M3 | 音视频同步（音频主时钟 + 线程队列） | ✅ 完成（2026-09-12，drift≤0.054s） |
| M4 | seek / 暂停 / 倍速 | ✅ 完成（2026-09-12，atempo 变速不变调；实测 2x 内容时钟 2.01×） |
| M5 | 完整 QML 界面 + 播放列表 | 🚧 播放列表/文件夹导入/EOF 连播完成；交互与持久化在 R1/R2 收尾 |
| R1 | 交互补全：控制栏自动隐藏/全屏/快捷键 | ✅ |
| R2 | 状态持久化：续播/音量倍速记忆/拖拽打开 | ✅ |
| R3/R4 | 字幕：自研 srt 渲染 → 内挂字幕流/多轨切换 | ✅ |
| R5 | 渲染管线升级：GPU YUV shader（QQuickRhiItem） | ✅ |
| R6 | 播放细节：无音轨倍速/逐帧/截图 | ✅ |
| R7 | 硬解 D3D11VA（4K h264 实测） | ✅ |
| R8 | 稳定性：坏文件/seek 压力/EOF-seek 修复 ✅；ASan 定位 async_lock 断言 ⏳ | 🚧 |
| R9 | 打包：图标/版本资源/package.ps1/便携包 ✅；安装包挂账 | 🚧 |
| R10 | 流媒体 http/m3u8 ✅；媒体库/主题/字幕增强可选 | 🚧 |
| R11~R14 | flush 语义/无音轨/倍速打磨/字幕增强 | ✅ |
| R15 | 媒体库：扫描/缩略图/网格视图 | ✅ |
| R16 | 主题美化 + dist 瘦身 + soak 漂移闭环（onEof 循环分支修复） | ✅ |
| R17/R18 | 字幕样式持久化 + 设置页（硬解/循环/字幕分组） | ✅ |
| R19/R20 | 弹弹play 弹幕（hash 匹配+overlay）+ 性能面板 F3 | ✅ |
| R21 | 桌面集成：单实例转发 / 任务栏缩略图按钮 / 跳列表最近播放 | ✅ |

> 后 10 轮（R1~R10）的详细任务与验收标准见 [docs/PLAN.md](docs/PLAN.md) 第 4 节。

## 技术栈

- **C++20 / MSVC (VS2022) / CMake**
- **Qt 6.8 LTS**（Qt Quick/QML 界面，不使用 QtMultimedia）
- **FFmpeg**（avformat / avcodec / swscale / swresample）
- **SDL2**（音频输出）
- **libass**（ASS 字幕，M6）

## 目录结构

```
windows-player/
├── docs/PLAN.md          # 选型分析与迭代规划（每轮验收标准）
├── app/                  # QML 界面层（M0 起步为空窗口）
├── src/tools/probe.cpp   # M0 交付物：打印媒体文件流信息
├── src/core/             # 播放内核（M1 起逐步成形，与 UI 解耦）
├── tests/                # 内核单元测试 wp-core-tests（不依赖声卡/Qt）
└── third_party/          # FFmpeg / Qt 等开发包（gitignore，不入库）
```

## 构建（M0 阶段）

前置：Visual Studio 2022 BuildTools（含 C++ 工作负载）、CMake 3.24+。

```powershell
# 1. FFmpeg 开发库：从 BtbN/FFmpeg-Builds (GitHub) 下载
#    ffmpeg-master-latest-win64-lgpl-shared.zip
#    解压为 third_party/ffmpeg/（内含 bin/ include/ lib/）

# 2. 配置 + 构建 probe
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target probe

# 3. 运行（需能找到 FFmpeg 的 dll）
$env:PATH = "third_party\ffmpeg\bin;$env:PATH"
build\probe\Release\probe.exe 某个视频.mp4
```

Qt 安装（命令行，免登录）：

```powershell
pip install aqtinstall
aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 --archives qtbase qtdeclarative -O third_party/qt
```

## 内核单元测试

```powershell
cmake --build build --config Release --target wp-core-tests   # EXCLUDE_FROM_ALL，须显式构建
$env:SDL_AUDIODRIVER = "dummy"
build\Release\wp-core-tests.exe
```

当前覆盖 M4 倍速时钟契约（`AudioOutput::write/clock` 的 pts 累计与变速换算）；SDL dummy 音频驱动即可跑，无需声卡。

## 参考

- 迭代规划与验收标准：[docs/PLAN.md](docs/PLAN.md)
- 学习资料与开源参考项目清单：见 PLAN.md 第 6 节（ffplay.c、Dranger 教程、mpv 源码等）
