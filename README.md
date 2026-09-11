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
| M4 | seek / 暂停 / 倍速 | 🚧 seek+音量完成，倍速待做 |
| M5 | 完整 QML 界面 + 播放列表 | ⬜ |
| M6 | 字幕（自研 srt → libass） | ⬜ |
| M7 | 硬解 / OpenGL 渲染（可选支线） | ⬜ |
| M8 | 安装包打包分发 | ⬜ |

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

## 参考

- 迭代规划与验收标准：[docs/PLAN.md](docs/PLAN.md)
- 学习资料与开源参考项目清单：见 PLAN.md 第 6 节（ffplay.c、Dranger 教程、mpv 源码等）
