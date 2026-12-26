# 调试与验证手册

> 面向"改代码 / 排查问题"。这个项目**没有 GUI 自动化框架**——所有验证都是
> **跑真程序 + 读 stderr + 外部采样指标**，所以第一技能是看懂 stderr 的日志锚点。
> 使用层面的东西看 [USER-GUIDE.md](USER-GUIDE.md)，历史踩坑看 [PITFALLS.md](PITFALLS.md)。

## 1. 构建：主程序与常用测试目标示例

以下为单独编译示例，并非全部目标。完整测试入口见第 4 节。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64

cmake --build build --config Release                        # ① probe + ② player-app
cmake --build build --config Release --target wp-core-tests # ③ 倍速时钟契约（须显式指定）
cmake --build build --config Release --target wp-srt-tests  # ④ SRT 解析（须显式指定）
```

| target | 作用 | 依赖 | 备注 |
|---|---|---|---|
| `probe` | 打印容器/流信息 | FFmpeg | 运行需 `PATH` 加 `third_party\ffmpeg\bin` |
| `player-app` | 主程序 | Qt + FFmpeg + SDL2 | 进 ALL |
| `wp-core-tests` | `AudioOutput::write/clock` 的 pts 累计与变速换算 | SDL2 | `EXCLUDE_FROM_ALL`；`SDL_AUDIODRIVER=dummy` 免声卡 |
| `wp-srt-tests` | SRT 半开区间/边界 | 无 | `EXCLUDE_FROM_ALL`，零依赖 |

**⚠️ 两条必踩的坑**：

1. **`EXCLUDE_FROM_ALL` 的单测不在 ALL 里**：`cmake --build build` 只重建 probe 与 player-app，
   单测 exe 还是旧的 → 改了 `src/core` 后必须显式 `--target wp-core-tests` 再跑，否则**假绿**。
2. **不链 Qt 的 target 必须显式 `/utf-8`**：Qt6::Core 会给链 Qt 的 target 隐式加 `/utf-8`，
   非 Qt target 缺了它，UTF-8 中文注释会被 MSVC 按码页 936 误解析并吃掉行尾换行 → 语法错误爆炸。
   现有 `probe` / `wp-core-tests` / `wp-srt-tests` 都已显式加。

带符号的构建树是 `build-rwdi`（RelWithDebInfo，供 `player-app.map` 反解用）。

## 2. 运行与诊断输出

```powershell
# 直接跑（exe 旁需已有 Qt/FFmpeg/SDL2 的 DLL；跑过 scripts\package.ps1 就都有了）
build\Release\player-app.exe "D:\video\某片.mkv" 2> run.log
```

stderr 被设为**无缓冲**（`main.cpp:404`），所以重定向到文件是逐行实时的。

> **中文在终端里是乱码属正常现象**：源码是 UTF-8、MSVC 按码页 936 存字符串字面量，
> 重定向出来的字节按 UTF-8 读反而是对的。排查 ASCII 关键字（`[sync]`、`drift=`）不受影响。

### 2.1 `[sync]` 行（每 5 秒，`main.cpp:506-514`）

```
[sync] video=10.143s audio=10.077s drift=0.066s underruns=0 dropped=5
```

| 字段 | 含义 | 健康区间 |
|---|---|---|
| `video` | 视频线程当前 pts（= 播放位置） | 跟随 wall clock |
| `audio` | 音频主时钟估算的实际出声时刻 | 与 video 差 ≤ 0.1s |
| `drift` | `video − audio` | 稳态 \|drift\| < 0.1s；偶发瞬时抖动后自愈可接受 |
| `underruns` | 音频环形缓冲供不上（SDL 回调补静音）次数 | 稳态应为 0；**集中在换片/seek 瞬时是正常的**（那会清缓冲） |
| `dropped` | 视频落后超阈值被丢的帧数 | 稳态为 0；2x 或 seek 后短暂增长是追帧现象 |

### 2.2 日志锚点表

| 锚点 | 出现时机 | 用途 |
|---|---|---|
| `[crash]` | 未处理异常 | 异常码 + 地址 + 符号栈（见 §7） |
| `[audio]` | 打开设备 / EOF 退出循环 | `设备已打开: 44100Hz 2ch`；`audio_loop 退出循环 eof=? running=?` 判断是 EOF 还是被 stop |
| `[video]` | 首帧到达 **RGB provider** | 兜底路径的锚点；**GPU 路径激活时不会打印**（见 `[rhi]`） |
| `[rhi]` | GPU 渲染件 | **首帧会打 `首帧 YUV WxH -> GPU 直渲路径激活`**（R24 收尾补的正向锚点，只打一次）；异常时另有 attach 失败 / shader 无效 → 回退 RGB 路径 |
| `[demux]` | 每 1000 包统计 | 各流包数配比，判断某流是否被丢（1.7.2 前该日志因计数器作用域错误从未输出过） |
| `[hw]` | 硬解协商 | `D3D11VA 就绪 (d3d11)` / `不可用，软解` |
| `[speed]` | 倍速切换 | `atempo 就绪: 2.00x`；EOF 时的尾部冲刷字节数 |
| `[seek]` | seek 完成/失败 | `-> 4625.0s 完成`；失败会打印原因 |
| `[subtitle]` | 字幕流枚举 | `内挂字幕流: <idx> (语言)` |
| `[danmaku]` | 弹幕匹配 | `match: <文件名> hash=...`、`响应 success=1`、`弹幕 N 条` |
| `[thumb]` / `[jumplist]` | 桌面集成 | 任务栏按钮/JumpList 注册的 HRESULT（`0x80070005` = 拒绝访问，非致命） |
| `[playlist]` | EOF 换片 | `EOF -> 下一集 2/3`、`列表播完` |
| `[library]` / `[r2]` | 媒体库 / 状态保存 | `扫描 <目录>`；状态落盘内容：`saveAllState: recent=4 volume=0.00 speed=2.00` |

## 3. 自动化钩子

全部在 `main.cpp:518-666` 解析，正常使用不触发。**组合起来就是一套无人值守验证**：

| 变量 | 取值 | 作用 |
|---|---|---|
| `WP_SEEK_AT` + `WP_SEEK_TO` | 秒 / 秒 | 播放 N 秒后 seek 到 M 秒 |
| `WP_VOLUME` | 0~1 | 启动即设软件音量 |
| `WP_SPEED` | 倍率 | 启动即设倍速（atempo） |
| `WP_PLAYLIST` | `路径1,路径2,...` | 启动入列并播第一集 |
| `WP_LOOP` | `1` | 列表循环（依赖 `WP_PLAYLIST`） |
| `WP_SHOT` | `秒[,路径]` | N 秒后应用内 `grabWindow` 自截 PNG（外部抓不到 D3D 交换链，只能用同管线截） |
| `WP_LIBRARY_SCAN` | 目录 | 启动即扫描媒体库目录 |
| `WP_FFMPEG_DIR` | 目录 | 显式指定 ffmpeg/ffprobe 所在目录（默认：exe 同目录 → 仓库 `third_party/ffmpeg/bin`；第三方包换位置时用） |
| `WP_SEEK_STRESS` | 次数 | 每 200ms 随机 seek，压 seek 路径 |
| `WP_OPENCLOSE` | 次数 | 连续 open（反复压 stop/close 全路径），配 `WP_QUIT_AFTER` 收尾 |
| `WP_QUIT_AFTER` | 秒 | N 秒后正常退出（`close()` 路径，考状态落盘） |

命令行：`player-app.exe <文件或URL>` 即启动播放（第二实例会把路径转发给已运行实例）。

常用组合：

```powershell
# 倍速是否真的 2 倍速（看 [sync] 里 video 与 wall clock 的比例）
$env:WP_SPEED=2;   build\Release\player-app.exe t.mp4 2> t2x.log
# seek 后不花屏、drift 不飘
$env:WP_SEEK_AT=5; $env:WP_SEEK_TO=600; build\Release\player-app.exe t.mp4 2> seek.log
# 连播 + 截图取证
$env:WP_PLAYLIST="a.mp4,b.mp4,c.mp4"; $env:WP_SHOT="20,shot.png"; build\Release\player-app.exe 2> pl.log
# 长跑（soak）
$env:WP_LOOP=1; $env:WP_SPEED=2;   build\Release\player-app.exe 2> soak.log
```

> **历史遗留**：早期 soak 记录里写的 `WP_TEST=1` **代码里从未解析过**，是无效变量
> （`docs/SOAK-R23.md` 已修正）。加新钩子请顺手更新本文档与 USER-GUIDE。

## 4. 单元测试与组件回归

在仓库根目录用 PowerShell 运行 `./scripts/ci-check.ps1 -Fast`。脚本检查依赖、文档和打包逻辑，编译主程序并执行下列 12 套测试；不生成安装包，不做界面冒烟。仅校验文档用 `./scripts/check-ledger.ps1`。

| 排查范围 | 测试目标 |
|---|---|
| 时钟、音频、倍速 | `wp-core-tests`、`wp-audio-tests`、`wp-tempo-tests` |
| 字幕、弹幕、色彩 | `wp-srt-tests`、`wp-ass-tests`、`wp-danmaku-tests`、`wp-color-tests` |
| 队列、时间轴 | `wp-packet-tests`、`wp-timeline-tests` |
| 进程、桥接层、片段导出 | `wp-process-tests`、`wp-bridge-tests`、`wp-clip-tests` |

**短片重开后从错误位置播放**：先区分两种相反的预期。用 `t_ts_offset.ts` 验证：上次跳转尚未执行就重开、且没有新目标，首帧应接近 0；明确调用 `startAt(4.0)` 则应跳过开头。R100 该素材的首个解码帧为 2.760 秒，不代表精确切点。只检查播放是否经过第 4 秒会让从头顺播也通过。

**验证边界**：组件回归不能代替阻塞网络拖动、片尾回拖、连续换片和长片段导出的界面操作。验收条件按 [待验台账](OPEN-ITEMS.md) 的 O-26、O-27、O-28、O-10 执行。

以下为单独运行两套测试的示例：

```powershell
cmake --build build --config Release --target wp-core-tests
$env:SDL_AUDIODRIVER = "dummy"
build\Release\wp-core-tests.exe      # 期望 ALL PASSED

