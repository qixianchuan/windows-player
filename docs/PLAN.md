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

每轮目标单一、有验收标准。M0~M4 是内核主线（先用命令行/极简窗口驱动），M5 起才做完整 UI。

### M0 — 环境与解封装入门（2~3 天）

- [x] Qt 6 + MSVC + CMake 环境跑通，空 QML 窗口能起。
- [x] FFmpeg 开发库接入 CMake（头文件/链接库/dll 部署路径敲定）。
- [x] 命令行工具 `probe.cpp`：打开一个 mp4，打印流信息（容器格式、视频/音频流编码、分辨率、帧率、时长、pts 概念）。
- 验收：能对任意 mp4/mkv 打印出正确的流信息。（2026-09-12 通过，实测 720p h264/aac mp4 输出正确）

### M1 — 解码出第一帧，视频能动（1 周）

- [x] avformat 循环读 packet → avcodec 软解出 frame → swscale 转 RGB24 → QImage → QML 界面显示。
- [x] 本轮**不做同步、不做音频**，按帧率定时上屏即可。
- 学习重点：容器/编码器/像素格式（YUV420P）/ swscale。
- 验收：无声播放一个 mp4，画面流畅不花屏；能正确关闭（退出不崩溃不泄漏，用 Dr.Memory/ASan 查一遍）。（2026-09-12 通过：720p h264 mp4 无声播放正常，内核 core::VideoPlayer 纯 C++ 无 Qt，UI 经 ImageProvider 桥接）

### M2 — 声音出来了（1 周）

- [x] SDL2 打开音频设备 → 音频解码 AAC → swr 重采样为设备格式 → 回调喂卡。
- 学习重点：采样率/声道/采样格式、pts 的真正含义。
- 验收：播放 mp4 有画面有声音（允许不同步），暂停/退出干净。（2026-09-12 通过：44100Hz 双声道 S16 设备打开正常，AAC→swr→环形缓冲→SDL 回调链路跑通；同步问题留待 M3）

### M3 — 音视频同步（灵魂轮次，1~2 周）

- 音频主时钟：视频帧按 pts 对照音频时钟播/追帧/丢帧。
- 线程模型成型：读包线程 + 音视频解码线程 + frame 队列（生产者消费者、背压）。
- 这是整个项目最难的一轮，卡壳就精读 ffplay.c 对应部分。
- 验收：连续播放 1 小时音画不飘；暂停恢复、切文件无死锁。

### M4 — 播放控制（1 周）

- [x] seek：`avformat_seek_file` + 解码器冲刷（flush）+ 队列清空；进度条拖拽。
- [x] 暂停/恢复、音量。
- [x] 倍速：atempo 滤镜链**变速不变调**（0.25~4.0，越界自动多级串联）。
- 已知限制：无音轨文件没有主时钟，倍速暂不生效（视频仍按帧率播）。
- 验收：拖拽进度条任意跳转 <1s 出画面，不崩不黑屏。（2026-09-12 通过：seek/音量/倍速自动化验证——seek 后 drift=0、underruns=0；2x 实测内容时钟按 2.01× 推进，drift≤0.08s）

**seek 实现要点（踩坑记录）**：
- `avformat_seek_file` 与 `av_read_frame` 共用 AVFormatContext，**只允许 demux 线程调用**。UI 线程只投递请求（atomic double），demux 循环在读包间隙消费，否则数据竞争导致跳转落点错乱。
- `max_ts` 参数必须传目标时刻（传 0 会把允许范围锁死在 ts<=0，seek 必然失败）。
- seek 三件套缺一不可：清两个 packet 队列 + `avcodec_flush_buffers` + 音频环形缓冲 clear（时钟基准重置到目标秒）。
- seek 后 dropped 计数短暂增加是正常追帧现象（落后关键帧的帧被丢弃）。

**倍速实现要点（踩坑记录）**：
- 变速走 atempo 滤镜链（abuffer → atempo 链 → aformat 输出 S16 → abuffersink），采样率不变 → 音调不变；`swr_` 只保留 1x 的格式转换，切回 1x 直接销毁滤镜图。
- atempo 单级范围 [0.5, 2.0]，越界自动拆多级串联；`avfilter_graph_create_filter` 的 args 只传 `tempo=X`，再带 `atempo=` 前缀会报 Option not found。
- 时钟换算：环形缓冲字节按设备采样率计，atempo 把内容时长压/伸 s 倍，故 `clock() = 末尾内容pts − 设备秒 × s`；`write()` 对不带 pts 的续块必须按内容秒累计，否则时钟回退一截（tests/test_audio_clock.cpp 兜底）。
- EOF 连播：EOF 回调在音频解码线程触发，回调里直接换片会让该线程 join 自己 → std::system_error 进程 abort；必须 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 切回主线程。

### M5 — 完整播放器壳（1~2 周）

- [ ] QML 完整 UI：控制栏自动隐藏、全屏/无边框、快捷键、双击全屏、滚轮音量。
- [x] 播放列表：文件夹导入、EOF 自动连播下一集（2026-09-12 实测 3 集连播无误）。
- [ ] 记忆播放位置（JSON 持久化）。
- [ ] 拖拽文件进窗口打开；文件关联后置到 M8。
- 验收：全程键盘可操作，不摸鼠标看完一部电影。

### M6 — 字幕（1 周）

- 自研 srt 解析器 + 按时间戳叠加渲染（练手轮）。
- ass 复杂样式接 libass；内挂字幕流/音轨切换菜单。
- 验收：外挂 ass 特效字幕正常显示，可切换开关。

### M7 — 性能进阶（可选支线，2~3 周）

- 硬解：av_hwdevice（D3D11VA/NVDEC）。
- 渲染升级：QOpenGLWidget 上传 YUV + shader 转 RGB（省一次 CPU 拷贝）→ 进阶 D3D11 交换链 + 零拷贝。
- HDR/10bit 片源 tone mapping。
- 验收：4K HEVC 硬解 CPU 占用 <10%。

### M8 — 打包分发（3~5 天）

- windeployqt + FFmpeg/SDL2/ass dll 收集，Inno Setup/NSIS 安装包。
- 文件关联（注册表）、应用图标、版本号。
- 验收：干净虚拟机安装即用，右键"打开方式"生效。

### 支线 L — 源码精读（贯穿全程，每周 1~2 小时）

- ffplay.c（约 4000 行，M3 前通读 3 遍不嫌多）→ mpv 播放核心（`mpv.c`/`playloop.c`）。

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

## 7. 下一步

进入 M0：装 Qt 6 (MSVC) + VS2022 + 下载 gyan.dev FFmpeg shared 包，跑通空 QML 窗口和 `probe.cpp`。
