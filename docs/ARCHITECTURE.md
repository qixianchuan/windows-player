# 架构说明（2026-12-26 校订，主干 R100）

> 已发布版本 1.7.2。下文按轮次记录的历史实验保留当时结论；当前实现以本节和源码为准，未完成的实测见 [待验台账](OPEN-ITEMS.md)。

## R96–R100：跨线程和文件写入约定（未发版）

| 场景 | 当前约定 | 维护入口 |
|---|---|---|
| 媒体库损坏 | 先校验整库，再加载。备份失败或已有库读取失败时，本会话禁止写回；原子写无法防止用合法空库覆盖原件。 | `MediaLibrary::load/save`、`tests/test_bridge.cpp` |
| 流拷贝导出 | 在目标目录独占创建临时文件，写尾和关闭成功后才改名，不允许覆盖。初次检查重名不能代替最终改名时的冲突检查。 | `PendingClip`、`tests/test_clip_export.cpp` |
| 黑帧预扫 | 换片或禁用时先使旧任务失效、断开业务回调，再异步结束进程。只有片头和片尾都正常退出且返回码为零才缓存。 | `stopBlackScan`、`wp::cancelScan`、`tests/test_process_watch.cpp` |
| 跳转与重开 | `seek_req_` 同时保存位置和表示读包中断请求。读包线程用 `exchange(-1.0)` 取走目标，旧线程全部退出后清空残留请求。 | `VideoPlayer::seek/do_seek/close`、`tests/test_timeline.cpp` |

**为什么不能先启动再跳转？** 短片可能在界面线程下次运行之前就读完。`finished()` 只表示读包结束，此时解码队列可能仍有画面。续播、读包结束后回拖、切轨时有有效恢复位置，均调用 `startAt(sec)`，先登记目标再启动线程。返回成功不代表首帧精确落在目标秒数。无目标时仍调用 `start()`。

## 分层

```
┌─────────────────────────────────────────────┐
│ UI 层  app/qml/Main.qml                     │
│   视频区 Image + 进度条 Slider + 音量条 + 按钮 │
├────────── 上下文属性 / image provider ────────┤
│ 桥接层 src/bridge/                           │
│   PlayerController  Q_PROPERTY/Q_INVOKABLE   │
│   VideoImageProvider image://videoframes     │
├──────────────────────────────────────────────┤
│ 内核层 src/core/（纯 C++，无 Qt 头）           │
│   VideoPlayer  线程模型与同步策略              │
│   AudioOutput  SDL2 设备 + 环形缓冲 + 主时钟   │
│   AudioTempo   atempo 变速链（M4，0.25~4.0）   │
│   PacketQueue  有界 packet 队列（背压）        │
├──────────────────────────────────────────────┤
│ FFmpeg (avformat/avcodec/swscale/swr) + SDL2 │
└──────────────────────────────────────────────┘
```

内核不 include 任何 Qt 头——命令行程序就能驱动它（probe 即先例），UI 只是其中一个宿主。

## 线程模型（M3 定型）

```
demux 线程 ──av_read_frame──┬─ vq_(256) ─→ video 线程 ─→ avcodec → sws → 回调上屏
      │                     └─ aq_(256) ─→ audio 线程 ─→ avcodec → swr(重采样到设备率) ─→ AudioOutput 环形缓冲
      └─ seek_req_（atomic）→ 在本线程内执行 do_seek
                                  SDL 回调线程 ──拉样本──→ 声卡
```

- **有界队列即背压**：音频解码线程阻塞在环形缓冲满（`AudioOutput::write` 等空间）→ 不再消费 aq_ → aq_ 满 → demux 线程阻塞 → 读包速度被播放速度自然钳制。
- **音频是主时钟**：`AudioOutput::clock() = 末尾写入 pts − 缓冲未播秒数`。视频线程每帧对照：超前 diff>0 就分片等待（每 ≤20ms 重读时钟，1.7.2；旧实现一次睡满，是 seek/切速时钟跳变被放大成画面冻结的公共放大器）；落后 diff<−0.10s 直接丢帧不上屏（`video_dropped_` 计数）。**时钟三消费者（write 基准 / speed 换算 / video 等待）的一致性协议**见 PITFALLS §14.1：seek 定位成功后二次 clear、setSpeed 持锁重锚定 last_end_pts_。
- **解码错误与无音频端点都是降级而非致命**（1.7.2）：`receive_frame` 数据错误丢帧续播（杀线程会让 demux 永久阻塞满队列 → 管线假死）；系统无音频输出端点时无声播放视频。
- 无音轨文件：视频退化为按 avg_frame_rate 定时（M1 行为）。