cmake --build build --config Release --target wp-srt-tests
build\Release\wp-srt-tests.exe
```

纪律：**用例只增不减**。为跑通而删/改既有用例等于掩盖回归（改 core 契约时要同时加断言，
必要时把修复回退一次确认断言会变红——变异验证）。

## 5. soak 长跑（1 小时，验收稳定性）

方法（runner 已入库，2026-09-14 短程自检通过）：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\soak.ps1 -Minutes 60                 # 默认 3 集循环 + 2x
powershell -ExecutionPolicy Bypass -File scripts\soak.ps1 -Minutes 1 -SampleSec 5    # 快速自检
bash scripts/soak-analyze.sh "$env:TEMP\soak.log" "$env:TEMP\soak_mem.csv"           # 出下面这些判据
```

- 脚本每 `SampleSec` 秒采样工作集/句柄到 `<Tag>_mem.csv`，到点强杀并写 `<Tag>_done.txt`
- **长跑必须脱离会话拉起**：经 WMI `Invoke-CimMethod -ClassName Win32_Process -MethodName Create`
  （脚本头部有一行现成示例）——否则 runner 会随终端/会话被回收
- 默认跑 `third_party\testmedia` 的 t1/t2/t3；换片源用 `-Playlist a.mp4,b.mp4,c.mp4`

判据（`soak-analyze.sh` 直接打印）：

| 指标 | 合格线 |
|---|---|
| 崩溃/异常 | **0** |
| `drift` | 稳态 \|drift\| < 0.1s，瞬时抖动后自愈 |
| `underruns` | 稳态 0；换片瞬时集中出现属正常 |
| 工作集 | 前期预热允许上升，后半段**必须走平**（无无界增长） |
| 句柄数 | 首尾对比**不增长** |

> R23 那次的完整数据见 [SOAK-R23.md](SOAK-R23.md)（1086 次换片 / 0 崩溃 / drift avg -0.063s）。
> 脚本 2026-09-14 从 Temp 抢救入库并短程自检（1 分钟跑出 8 次换片 + 有效采样）。

## 6. 泄漏体检（open/close 压测）

```powershell
powershell -ExecutionPolicy Bypass -File scripts\leakcheck.ps1 -Loops 200
bash scripts/soak-analyze.sh "$env:TEMP\leak.log" "$env:TEMP\leak_mem.csv"
```

脚本把 `WP_OPENCLOSE=<Loops>` 与 `WP_QUIT_AFTER`（按 `Loops × SecPerOpen + MarginSec` 推算）一起设好，
先采 5 个基线样本再进循环段；连续 open 200 次（每次内部都会 stop/close 上一个文件）压 reopen 全路径。

> **基线口径**：取 **run 段前 5 样本均值**，不取 `base` 段——`base` 那 5 秒还在启动预热
> （句柄 1145→1854），拿它当基线会假报 +700 增长。判据：**句柄首尾持平**即无资源泄漏
> （R23 实测 1865 → 1866，Δ+1）。

## 7. 崩溃定位

四件工具，按"你手上有什么信息"选：

### 7.1 内置崩溃处理器（默认就有）

`main.cpp:26-50` 注册了 `SetUnhandledExceptionFilter`：访问违例时直接往 stderr 打
异常码、指令地址和**带符号的调用栈**（dbghelp `SymFromAddr`）：

```
[crash] 异常 0xc0000005 @ 00007ff6xxxxxxxx
[crash] #00 VideoRhiItem::presentYuv + 0xa7
```

### 7.2 只有裸 RVA 时 → `scripts\resolve_rva.py`