## 关键决策与踩坑记录

| 主题 | 结论 |
|---|---|
| QML 模块注册 | QML 文件与 CMakeLists 不同目录时必须 `QT_RESOURCE_ALIAS` 重映射；`loadFromModule` 需 `qt_policy(SET QTP0001 NEW)`（资源放 `/qt/qml` 前缀） |
| Image 尺寸 | QML 里取图片真实尺寸用 `implicitWidth/Height`；`sourceSize` 是输入属性（默认 0×0），拿它做自适应会黑屏 |
| FFmpeg 头文件 | 所有 libav*/libsw* 头必须包在 `extern "C"` 里（MSVC 按 C++ 修饰名会链接失败）；`av_image_fill_arrays` 需显式 include `libavutil/imgutils.h`，opt 系列需 `libavutil/opt.h` |
| seek 线程安全 | `avformat_seek_file` 与 `av_read_frame` 共用 AVFormatContext，只允许 demux 线程调用；UI 只投 atomic 请求 |
| seek 参数 | `max_ts` 传目标时刻（传 0 = 只允许 ts≤0，必然失败） |
| seek 三件套 | 清两个 packet 队列 + `avcodec_flush_buffers` + 音频缓冲 clear（时钟基准重置）缺一不可，否则花屏/位置错乱 |
| 音量 | SDL 回调线程内对 S16 线性缩放（atomic float），不动系统混音器 |
| 部署 | exe 旁需 windeployqt（Qt+QML 模块）+ 拷贝 FFmpeg/SDL2 DLL；probe 运行需 PATH 加 `third_party/ffmpeg/bin` |
| 倍速变速 | atempo 滤镜链（输出率与设备一致 → 音调不变），swr_ 负责 1x 的格式转换 +（R27 起）重采样；切回 1x 销毁滤镜图 |
| 倍速时钟 | 缓冲字节按设备率计，内容秒 = 设备秒 × speed；`write()` 的无 pts 续块必须按内容秒累计（wp-core-tests 兜底） |
| EOF 连播 | 解码线程发出结束通知（无音轨也有结束路径）。通过 `Qt::QueuedConnection` 回主线程，比对 `openGeneration()` 和打开状态后再处理；避免旧通知误切集或工作线程等待自身退出。 |
| 非 Qt 目标编码 | 不链 Qt 的 target 不继承 Qt6 的 /utf-8，MSVC 按 936 解析 UTF-8 中文注释会吞掉行尾换行 → 必须显式 `/utf-8`（probe、wp-core-tests 同款） |

## 构建与运行

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target player-app
# 运行（DLL 已部署在 exe 旁）
build\Release\player-app.exe <视频文件>
```

自动化验证钩子（正常使用不触发）：
- `WP_SEEK_AT=<秒>` + `WP_SEEK_TO=<秒>`：播放 N 秒后自动 seek
- `WP_VOLUME=<0~1>`：启动即设定软件音量
- `WP_SPEED=<倍率>`：启动即设定倍速（atempo）
- `WP_PLAYLIST=<路径1,路径2,...>`：启动入列并播第一集（EOF 连播验证）
- `WP_SHOT=<秒>[,路径]`：N 秒后 grabWindow 自截 PNG（黑屏验证）
- `WP_LIBRARY_SCAN=<目录>`：启动即扫描媒体库；`WP_FFMPEG_DIR=<目录>`：指定 ffmpeg/ffprobe 位置
- 全量清单（含 `WP_LOOP` / `WP_OPENCLOSE` / `WP_QUIT_AFTER` / `WP_SEEK_STRESS`）见 [DEBUGGING.md](DEBUGGING.md) §3
- stderr 诊断：`[sync]` 每 5s 打印 video/audio 时钟与 drift；`[speed]`、`[seek]`、`[playlist]`、`[audio]`、`[video]` 各阶段日志

内核单元测试（不依赖声卡/Qt）：

```powershell
cmake --build build --config Release --target wp-core-tests   # EXCLUDE_FROM_ALL，须显式构建
$env:SDL_AUDIODRIVER = "dummy"; build\Release\wp-core-tests.exe
```

## 后续扩展点

- **UI 美化**（M5）：当前控制栏为 Qt Quick Controls 默认样式，偏丑；计划自定义样式/圆角/悬浮隐藏，归属 M5 完整播放器壳轮次。
- 无音轨文件的倍速（需给视频线程独立速度因子）、记忆播放位置、字幕（M6）、硬解（M7）见 docs/PLAN.md。

## R5 GPU YUV 渲染（2026-09-12 追加）

```
视频线程: avcodec(420P 直出三平面) → presentYuv() 深拷贝 → update()
gui 线程: renderMode=1 切显示（非 420P 走 swscale→RGB→Image 兜底）
渲染线程: synchronize() 取帧 → R8 纹理×3 上传 → shader 上色（BT.601/709 自动、limited range）
```

踩坑记录：
- **Qt 6.8 QQuickRhiItem 是 renderer 对象模式**（createRenderer() 返回 QQuickRhiItemRenderer，虚函数 initialize(cb)/synchronize(item)/render(cb)），与 6.7 的 item 直 override 不同；数据交换必须在 synchronize() 做。
- **QRhi API 易错**：setShaderStages(列表)/setTopology/beginPass(rt, QColor, DepthStencilClearValue, batch)/setVertexInput(start,count,ptr)/QRhiTextureSubresourceUploadDescription + QRhiTextureUploadEntry。
- **rhi/qrhi.h 在 QtGui 版本化目录**，需手动 `include/QtGui/<ver>/QtGui` + link Qt6::QuickPrivate。
- **qtshadertools 在 6.8 属 addons profile**，aqt --archives 装不到，要从 SDK 仓库 addons 目录拿包手动合并。
- **qmltyperegistrations 生成的代码缺 #include**（手动拼接环境下 metatypes inputFile 为空）：用 `/FI qmlreg_force_include.h` 强制注入声明绕过；VideoRhiItem 不用 QML_ELEMENT，main.cpp 手动 qmlRegisterType。
- **renderer 的 active 门控**忘了置 true → 永远只清屏黑屏；有帧到达即置 active。
- shader 资源路径 = PREFIX + FILES 完整相对路径（:/shaders/app/shaders/yuv.vert.qsb）。

## R8 稳定性（2026-09-12 进行中）

- **坏文件语料**：corrupt/（截断 mp4 / 垃圾头 / 纯音频）全部不崩、优雅报错退出 ✓
- **WP_SEEK_STRESS=<次数>** 钩子：每 200ms 随机 seek 压测（lambda 计数勿按值捕获）
- **发现并修复**：EOF 后 seek 请求无人消费（demux 线程已退出）→ PlayerController::seek 检测
  `player_.finished()` 时走"重开文件再跳"，复用已验证的 open 管线。
  ⚠️ 内核线程重启方案试过两版（同步 join 卡死主线程；后台 detach 线程 join 后新管线
  不消费请求+FFmpeg async_lock assert），均弃用——线程对象重启是深水区，勿再尝试。
- **未决**：stress 下偶发 `Assertion fctx->async_lock failed`（帧线程池锁损坏，1x/2x 都
  复现）。ASan 待装 VS 组件（Microsoft.VisualStudio.Component.VC.ASAN）后定位；Dr.Memory 备选。

## R11 — async_lock 断言根因与修复（2026-09-12）

**根因**：`avcodec_flush_buffers(vcodec_)` 在 demux 线程（do_seek）执行，而
`avcodec_send_packet/receive_frame` 在 video 线程——违反 FFmpeg 契约：
**同一 AVCodecContext 的所有操作（含 flush）必须单线程串行**。高频 seek 时
flush 与帧线程池 worker 并发，`fctx->async_lock`（pthread_frame.c）锁状态被破坏。
低频 seek 竞态窗口小，功能表象正常，stress 才必现——典型的"远离现场"式损坏。

**修复**：demux 线程只置 `vflush_req_/aflush_req_` 标志，由拥有该 codec 的
解码线程在循环顶部自行 flush（与其 send/receive 天然串行）。

**回归**：WP_SEEK_STRESS=100 × 3 轮（实际 43/44/44 次 seek）零断言。

**ASan 组件安装插曲**：setup.exe modify --quiet 装不上 x64 部分（exit 5007，
state.json 无记录疑似安装器状态污染），官方 bootstrapper 同样无效；
x64 ASan 运行时最终缺 `clang_rt.asan_dynamic_runtime_thunk-x86_64.lib`。
ASan 路线挂起，本次靠"线程契约 + 代码审查"定位（反而更快）。

## R16 soak 中期观察（2026-09-12，用户手动中断）

11 集循环 2x 播放约 2 分钟：drift 从 ±0.05 恶化到 **-0.626s**，underruns 累计 **2257**。
复现条件待确认（2x atempo 长跑 / WP_PLAYLIST 同文件 11 连 / R11 flush 改动交互）。
候选排查点：atempo 长跑累积延迟、AudioOutput 时钟在 underrun 后的追赶策略、
seek/reopen 后 atempo 图重建的样本残留。**列入下批优先**。

### 漂移排查结论（2026-09-12，R16 挂账问题闭环）

复现实验（新增 `WP_LOOP=1` 钩子后按 R16 条件重放）：

| 场景 | 结果 |
|---|---|
| 77 分钟单文件 11 连（不循环）2x / 140s | drift 全程 ±0.125s、underruns=0——不复现 |
| 6 秒短片 ×3 循环连播 2x / 140s（≈46 次 EOF→reopen→atempo 重建） | 稳态 drift ±0.13s，仅切集瞬间冲到 -0.385s 后立即复位；underruns=42 且全部来自切集（≈3 次/次），不随时间增长 |

**根因**：不在 atempo/时钟本身，而在 `PlayerController::onEof`——它只有"下一集/播完"两分支，
**漏接 R18 的 `loopPlaylist_`**：R16 soak 实际走的是"列表播完→设备暂停"路径，
其 -0.626s/-2257 是**暂停后时钟冻结残差 + SDL 空转**的叠加假象（R16 自己在另一处已发现
空转 underrun 问题并修了暂停，但循环分支缺失让 soak 从未真正循环过）。

**修复**：`onEof` 补循环分支（`loopPlaylist_ && 列表非空 → playAt(0)`），
循环 soak 两次验证 drift/underruns 达标（见上表）。R16 的三条候选排查点
（atempo 累积/时钟追赶/重建残留）均被数据排除——非循环长跑与高频重建下时钟都稳。

**遗留小项**：切集瞬间 underruns≈3 次/次（reopen 空窗期设备短暂断粮），属可感知程度以下的
瞬时现象，不追求零；若要消除需 reopen 前预缓冲，规模 M，暂不立项。

## R23 soak 收官与跨线程 update() 崩溃（2026-09-13）

### 结论（数据详见 docs/SOAK-R23.md）

| 项 | 结果 |
|---|---|
| 1h `WP_LOOP=1` soak | 1086 次 EOF 换片 **0 崩溃**；drift 稳态 avg -0.063s（718 次采样均值，复算见 `scripts/soak-analyze.sh`）；句柄 1862→1547（不增反降）；工作集 ~185MB 走平（缓存预热，非无界增长） |
| 200 次 open/close 泄漏体检 | 句柄 1865→1866 零增长——open/close 全路径无 FFmpeg/SDL 资源泄漏 |

### 跨线程 update() 崩溃（体检中实测恶化的真问题）

- **现象**：soak 全程刷 79,054 条 `Updates can only be scheduled from GUI thread` 警告；
  泄漏体检收尾时记录一次 `0xc0000005`，栈顶 `QQuickItem::update + 0xa7`。
- **根因**：`VideoRhiItem::presentYuv()` 在**视频解码线程**被调用，却直接调
  `QQuickItem::update()`——该 API 仅允许 GUI 线程。警告刷屏本身就是同源问题，
  长跑下可恶化为崩溃。
- **修复**：改 `QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection)`
  （VideoRhiItem.cpp）。修复后 25s 冒烟警告归零、崩溃归零。
- **方法论沉淀**：`QQuickItem` 系 API 一律 GUI 线程专属，解码线程要触发重绘只能
  QueuedConnection 投递；`update()` 的注释写"线程安全"是指渲染线程同步阶段，不等于可跨线程调用。

### 泄漏体检基建（保留复用）

- `WP_OPENCLOSE=<N>` 钩子（main.cpp）：定时器连续 `controller.open()`，借其内部
  "先 stop/close 上一个"反复压 reopen 全路径；与 `WP_QUIT_AFTER` 联动优雅退出。
- runner 已入库（原在 Temp 下，2026-09-14 抢救 + 参数化 + 短程自检）：
  `scripts/soak.ps1`（长跑采样）、`scripts/leakcheck.ps1`（open/close 泄漏体检）、
  `scripts/soak-analyze.sh`（从日志+CSV 出判据，两种 CSV 列数自适应）。
- **长跑必须经 WMI `Win32_Process.Create` 拉起**——bash 会话的 nohup/Start-Process 子进程
  会随会话回收；runner 自带采样工作集/句柄到 CSV，到点强杀收尾。

## R24 更新检查（2026-09-13）

- **UpdateChecker**（src/bridge/UpdateChecker.{h,cpp}）：启动 15s 后异步 GET
  `gitee api/v5 .../releases/latest`，8s 超时；tag_name 与编译期注入的 `APP_VERSION`
  （CMake 从 project() 版本注入，联动 .rc/打包脚本）做段位比较（容忍 v 前缀）；
  仅 emit 提示，不自动下载。404（仓库未发过 Release）/无网/超时一律静默。
- **UI**：关于页横幅仅在有新版本时出现（点击跳 Release 页）+ "启动时检查更新"开关，
  开关持久化 AppData 下 update.json。
- **注意**：提示生效前提是仓库发首个 Release；双包（便携 zip + Inno setup）已产出，
  运行冒烟按用户要求跳过。

## R25 libass 特效字幕（2026-09-23，接手半成品补完）

**数据流**（与 R5 的 YUV 路径共用同一条解码回调，最终在同一 render pass 内叠加）：

```
视频线程 updateSubtitle(pos)
  └─ AssRenderer::render(pos + subDelay)        把 pos 换算成毫秒喂 ass_render_frame
       ├─ detect_change == 0 且尺寸/样式未变 → 复用上次合成结果（省一次 8MB 合成）
       └─ 否则：遍历 ASS_Image 链表 → core::composeBlocks 逐块 src-over 合成
            （预乘 alpha 的 RGBA8，与视频帧同尺寸，未覆盖像素 alpha=0）
  └─ VideoRhiItem::presentSubtitle(w, h, rgba)   深拷贝进 item 缓冲（mu_ 保护）
       └─ renderer::synchronize → render
            ├─ uploadTexture(texSub_)           第 4 张 RGBA8 纹理
            └─ 同一 pass 内第二次 draw           pipelineSub_：One / OneMinusSrcAlpha