```powershell
# 直接传 RVA（十六进制；崩溃日志里 player-app.exe+0x3624 的 +0x 后面那段）
python scripts\resolve_rva.py 0x3624 0x4a2e

# 可带标签，方便对着多份崩溃报告看
python scripts\resolve_rva.py 0x11adc="崩溃#10" 0xf3fc

# 换 map（比如 RelWithDebInfo 构建树）
python scripts\resolve_rva.py --map build-rwdi\RelWithDebInfo\player-app.map 0x3624

# 不带 RVA：只打印 map 概况（首选基址 / .text RVA / 符号数），用于确认 map 能不能用
python scripts\resolve_rva.py
```

它解析 map 的 `section-0001` 符号表，从 map 头部读"首选基址"、推出 `.text` RVA，
再把传入的 RVA 逐个反解成 `符号 + 段内偏移 (span)`；符号落在 span 之外会额外警告
（提示该 RVA 可能不属于本次构建）。

> **⚠️ 铁律：map 必须与崩溃的那个 exe 同一次链接产出。**
> 反解结果是否可信，先用 `ls -l build\Release\player-app.map player-app.exe` 对时间戳——
> **map 比 exe 旧就是错的**（本项目已在 CMake 里给 player-app 开了 `/MAP`，
> 只要重建一次就同步；历史上有过 12 小时陈旧的 map 留在目录里差点被当依据）。

### 7.3 Windows 事件日志（WER）

```powershell
powershell -ExecutionPolicy Bypass -File scripts\crashinfo.ps1    # 最近 20 条里挑"故障模块"类 4 行摘要
powershell -ExecutionPolicy Bypass -File scripts\crashdetail.ps1  # 最近 2 条的时间 + 前 14 行全文
```

### 7.4 内存毒值扫描 → `scripts\poison_check.py`

```powershell
python scripts\poison_check.py build\Release\player-app.exe
# 输出：player-app.exe: size=... LE@0x... BE@0x...
```

在 exe 里按小端/大端搜 `0xADABAC08` 魔数，用于排查注入的 poison 标记是否有残留。

## 8. 症状 → 排查路径（速查）

| 症状 | 先看 | 常见根因 |
|---|---|---|
| 黑屏 | `[rhi] 首帧 YUV WxH` 有没有（**GPU 路径的正向锚点**）、`[video] 首帧到达 provider`（**仅 RGB 回退路径**会打）、`[rhi]` 有无 attach/shader 报错 | 帧回调没接上（两条锚点都没有）、GPU 渲染件未 attach 或被回退、provider 没被 QML 取图 |
| 有画面没声音 | `[audio] 设备已打开`、`underruns`、`[audio] audio_loop 退出循环` | 设备打开失败被静默降级、缓冲clear后没恢复、时钟基准错乱 |
| seek 后花屏/位置错 | `[seek] -> ... 完成`、`[sync]` | seek 三件套漏做（清两队列 + flush 解码器 + 清音频缓冲） |
| 崩溃 | `[crash]` 栈 → `resolve_rva.py` | 跨线程 UI 调用、悬垂引用捕获、flush 线程错位（见 PITFALLS） |
| 卡死（无响应但没崩） | 栈里是否在 `join()` | 解码线程内同步调 `stop()/open()` → **join 自己** |
| drift 跑飞 | `[sync]` 序列 | 时钟基准未重置、atempo 尾部未冲刷、播放列表循环分支没接 |
| 日志刷跨线程警告 | stderr 里的 `Updates can only be scheduled` | 非 GUI 线程直接调 `update()` |
| 启动报缺 Qt 插件 | — | 便携包缺 `platforms\qwindows.dll`，重跑 `scripts\package.ps1` |

## 9. 打包与分发验证

```powershell
# 二选一；版本取自构建配置，产物位于 dist。安装器模板需先由脚本替换占位符。
powershell -File scripts\package.ps1             # 便携目录和压缩包
powershell -File scripts\package.ps1 -Installer  # 额外生成安装包，需安装 Inno Setup
```

验证要点：在**干净目录**（或干净机器）解压便携包直接跑——缺 `platforms\qwindows.dll`
会以 "could not find the Qt platform plugin" 拒绝启动，这是便携包最常见的翻车点。

## 10. 这个项目实际在用的工作节奏

1. **先规划进 PLAN**（`docs/PLAN.md` 每轮有任务与验收标准），再动手；
2. 实现 → **真实运行验证**（不是"看起来对"）；
3. 把过程写成文档追加节（ARCHITECTURE 加踩坑表行、稳定性轮次写 SOAK 报告）；
4. 提交信息写清**根因与修法**（后来 review 的人最需要这个）；
5. 一轮一个提交，便于回溯定位。