```

**关键决策**：

- **为什么在 CPU 侧合成而不是把每块交给 GPU**：`ass_render_frame` 产出的是**链表**，
  每块有自己的 `dst_x/dst_y` 与颜色、且要按下标顺序（底→顶）混合；R5 渲染件只有
  "一个全屏 quad + 一次 draw"的管线。合成成一张全帧纹理 = **零顶点改动 + 1 次 draw**，
  代价是一次 `w*h*4` 的逐像素混合 —— 只在 libass 报告内容/位置变化时发生（字幕静置时
  绝大多数帧走 `detect_change == 0` 的复用分支）。
- **预乘 alpha**：字形边缘靠 mask 的覆盖度表达，非预乘缓冲在 GPU 缩放采样时会出现
  "透明区带黑色 RGB"的暗边；预乘后 `outC = srcC*sa + dstC*(1-sa)`，多层（阴影/描边/本体）
  叠加也不需要再做除法。
- **纯逻辑与 libass 解耦**：时间码格式化与位图合成放在 `src/core/AssCompose.{h,cpp}`
  （**不含** libass 头），使 `wp-ass-tests` 零依赖可跑、可做变异验证；
  libass 本体的语义由 `docs/PITFALLS.md` §6 的实测锚点负责。
- **内挂字幕走另一条腿**：内挂字幕流是 demux **逐块到达**、总条数不可预知，所以用
  `beginStream()`（只建带样式的空 track）+ `appendEvent()`（逐条追加）的增量路径；
  外挂文件则是载入时已知全部条目，用 `loadFromSrt()` 一次性全量装载。
  两条腿不能混：一个 track 只服务一种来源（`assFedInternal_` 记录当前来源，切轨时据此卸载）。
  > 这条腿是必须的：`subtitleGpuActive` 为真时 QML 文本层被隐藏，内挂字幕若不进 libass
  > 就会**整块消失**（R25 首版的回归，见 PITFALLS §6.11）。
- **样式口径**：`subtitleScale` → `ass_set_font_scale`；`subtitleOffsetY` 在合成阶段平移位图，
  且要做**两重换算** —— 方向与 QML 的 `bottomMargin` 相反（取负），
  量纲从窗口像素换算到视频帧像素（`× frameH / 显示区高度`），否则同一偏移值在两条路径下
  的视觉位移差约 2.5 倍（见 PITFALLS §6.12）。
- **双路径互斥**：`subtitleGpuActive` 为真时 QML 隐藏纯文本字幕层（否则同一句话画两遍）。
  该标志只在 GPU(YUV) 路径生效；RGB 回退路径下 QML 文本层继续兜底。
- **运行时分发**：libass 是 MSYS2 构建，导入链 30+ 个 DLL，CMake POST_BUILD **整目录拷贝**
  （缺一个就启动失败且不报是哪个）。重建方式见 `scripts/fetch-libass-runtime.ps1`。

## R26 弹幕体验（2026-09-23）

**数据流**（全部在主线程 —— `DanmakuClient::nam_` 与 `dmTimer_` 都归属主线程，
QML 弹幕层也跑在 GUI 线程，所以这条链上没有跨线程共享）：

```
DanmakuClient::matchAndFetch(path)          文件前 16MB hash -> /api/v2/match
  └─ GET /api/v2/comment/{epId}             解析 p:"时间,模式,颜色,用户" + m:"文本"
       └─ danmaku_（QList<Danmaku>{t,text,color,mode}）
dmTimer_ 每 100ms 对照 player_.position() 推进 dmIdx_
  └─ 逐条：classify(mode) 丢弃高级弹幕 → 屏蔽词过滤 → emit danmakuLine(text, color, modeClass)
       └─ QML danmakuLayer.spawn(text, color, mode)
            ├─ mode 0 滚动：scrollFreeAt 池，找"可再用时刻 <= now"的轨道
            ├─ mode 1 顶部：topFreeAt 池，y 从顶部数
            └─ mode 2 底部：bottomFreeAt 池，y 从底部数
```

**关键决策**：

- **模式分类放在 C++ 侧**（`core::DanmakuFilter::classify`），信号里传的就是分类值
  （0/1/2）。QML 不重复实现这套约定，高级/代码弹幕（7/8）在 C++ 直接丢弃 ——
  宁可少画一条，也不要让渲染层去猜该怎么画。
- **屏蔽词过滤放在发送侧**：改词立刻生效，不必重新请求弹幕源（放拉取侧就要重拉）。
  词表在 `setDanmakuBlockWords` / `loadState` 里解析一次，不在 100ms 循环里反复解析。
- **轨道释放按"完全进入屏幕"而不是固定时长**：旧实现轨道占满 9.2 秒才释放，
  4 条轨道实际同屏上限就是 4 条（"弹幕很稀"的真正原因）。
  正确条件是"后放的弹幕进入屏幕时，前一条已完全进入"，时间 = `自身宽 / v`。
- **动画固定速度而不是固定时长**：路程是"屏宽 + 自身宽"，若 `duration` 固定则宽弹幕更快、
  会追尾前面的窄弹幕。改为 `v = 屏宽/基准时长`，各自按路程等比算时长 ——
  同轨道间距恒定（见 PITFALLS §7.3）。
- **三个池的区间**：滚动池占满整个区域；顶部/底部各占 `trackCount/4`，从各自方向数起，
  否则两池在中段交叉（PITFALLS §7.2）。固定弹幕 `z=2` 压在滚动弹幕之上定层。
- **弹幕与字幕避让**：`danmakuAvoidSubtitle` 为真时，弹幕层高度减去
  "字幕字号 × 2 + 留白"（与 `subtitleBox` 同一口径），弹幕不会压住字幕。

## R27 音频输出：设备选择、热切换与重采样（2026-09-23）

数据流（R27 之后）：

```
解码帧(fltp, 源率) ─┬─ speed==1 ─→ swr ──────────────────────┐
                    └─ speed≠1 ─→ abuffer → atempo链 → aresample(可选) → aformat ─┘
                                                              ↓
                                        S16 交错 @设备率 → AudioOutput 环形缓冲 → SDL 设备
```

- **谁负责重采样**：FFmpeg（1x 路径的 swr、变速路径 atempo 图内的 aresample），
  **不是 SDL**。设备按设置页选的输出率打开（0 = 跟随源），`swr` 的 `out_sample_rate`
  取 `AudioOutput::deviceRate()`——驱动实际给的率。这样"重采样由我们做、质量可控"才成立，
  用户配的 soxr/precision 也才有意义。判据是 `core/AudioConfig.h::needsResample()`。
- **为什么不能只在原链路加个选项**：源率 == 输出率时 libswresample 走直通分支，
  `resampler=soxr` 被**静默忽略**（探针实测输出逐字节相同、耗时一致，见 PITFALLS §8.1）。
- **设备切换的两个指标**：`lastSwitchMs()` 是总耗时（含新设备端点唤醒，因设备而异
  70~300ms）；`lastSilenceMs()` 才是听感指标、也是验收看的那个（实测 44.1 / 87.9 ms）。
  顺序必须是 `open(新) → close(旧) → unpause(新)`：先关旧的话，新设备的端点初始化时间
  会全部算进静音窗口（实测 294ms）；而"先开新"期间旧设备仍在出声，且新设备处于暂停态
  不会来抢环形缓冲，新设备打不开时旧设备更是从未被动过 → 天然零中断回退。
- **死锁防线**：`SDL_CloseAudioDevice` 要等音频线程退出，而回调要先拿 `mu_`。
  所以回调在**取锁之前**先看 `switching_`（置位即输出静音直接返回），
  切换流程自身也不持锁做 close/open。
- **重采样会引入内部延迟**：`swr_get_out_samples()` 每帧都要重取（输出上界随比例变），
  转换缓冲按需扩容（固定大小会在大帧上丢帧 → 爆音 + 时钟跳变）；
  EOF 必须 `swr_convert(..., nullptr, 0)` 冲刷尾部（实测 682 字节）。
- **配置生效时机**：设备切换**立即生效**（不断播）；输出采样率/重采样器改动
  **下次打开文件生效**——重建重采样器会丢掉内部延迟样本、造成时钟跳变，代价大于收益。
- **三条 open 路径都要广播**：`notifyAudioStateAfterOpen()`。设备实际采样率与设备名
  只有 open 之后才确定，不发信号 QML 会一直显示旧值（设置页提示不消失，PITFALLS §8.5）。
- **设置页布局约束**（新增分组时踩到，见 PITFALLS §8.6）：ScrollView 直接放 ColumnLayout 时
  列宽会被"最长一行文字"撑开，需多包一层钉住 `implicitWidth` 的 Item；
  长文本 Label 要有有限的 `Layout.preferredWidth`；fillWidth 的 ComboBox 要显式设小
  `Layout.minimumWidth`（否则不可压缩、挤掉同行控件）。

## R28 HDR/10bit 支持（2026-09-23）

### 像素格式链路（10bit 不再走歧路）

帧分发优先级（video_loop）：
1. `YUV420P` 软解帧 → 三平面直出 GPU 渲染（R5 快路径）
2. `hw_pix_fmt_` 硬解帧 → 下载 NV12 → hw_sws 解交错 → YUV420P（R7 路径）
3. **其余（R28 新增）**：高位深/422/444 软解帧（10bit 等）→ `yuv_sws_` 归一化到
   YUV420P 8bit → 同一 GPU 渲染路径。此前这些格式静默掉进 RGB24 CPU 回退
   （`sws_` 全格式→RGB24），画质与性能双输。
4. `yuv_sws_` 建不出的格式打日志后置 `(SwsContext*)-1` 哨兵，本片不再重试，走 RGB 兜底。
   close() 释放（哨兵一并清零，换片重置）。

### HDR 色调映射（shader 端，SDR 显示器看 HDR 片）

数据流：`open()` 读 `color_trc`（帧级优先、流级兜底）判 `hdr_mode_`
（0=SDR / 1=PQ / 2=HLG）→ `presentYuv(..., hdrMode)` 随帧携带 →
synchronize 拷入渲染线程 → ubuf 第 4 分量 → `yuv.frag`：

- PQ（ST 2084）：EOTF 逆变换到绝对亮度（/10000 nits）
- HLG（ARIB STD-B67）：逆 OETF + γ=1.2 近似 OOTF
- BT.2020 → BT.709 色域收敛（固定矩阵）
- Reinhard 变体（×2 余量）压缩进 SDR

SDR 片 hdrMode=0，shader 分支不进，路径零改动（回归安全）。

### 已知取舍

- 10bit→8bit 归一化在 CPU（sws）完成而非上传 R16 纹理——渲染端 R8 纹理与
  limited-range 假设不变，改动面最小；画质损失在 SDR 显示器上不可感知。
- tone mapping 参数（峰值余量 ×2、γ=1.2）为固定经验值，未做 per-frame
  MaxCLL/MaxFALL 适配——灰白/过曝的精细调优挂账 R29 画面调节。

## R29~R37 深水区批次：学习要点索引（2026-09-23 补录）

> 八轮的功能细节见 PLAN.md 对应打卡与 PITFALLS §10（坑），此处收学习要点——
> 每轮"学到了什么可迁移的东西"。

- **R28 HDR 色度学**：HDR→SDR 的完整链路 = EOTF 逆变换（PQ ST 2084 / HLG OOTF）
  → 线性光 → 色域收敛（BT.2020→709 矩阵）→ 亮度压缩（Reinhard 变体）。
  传递函数（color_trc）与色域（color_primaries）是两个独立维度，别混为一谈。
- **R29 画面调节**：亮度/对比度/饱和度/色温是渲染链**末端**操作（色调映射汇合点之后），
  对 SDR/HDR 统一生效；std140 布局下 vec4 字段强制 16 字节对齐。
- **R30 流拷贝**：`-c copy` 的本质是"包级转封装"——不建解码/编码器，
  每流 time_base 独立，时间戳三件套（pts/dts/duration）都要 rescale + 起点平移。
- **R31 文件名启发式**：字幕匹配的核心是"语言后缀评分表"，同前缀约束
  （`Video.*`）防止扫进无关字幕；同名直取优先于近似名。
- **R32 模型指针跟随**：列表重排（拖拽/置顶）后，"当前项"语义要跟**条目**不跟**索引**——
  重排完用 path 反查新索引，比维护双向映射简单且不会漂。
- **R33 增量扫描**：mtime + 成果物（缩略图）双条件判"已处理"；单条件 mtime
  会在缓存丢失时漏补全。
- **R34 直播语义**：直播/点播的判据是"无时长且不可 seek"，两条同时成立才算——
  HLS 点播（VOD）有 duration；直播的 EOF/seek 都是噪声信号，入口处短路。
- **R35 键位捕获**：改键 = 三元组（默认表 / 覆盖表 / 捕获态），序列化只存覆盖项；
  捕获态依赖"对话框打开 = Shortcut 禁用"的既有约定实现按键独占。
- **R36 抽帧预览**：`-ss` 放 `-i` 前走关键帧快速定位（输入端 seek），
  预览精度换速度；"最后请求优先"队列（划过清旧）比 LRU 内存缓存更贴合悬停场景。
- **R37 A-B 循环**：门卫插在**主时钟推进处**（音频时钟），回跳复用内核 seek
  （请求标志 + demux 线程执行），不引入新锁；书签 = 按文件聚合的 JSON + 原子写，
  与 resume.json 同构。
