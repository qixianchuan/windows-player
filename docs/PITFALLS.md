# 踩坑集（PITFALLS）

> 现象 → 根因 → 修法 → 出处。**动手写新功能前先扫一遍第 0 节"线程铁律"**，
> 那里的每一条都有真实崩溃/警告案例。
> 架构与线程模型看 [ARCHITECTURE.md](ARCHITECTURE.md)，排查手法看 [DEBUGGING.md](DEBUGGING.md)。

## 0. 线程铁律（违反必出问题）

| # | 铁律 | 违规后果（真实案例） |
|---|---|---|
| 1 | **解码/回调线程内禁止同步调 `stop()` / `open()`** | EOF 回调直接换片 → 音频线程 `join` 自己 → `std::system_error` → 进程 abort。修法是 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 切回主线程再换片（`PlayerController.cpp:66-77`） |
| 2 | **非 GUI 线程禁止直接 `QQuickItem::update()`** | R23 体检：视频解码线程直接 `update()` 刷出 **79,054 条** `Updates can only be scheduled from GUI thread` 警告，长跑后恶化为一次 `0xc0000005`。修法是 QueuedConnection 投递（`VideoRhiItem.cpp:43`） |
| 3 | **`avcodec_flush_buffers` 只能由持有该 codec 的线程调用** | 跨线程 flush 触发 FFmpeg `async_lock` 断言（R11 专项，见 ARCHITECTURE 的 R11 节；调用点 `VideoPlayer.cpp:172-176,318-319,458-459`） |
| 4 | **`avformat_seek_file` / `av_read_frame` 共用同一个 `AVFormatContext`，只允许 demux 线程碰** | UI 线程直接 seek → 跳转落点错乱。所以 UI 只投 `atomic` 请求，demux 循环在读包间隙消费（`VideoPlayer.cpp:129,314`） |
| 5 | **跨线程回调要操作 UI/QML 一律先切回主线程** | 帧/YUV/position/EOF/内挂字幕都是跨线程来的；信号槽自动排队，裸函数调用不会（`PlayerController.cpp:45-85`） |
| 6 | **Lambda 禁止捕获悬垂引用** | R22 根因：`recentChanged` lambda 捕获了局部引用，持有者先析构 → 长跑必崩。改成值捕获/`this` + 生命周期校验 |
| 7 | **共享状态一律 mutex/atomic，禁止 sleep 轮询** | 队列用条件变量（`PacketQueue.h`）、时钟/请求用 atomic（`VideoPlayer.h:162-179`） |

## 1. FFmpeg / 内核

| 现象 | 根因与修法 | 出处 |
|---|---|---|
| 链接失败（MSVC 修饰名对不上） | 所有 `libav*`/`libsw*` 头必须包在 `extern "C"` 里；`av_image_fill_arrays` 需显式 `libavutil/imgutils.h`，opt 系列需 `libavutil/opt.h` | `VideoPlayer.h:6-13` |
| segfault 在 `swr_convert` | planar 格式（fltp）每声道一个平面，**必须传 `aframe->extended_data`**；自建单元素数组会让 swr 读越界的 `in_ptr[1]`（栈垃圾指针） | `VideoPlayer.cpp` handle_audio_frame |
| 倍速滤镜建不起来：`Option not found` | `avfilter_graph_create_filter` 的 args **只传 `tempo=X`**，再带 `atempo=` 前缀会被当成不存在的选项 | `AudioTempo.cpp:20-22` |
| 倍速 >2 或 <0.5 失效 | atempo 单级只支持 `[0.5, 2.0]`，越界要**拆成多级串联**（4.0 → 两级 2.0） | `AudioTempo.cpp:23-36` |
| 倍速下时钟回退一截 | atempo 一次 push 可能吐多块，**只有首块带真实 pts**；`write()` 对无 pts 的续块必须按内容秒累计（否则 `clock()` 缺掉这一块时长）。已有单测 `wp-core-tests` 兜底 | `AudioOutput.cpp:90-99` |
| seek 必然失败 | `avformat_seek_file` 的 `max_ts` **必须传目标时刻**（传 0 会把允许范围锁死在 ts≤0） | `VideoPlayer.cpp` do_seek |
| seek 后花屏 / 位置错乱 | 三件套缺一不可：清两个 packet 队列 + `avcodec_flush_buffers` + 音频环形缓冲 `clear`（时钟基准重置）；且必须在 demux 线程内做 | `VideoPlayer.cpp` do_seek |
| EOF 连播只生效一次 | `eof_fired_` 这类"只触发一次"标志**必须在 `open()` 里复位**，否则同一实例换片后 EOF 被吞，连播止于第 2 集 | `VideoPlayer.cpp:115` |
| 早期参考代码编译不过 | 网上教程多用已废弃的 `avcodec_decode_video2`；只认 `send_packet`/`receive_frame` 新 API | PLAN §3 |
| 硬解不可用 | D3D11VA 协商失败要**自动回退软解**，不能直接用；NV12→YUV 转换路径与软解不同 | `VideoPlayer.cpp:98-120,510-530` |

## 2. Qt / QML

| 现象 | 根因与修法 | 出处 |
|---|---|---|
| QML 模块加载不到 | QML 文件与 CMakeLists 不同目录时必须 `QT_RESOURCE_ALIAS` 重映射；`loadFromModule` 需 `qt_policy(SET QTP0001 NEW)`（资源放 `/qt/qml` 前缀） | ARCHITECTURE 踩坑表 |
| 视频区黑屏（拿到 0×0） | QML 取图片真实尺寸要用 `implicitWidth/implicitHeight`；`sourceSize` 是**输入属性**（默认 0×0），拿它自适应会黑屏 | `Main.qml:32-45` |
| 黑屏（信号接不到） | `main.cpp` 注入的上下文属性必须**裸名**引用；写 `root.controller` 会解析成 `undefined` | `Main.qml:48-53` |
| 文件夹导入静默失效 | QML 里调 C++ 的 `Q_INVOKABLE` 必须限定宿主对象（`controller.lsDir(...)`），裸名 `lsDir(...)` 解析不到、只报 warning | `Main.qml:884` |
| 控制栏自定义背景不生效 | 默认 native style（Windows）不支持 `background` 自定义，会刷 "The current style does not support customization" 并回退默认外观（soak 的最大噪音源） | `Main.qml` Slider/Frame |
| 跨线程 UI 调用崩溃 | 铁律 #2 | SOAK-R23 §3 |

## 3. 构建 / 环境

| 现象 | 根因与修法 |
|---|---|
| 满屏语法错误（C2059/C2065，连 STL 头都报错） | 源码是 UTF-8，**不链 Qt 的 target 不会继承 Qt6::Core 的 `/utf-8`**，MSVC 按码页 936 解析中文注释会吃掉行尾换行 → 必须显式 `target_compile_options(... /utf-8)`（`probe`/`wp-core-tests`/`wp-srt-tests` 都有） |
| `MSB6001: 已添加项。字典中的关键字"Path"所添加的关键字"PATH"` | 进程环境里存在**大小写重复**的变量（`Path`/`PATH`、`HTTP_PROXY`/`http_proxy`…），.NET 用大小写敏感表装载 env 直接抛异常。构建前先去重（见 DEBUGGING 或 shell 里清理）。**同一个坑还会打中 `Start-Process -RedirectStandard*`**（它内部同样装 env）——表现为启动的进程句柄/工作集读出来是 0 或空、stderr 重定向文件 0 字节，看起来像"程序没跑"，其实是 Start-Process 抛了没被看见的异常 |
| `.ps1` 改动后报莫名语法错误 | PowerShell 5.1 对**无 BOM 的 UTF-8 脚本按本地码页(936)解析**，中文注释的字节会吃掉行尾换行/引号 → 连带报一堆"表达式无效/缺少终止符"。仓里 `package.ps1` 是带 BOM 的，新写的 `.ps1` 必须同样**存成 UTF-8 with BOM**（脚本类文件与 C++ 的 `/utf-8` 是同一个坑的两副面孔） |
| 单测"改了代码还是绿的" | `EXCLUDE_FROM_ALL` 的 target 不在 ALL 里，`cmake --build build` 不会重建它们 → 必须显式 `--target wp-core-tests` |
| 命令行看日志中文乱码 | 中文 Windows 控制台码页是 GBK；源码 UTF-8 → MSVC 按 936 存字面量，重定向出来的字节按 UTF-8 读才对。排查只认 ASCII 关键字即可 |
| 重新构建时 Qt 找不到 | 用 `aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 --archives qtbase qtdeclarative -O third_party/qt`（免登录） |

## 4. 打包 / 分发 / 仓库

| 现象 | 根因与修法 |
|---|---|
| 便携包在干净机器上拒绝启动 | 缺 `platforms\qwindows.dll` 平台插件（`package.ps1` 有兜底从 Qt 安装目录补拷）；另需 MSVC 运行时 `vcruntime140*.dll`/`msvcp140.dll` |
| 打包目录残留 | `dist\windows-player-1.0.0-portable\` 是 `package.ps1` **自己先删再建**的中间产物，可放心清 |
| `git add -A` 差点提交近 1G 产物 | `.gitignore` 只写了 `build/`，漏了 `build-*/` 与 `dist/` |
| 忽略规则静默失效 | **`.gitignore` 不支持行尾注释**：`build-*/   # 注释` 会把 `#` 之后全当成模式的一部分 → 规则不生效。必须注释独占一行；改完用 `git check-ignore -v <path>` 逐条验证 |
| 反解崩溃地址对不上符号 | `player-app.map` 必须与崩溃的 exe **同一次链接产出**；map 比 exe 旧就是错的。已给 player-app 开 `/MAP` |

## 5. 文档体检待修项（2026-09-13 体检发现 → 2026-09-14 已清账）

> 2026-09-13 补写文档时体检出 12 项"不影响使用但会误导 / 将来会踩"的问题，2026-09-14 一次性清完，
> 记为 **R24 收尾**（R25 已被 libass 占用）。下表保留体检时的**原始描述**，便于日后回溯
> "当时为什么这么改"。

| 问题（体检时的原文） | 位置 | 处理 |
|---|---|---|
| 控制栏第一个按钮文案是 **"R2验证"**，实际行为=打开文件 | `Main.qml:433` | ✅ 文案改回"打开文件" |
| 媒体库进度角标恒不显示：`updatePosition` 全项目无调用者 | `MediaLibrary::updatePosition` ↔ `Main.qml:973` | ✅ 接线（`main.cpp` 起 5s 节流定时器）。**不能**直接接 `positionChanged`——它是**每帧**（且在解码线程）发射的，直连会变成每帧写一次 library.json |
| 同上：路径口径不一致（体检时未发现，接线时才暴露） | `MediaLibrary::find` | ✅ 新增 `samePath()` 归一比较（`C:/a.mp4` vs `C:\a.mp4`，且 Windows 大小写不敏感）。不修的话，"打开文件"（`QUrl::toString` 给正斜杠）播的片子与库里反斜杠条目永远匹配不上，进度照样挂不上 |
| 丢帧阈值注释与实现不符（注释写 0.04s，实际 `kDropThreshold = 0.10`） | `VideoPlayer.cpp:445` | ✅ 注释改为与实现一致 |
| 硬编码开发机绝对路径 | `MediaLibrary::toolPath` | ✅ 删除；只留 exe 同目录 + 相对仓库路径（`build/<cfg>/../../third_party/ffmpeg/bin`），新增 `WP_FFMPEG_DIR` 显式覆盖 |
| AppID 与仓库身份不一致（`AtomGit.windows-player`，仓库那个时期还在 AtomGit） | `main.cpp` `JumpList::kAppId` | ✅ 统一为 `Qixianchuan.WindowsPlayer`；并给 `ensureShortcut()` 加 AppID 校验——**不一致就重建 .lnk**。只改常量不重建的话，旧 AppID 会留在快捷方式里，`AppendCategory` 静默失败（跳列表直接消失） |
| 死代码：`st/pts` 重复计算（下一行 `handle_audio_frame` 内部重算） | `VideoPlayer.cpp:330` | ✅ 删 |
| 死代码：`VideoRhiItem::setActive` / `PlayerController::perf()` / `AudioOutput::is_open()` 无调用者 | 三处 | ✅ 全删。`setActive` 还顺手消掉一个隐患：它是唯一会在**非 GUI 线程**调 `update()` 的函数（违反铁律 #5，参见 §0） |
| 空转通配扫描（`entryList` 拿到的 `files` 立刻 `Q_UNUSED`） | `MediaLibrary::scan` | ✅ 删 |
| 重复 include（`<algorithm>`、`<memory>` 各出现两次） | `PlayerController.cpp` / `main.cpp` | ✅ 清 |
| 崩溃反解脚本把待查 RVA 写死在源码列表里，每次排查都要改脚本 | `scripts/resolve_rva.py` | ✅ 改 argparse：`resolve_rva.py 0x3624 0x4a2e`，可带 `=标签`、可 `--map` 换 map；并从 map 头部解析"首选基址"而非硬编码 `0x140000000` |
| GPU 路径首帧没有正向日志（黑屏时无法判断 GPU 是否真收到帧） | `VideoRhiItem::presentYuv` | ✅ 首帧打一行 `[rhi] 首帧 YUV WxH -> GPU 直渲路径激活`（原子标志保证只打一次） |

**有意不处理的**：当前 `settings.json` 里 `volume: 0` —— 那是用户自己的音量设置而不是缺陷，
只是启动即静音容易被误判成"没声音"。

## 6. R25 libass 特效字幕（2026-09-23 补完）

接手时的状态：`src/bridge/AssRenderer.{h,cpp}` 已落地但**全仓零引用**，CMake 也已接入
`third_party/libass`（`HAVE_LIBASS`），却没有任何调用方 —— 典型的"最后一跳没接"
（`git status` 里只有这两个 `??` 文件 + `CMakeLists.txt` 的 `M`）。补完过程中实测出的坑：

### 6.1 `ASS_Image::color` 不需要任何转置（本轮最坑的一条）

libass 头文件只写 "Bitmap color and alpha, RGBA"，实际布局是 **`0xRRGGBBAA`**
（R 在**最高**字节、A 在最低字节），与 ASS 文本里的 `&HAABBGGRR`（RR 在最低字节）**相反**。

实测锚点：ASS 样式 `PrimaryColour=&H00A1B2C3` 渲染出的 `color == 0xC3B2A100`。

坑的形态：补完时按"输入是 ASS 原始整数"又转了一次，等价于把颜色再旋 8 位 ——
红字（`0xFF000000`）被解成 `(0,0,0,255)` 显示**黑**，绿字（`0x00FF0000`）被解成
`(0,0,255)` 显示**蓝**。**不报错、不崩、单测还全绿**（单测跟着同一个错误假设写），
只有截图像素取色才能发现：视频彩条里的蓝是 `(5,3,228)`，而字幕的蓝是纯 `(0,0,255)`。

### 6.2 `bitmap` 是 1 字节/像素的覆盖度，不是 RGBA 像素

- 保证分配长度只有 `stride*(h-1)+w`，**最后一行不 padding 到 stride**，
  按 `stride*h` 拷贝会越界读（半成品正是这么写的）
- 逐像素读 `mask[dy*stride + dx]`（`dx < w`）的最大下标是 `(h-1)*stride + w - 1`，
  正好落在保证范围内 —— 所以"不缓存 mask、当场合成"天然安全
- alpha 沿用 ASS 的**反向**语义：`color & 0xFF == 0x00` 是**不透明**，`0xFF` 才是全透明
  → 真实不透明度 `= 255 - (color & 0xFF)`

### 6.3 `ass_read_memory` 的第 4 个参数是 **codepage**，不是格式名

把它当 `"ass"`/`"srt"` 传，等于让 libass 去做一次无意义的码页转换。
输入已是 UTF-8 时应当传 `nullptr`。

### 6.4 `ass_set_fonts_dir` 必须在 `ass_set_fonts` **之前**

`ass_set_fonts_dir` 只写 library 的字段，真正的字体扫描发生在 `ass_set_fonts` 里。
顺序写反会让 `fonts_dir` 永远只对"下一次 provider 初始化"生效。

### 6.5 `provider=NONE` 时 `default_font` 是必填的

文档原话：*Must be supplied if all system fontproviders are disabled or unavailable*。
传 `nullptr` 会退化成"整个 fonts_dir 全目录扫描"，实测每次装载要去打开 Windows\Fonts 下
**数百个**老式 `.fon` 位图字体，并刷出 **≈39KB** 的 `Error getting metadata for embedded font`
噪音（几千行），把真正的报错淹没。修法：给 `default_font`（并按优先级挑中文可用的
`msyh.ttc` → `simhei.ttf` → `simsun.ttc` → `arial.ttf`）+ 在 message callback 里
**定向过滤**这几条已知噪音（逐条注明原因，不是一刀切静音；实测日志 39100 → 987 字节）。

### 6.6 逐条 `ass_process_data` 是 O(n²)

每条事件都会重新解析一遍 `[Script Info]` / `[V4+ Styles]` 段。srt→ASS 应当**拼好整份
文本后一次性 `ass_read_memory`**。半成品按条喂，千条 srt 会明显卡顿。

### 6.7 srt 转 ASS 的时间码要四舍五入

`12.34` 的 double 是 `12.3399999999999999`，`(int)(f*100)` 得到 `1233`
→ 整行字幕早出现 10ms。必须先 `llround` 到百分秒整数再拆分。

### 6.8 `ass.lib` 与 `bin/` 里的 DLL 名不匹配（构建期不报，运行期直接起不来）

半成品准备的导入库是从 `ass.dll` 生成的（exe 导入表里写死 `ass.dll`），而
`third_party/libass/bin/` 放的是 MSYS2 的 **`libass-9.dll`** → exe **启动即失败**
（`EXIT=127`，且 Windows 只报"找不到指定模块"，不说是哪一个）。
此外该包的依赖链还缺约 10 个传递依赖（`libiconv-2` / `libunibreak-7` / `zlib1` /
`libgcc_s_seh-1` / `libgraphite2` / `libexpat-1` …），必须整链补齐。
**跨快照混用 MSYS2 的 DLL 不行**：freetype ↔ harfbuzz 互相依赖，版本不齐就双双加载失败
（实测拿 Tesseract-OCR 自带的 mingw64 DLL 去配作者的 libass 就加载不了）。

修法与可复现步骤见 [`scripts/fetch-libass-runtime.ps1`](../scripts/fetch-libass-runtime.ps1)：
1. 从 MSYS2 **同一个快照**取 libass / fontconfig / freetype / fribidi / harfbuzz /
   glib2 / pcre2 / libffi / libunibreak / gcc-libs 等包
2. 用 `pefile` 递归解析导入表，补齐到"缺失的非系统依赖 = 0"
3. 用 `lib.exe /def:ass.def /machine:x64 /out:ass.lib` 从 DLL 导出表重建导入库
   （`.def` 首行必须写 `LIBRARY libass-9.dll`，否则 lib.exe 会用 def 文件名推测出 `ass.dll`）

### 6.9 垂直偏移的口径两端相反

QML 侧是 `bottomMargin = 80 + offsetY`（offsetY 越大字幕越靠上），
libass 侧是"位图**向下**平移的像素数"，必须取反 ——
否则设置页的"上移"按钮会把字幕往下推（不报错，只是方向相反）。

连带效应：srt 转换的字幕 `MarginV` 太贴底时，用户只要往下调一点偏移就整行出画，
看起来像"字幕功能失效"。实测 `MarginV=12` + 持久化的 `subOffsetY=-60` 即触发
（srt 字幕整行不见、而 .ass 素材因为字号大位置高不受影响，很容易误判成 srt 路径有 bug）。
默认值已按 QML 口径对齐（见 §6.12 的量纲换算，最终取 `MarginV=38`）。

### 6.11 GPU 字幕层接管后，内挂字幕流整块消失（补完过程中自己引入又自己发现的回归）

`subtitleGpuActive` 的语义是"libass 接管了字幕绘制"，QML 据此隐藏纯文本字幕层。
但 R25 首版只把**外挂**字幕（`loadSubtitle` 那条路）喂给了 libass，**内挂字幕流**
（`internalSubs_`，由 demux 逐块经 `subtitle_callback` 到达）仍然只走到 QML 文本层 ——
于是 GPU 路径生效时：QML 层被隐藏 + libass 的 track 是空的 = **内挂字幕完全不可见**。
这类回归不报错、不崩、单测也测不到（它是"两个各自正确的模块拼起来的组合行为"）。

验证方式（可复现）：
```bash
ffmpeg -i x.mp4 -i y.srt -c:v copy -c:s mov_text out.mp4   # SUBTITLE_TEXT 分支
ffmpeg -i x.mp4 -i y.srt -c:v copy -c:s srt out.mkv        # r->ass 分支
```
截图后**数下半屏的近白像素**：修复前 **0**，修复后 **11729**（外挂参照 11743）。
两种内挂格式都要试 —— 它们走的是 `VideoPlayer` 里两条不同的解码分支。

修法：内挂字幕走"**空 track + 增量追加事件**"（`beginStream()` + `appendEvent()`），
而不是每条都 `loadFromSrt()` 重建整条 track —— 内挂是流式到达、总条数不可预知，
重建既浪费又会打断当前正在显示的字幕。口径仍保持"外挂优先"（有外挂时不喂内挂）。

配套：`assFedInternal_` 标志 + `clearInternalSubs()`。切到无字幕轨 / 关闭内挂字幕时必须把
libass 里的内挂事件一并卸掉，否则字幕会赖着不走 —— 而此时 QML 文本层已被隐藏，
没有第二个人能顶替它把旧字幕擦掉。

### 6.12 `offsetY` 的量纲：窗口像素 vs 视频帧像素（差约 2.5 倍）

R17 的 `subtitleOffsetY` 在 QML 侧的用法是 `bottomMargin = 80 + offsetY`，单位是**窗口像素**；
libass 侧的平移是**视频帧像素**。首版把同一个数值直接转下去，等于把窗口像素当帧像素用。

实测现场（`subOffsetY = -60`、帧 640x360、显示区高约 600）：libass 路径下字幕整行被推出画面
（截图只剩贴着底边的一条细边，近白像素 **234**），而同一设置在 QML 路径下只是让字幕贴近
底边、依旧可见。用户侧的表现会是"GPU 字幕模式下字幕时有时无"。

修法：按 `offsetY_frame = offsetY_win * frameH / videoAreaH` 换算。显示区高度由
`attachRhiItem` 缓存成 atomic —— 不要图省事在视频线程直接读 `QQuickItem::height()`，
GUI 对象的属性不该跨线程碰。
连带把默认 `MarginV` 从 25 调到 **38**：25 是按"帧高比例"倒推的，38 才是按
"80 窗口像素 ÷ 显示区 600 × 帧 360 = 48 帧像素 → 48 / (360/288) = 38.4"对齐 QML 的视觉位置。
换算后同一份 `-60` 设置下，内挂/外挂两种来源的近白像素数一致（11729 vs 11743，差值即抗锯齿）。

### 6.10 本机构建：代理环境变量会让 MSBuild 直接崩

同时存在 `HTTPS_PROXY` 与 `https_proxy` 时，MSBuild 的 `TrackedVCToolTask` 会抛
`MSB6001 已添加项。字典中的关键字:"HTTPS_PROXY"所添加的关键字:"https_proxy"` ——
看起来像编译错误，其实与代码无关。构建前先 `env -u https_proxy -u http_proxy -u all_proxy`。

## 7. R26 弹幕体验（2026-09-23）

### 7.1 解析外部弹幕时别只取时间与颜色 —— 模式（p[1]）决定它该进哪条轨道

弹弹play / bilibili 的 `p` 字段是 `时间,模式,颜色,用户ID`。R19 只解析了 `p[0]` 与 `p[2]`，
**模式被静默丢弃** → 顶部固定、底部固定弹幕全部被当成滚动弹幕画出来。
**判据**：拿到外部数据格式时逐字段过一遍"这个字段没人用，是设计如此还是漏了"。

### 7.2 顶部/底部轨道池必须各自限定区间，否则两池在中段交叉

两池分别按 `y = 4 + slot*lineH`（从顶算）与 `y = height - lineH - 4 - slot*lineH`（从底算）
展开，且 `slot` 都取满 `trackCount` 时，它们会在中段相遇 ——
用户看到的是"顶部弹幕跑到屏幕下半部"。
修法：各占 `trackCount/4`（`rebuildTracks` 里让固定池长度独立于滚动池）。

### 7.3 动画 `duration` 固定 + 路程随内容变化 = 速度不一致 → 追尾压字

滚动弹幕的 `NumberAnimation` 若写死 `duration: 9000` 而 `from/to` 是"屏宽 → -自身宽"，
那么**路程 = 屏宽 + 自身宽**，于是**越宽的弹幕速度越快**：后放的宽弹幕会追上前面慢的
窄弹幕，同轨道出现压字（间距随时间缩成负值）。

修法：固定**速度** —— `v = 屏宽 / 基准时长`，每条按自身路程等比换算时长
（`duration = 基准 * (屏宽 + 自身宽) / 屏宽`）。同轨道前后间距恒定，永不追尾。
配套：轨道的"可再用时刻"必须用同一个 `v` 反推（`完全进入时间 = 自身宽 / v`），
否则释放条件与实际动画不同源，等于没修。
销毁定时器也要跟着 `animMs` 走，否则宽弹幕会被提前 destroy。

> 这条不报错、单测测不到；单帧截图里容易被当成"抗锯齿贴得近"而放过。
> 确认方法是**连续两帧对比同一轨道的间距**，或直接把公式推一遍。

### 7.4 文本宽度估算必须 CJK 感知

用 `字符数 × 字号 × 0.6` 估算弹幕宽度时，中文会被低估 30%+（中文是**全宽**字符），
轨道于是过早复用、相邻弹幕压字。正确做法按码位判断：
`CJK（> U+2E80）算 1.0 倍字号，其余算 0.55 倍`，再叠加安全间距。
`implicitWidth` 要一起取最大值 —— 对象刚 `createObject` 出来时它可能还是 0，
取 0 会让轨道瞬间复用。

### 7.5 屏蔽词过滤放在发送侧，不要放在拉取侧

放拉取侧（解析响应时就过滤）意味着用户改一次屏蔽词就得重新请求一遍弹幕源；
放**发送侧**（交给渲染层之前）天然即时生效，代价只是每条过一次子串匹配。

### 7.6 屏蔽词解析要按 UTF-8 序列识别全角标点

中文用户习惯用 `，` `；` 分隔。逐字节扫描会把它们的三个字节当成普通字符拼进词条，
于是 `"广告，剧透"` 变成一整个词、永远匹配不上。
必须按 `EF BC 8C`（，）/ `EF BC 9B`（；）三字节序列识别。

## 8. R27 音频输出：设备热切换与重采样（2026-09-23）

### 8.1 配了但没生效：soxr 在同率链路上完全不参与

R27 的原计划是"swr 重采样参数升级（soxr/双精度可配）"。动手前先写了独立探针
`src/tools/swr_bench.cpp` 验证前提：现状链路 `in_sample_rate == out_sample_rate`
且声道布局相同，libswresample 会走直通分支、把 `resampler=soxr` 静默忽略。

实测（4096 样本 × 2000 次迭代，`swr-bench.exe`；中文字符串在 GBK 控制台会乱码，数字不受影响）：

| 场景 | resampler=swr | soxr p=20 | soxr p=28 | 判读 |
|---|---|---|---|---|
| 44100→44100 | 30.9 ms | 31.5 ms（输出**逐字节相同**）| 31.0 ms（相同）| **直通，soxr 未被创建** |
| 48000→48000 | 31.0 ms | 31.1 ms（相同）| 34.9 ms（相同）| 同上 |
| 44100→48000 | 76.7 ms | 127.7 ms（不同）| 158.7 ms（不同）| soxr 生效，慢 2.07× |
| 22050→48000 | 156.1 ms | 192.9 ms（不同）| 243.1 ms（不同）| 慢 1.56× |
| 96000→48000 | 43.7 ms | 44.5 ms（不同）| 56.5 ms（不同）| 慢 1.29× |

结论与由它带来的设计变更：

- **源率 == 输出率时加 `resampler=soxr` 等于什么都没配**：不报错、不警告、输出逐字节相同。
  这类"静默失效"读代码和看日志都发现不了，只能做行为对照实验（改配置比输出 + 比耗时）。
- 因此本轮把**重采样职责从 SDL 收回到 FFmpeg**：设备按用户选的输出率打开（0 = 跟随源），
  `swr` 的 `out_sample_rate` 取**设备实际返回的率**（`AudioOutput::deviceRate()`），
  只在 `needsResample()` 为真时才设置 resampler/precision。日志显式写成
  `同率直通（重采样器设置不参与）` 或 `重采样 22050 -> 48000 Hz，重采样器 soxr(precision=28)`。
- 设置页在"选了 soxr 但当前同率"时给黄色提示（实测提示像素数 5330 ↔ 隐藏态 1525），
  免得把"配了没生效"当成 bug。
- 判定逻辑抽成 `core/AudioConfig.h::needsResample()`：可单测（wp-audio-tests 41 条断言）
  + 6/6 变异验证。

### 8.2 SDL_CloseAudioDevice 与回调互等：切换设备时的死锁

`SDL_CloseAudioDevice` 会等音频线程退出，而音频线程要先拿 `mu_` 才能读环形缓冲。
若切换流程**持有 `mu_`** 去关设备 → 主线程等线程退出、线程等锁 → 必然死锁。

两道对策：

1. `switching_` 原子标志：SDL 回调在**取锁之前**检查它，置位期间直接输出静音返回，
   让关闭流程立刻走完（`AudioOutput::sdl_callback` 的第一行判断）。
2. 切换流程自身不持锁调 close/open；缓冲状态的更新放在新设备就绪之后、单独加锁做。

### 8.3 "先关旧再开新"会把新设备的端点唤醒时间也算进静音窗口

首版顺序是 `close(旧) → open(新)`，实测总耗时 **294.3 ms**——大头是新设备的 WASAPI
端点初始化（设备从挂起唤醒时更慢，实测 ToDesk→Realtek 耳机一档高达 285.8 ms），
而这段时间旧设备已经不出声了，全是白等。

改成 `open(新) → close(旧) → unpause(新)` 后，旧设备一直输出到关闭那一刻：

| 切换 | 静音窗口 | 总耗时（开新 / 关旧） | 缓冲 |
|---|---|---|---|
| 默认 → 耳机 | **44.1 ms** | 137.5（93.4 / 44.1）| 未播 10.86s → 10.88s，保留 |
| 默认 → ToDesk 虚拟声卡 | **87.9 ms** | 144.2（56.3 / 87.9）| 10.86s → 10.89s，保留 |
| 默认 → 不存在的设备 | —（不切换）| 失败，原设备继续使用 | — |

安全性前提：`SDL_OpenAudioDevice` 成功后新设备处于暂停态、回调不会跑，
所以开新设备期间不会有第二个回调来抢环形缓冲里的数据。
顺序改成"先开新"还有个副作用是好的：**新设备打不开时旧设备根本没被碰过**，
天然零中断回退，不再需要"打不开就把原设备重开一遍"那套逻辑（那套本身又会造成一次中断）。

两个指标都要记：`lastSwitchMs()` 是总耗时（含端点唤醒），`lastSilenceMs()` 才是听感指标，
验收看的也是后者。

### 8.4 重采样引入内部延迟：必须重取输出上界 + EOF 冲刷

- `swr_get_out_samples()` 的结果随重采样比变化（44.1k→48k ≈ ×1.088，22.05k→48k ≈ ×2.18），
  固定 64KB 的 `conv_buf_` 在大帧上会不够。首版遇到就"丢一帧"——那会造成爆音 + 时钟跳变，
  改成按需 `av_realloc` 扩容。
- libswresample 重采样时按滤波器长度缓存若干样本，EOF 不冲刷就丢掉结尾。
  实测 `22050→48000 soxr(28)` 一次 EOF 冲出 **682 字节**（≈7ms @48k）。
  加 `[audio] EOF swr flush: N bytes` 日志把它变成可核对数字。
- 时钟自检判据：20 秒素材（22050Hz）重采样到 48000Hz 播放，`resume.json` 记录的位置是
  **19.9**。若把输入样本数当输出（22050 当 48000）会得到 9.2 或 43 —— 这条数字比对
  是"字节数/秒折算是否正确"最直接的证据。

### 8.5 Q_PROPERTY 依赖 open 后才确定的状态 → 必须显式 emit

`audioResamplingActive`（设置页据此提示 soxr 是否参与）依赖设备实际采样率，
而它只有 `open()` 之后才知道。首版忘了在 open 成功后发 `audioSettingsChanged`，
结果是**提示一直停在打开文件之前的旧值**（表现为"设了 48000 还在提示同率直通"）。
修法：`notifyAudioStateAfterOpen()` 在三条 open 路径（打开文件 / 换轨重开 / EOF 后 seek 重开）
末尾各调一次。

### 8.6 Qt Quick Layouts 宽度排查：把数值渲染出来，别目测截图

设置页加分组后出现"右侧控件像是被裁掉"，为此连试 5 种容器写法都没解决。
真正有效的做法是**把链路数值渲染成可见文本再截图读数**——`console.log` 被项目的
消息处理器拦掉了，用不了：

```
diag: dlg=420 avail=388 ci=388 col=388 colImp=360
```

数值全部正确 → 根本不是布局宽度问题。再用像素测量 Dialog 背景范围
（`(240,240,240)` 的 x 区间 = 407..1032，150% DPI 下 626 物理 = 420 逻辑），
发现文字最右只到 x=719、距内容右边界 1008 还有 **289 像素** —— 从头到尾没有裁切，
是低分辨率截图里的抗锯齿让末位字符看着像被切断。

**教训：QML 布局问题先用数值定位（渲染到可见 Label / 量背景像素区间），
不要靠肉眼判断截图里"像是被裁"。** 这与 §6 里"颜色通道转置时肉眼把蓝看成绿"是同一类错误。

顺带确认的三个真实约束（都不是宽度问题，但都会导致溢出）：

- ScrollView 的 `contentWidth` 在 Qt 6.8 会被 `contentItem.implicitWidth` 覆盖：
  直接放 ColumnLayout 时列宽落在"最长一行文字"上 → 需多包一层 Item 并钉住它的 `implicitWidth`。
- `Layout.minimumWidth` 未设时默认等于 `implicitWidth`（ComboBox 不可压缩），
  同一行的按钮会被挤出边界 → 给 fillWidth 的 ComboBox 显式设小值。
- 长文本 Label 必须给**有限的 `Layout.preferredWidth`**：只加 `wrapMode` 不会改变
  `implicitWidth`，列宽仍被单行文本撑开。

### 8.7 本轮新增的自动化钩子

| 钩子 | 用途 |
|---|---|
| `WP_AUDIO_SWITCH="<秒>:<设备名>"` | 播放中热切换输出设备，打印静音窗口/总耗时/underruns 增量（"默认"= 切回系统默认） |
| `WP_AUDIO_FAKE_REMOVE=<秒>` | 注入 `SDL_AUDIODEVICEREMOVED`，验证热插拔**不误切**（设备实际仍在时不应切） |
| `WP_SETTINGS=1` | 启动即打开设置对话框，配合 `WP_SHOT` 截图核对设置页布局 |
| `swr-bench`（构建目标） | 重采样器行为对照 + CPU 基准，见 §8.1 |

热插拔的自动切默认判据是"当前设备名不在 `SDL_GetNumAudioDevices` 列表里"，
不依赖事件里的 `which`（默认设备场景下语义绕）。真实拔设备需要物理条件，
本机用注入事件压的是"假阳性"那一侧：注入后仍用系统默认、未误切（实测通过）。

## 9. 稳定性专项轮次索引

完整的每轮任务与验收标准见 [PLAN.md](PLAN.md) 第 4 节；踩坑密集的几轮：

| 轮次 | 主题 | 根因/结论 |
|---|---|---|
| M3 | 音画同步 | 音频主时钟 + 有界队列背压；`drift ≤ 0.054s` |
| M4 | seek / 倍速 | seek 三件套 + demux 单线程约束；atempo 变速不变调 |
| R8 | 稳定性 | 坏文件/seek 压力；EOF-seek 修复；ASan 定位 `async_lock` 断言 |
| R11 | `async_lock` 断言 | `flush` 语义/线程归属（见 ARCHITECTURE R11 节） |
| R16 | soak 漂移 | **`onEof` 缺 `loopPlaylist` 分支** → soak 其实从未真正循环过；补分支后 drift 闭环 |
| R22 | 长跑崩溃 | `recentChanged` lambda **悬垂引用捕获** |
| R23 | 1h soak + 体检 | 解码线程直接 `update()` → 跨线程崩溃；修完警告归零（[SOAK-R23.md](SOAK-R23.md)） |
| R24 | 1.0 发布 | 更新检查 + 打包收官（[USER-GUIDE.md](USER-GUIDE.md) §2） |
| R25 | libass 特效字幕 | 接手半成品（AssRenderer 全仓零引用）；颜色转置 / alpha 反向 / codepage / 字体顺序 / DLL 名不匹配等 10 条（见上方 §6） |
| R26 | 弹幕体验 | 模式字段被丢弃 / 轨道池中段交叉 / 固定时长导致宽弹幕追尾 / CJK 宽度低估（见上方 §7） |
| R27 | 音频输出 | **soxr 在同率链路静默失效**（探针实测 5 档）/ 设备切换死锁与静音窗口 294→44ms / 重采样内部延迟与 EOF 冲刷 / Q_PROPERTY 缺通知 / QML 宽度排查方法论（见上方 §8） |
| 三轮评审 | 加固 | 遗留中危（do_seek 失败态/EOF 区分/帧尺寸重建）+ R70~R89 增量（ClipExporter time_base/switchDevice 竞争/黑帧时序/ffprobe 路径/HICON 时序/QML percent 解码与方法调用），详见 §11 |
| 第四轮 | 全量 code review（内核/桥接/应用） | **应用在本环境启动即不可用**（`Frame.color` 使 QML 模块加载失败 + `setPosition` 未定义 + 单例属性 undefined 致 70+ 处配色失效 + native 样式不支持 background 定制）+ 退出期堆损坏 0xc0000374（带锁的类被 `addImageProvider` 值复制）+ 分辨率切换 `sws_` 崩溃 + 1x 下均衡器静默失效 + 内核越界用 `QString` + 配置非原子写 + `previewPending_` 泄漏 + RHI 资源泄漏， + `Keys` 挂非 Item 致录制失效（守卫首日抓到），**29 条**（缺陷修复 26 + 工程新增 3；§11 + §12 + §13） |
| 第五轮 review | 失败路径与音频时钟一致性 | 时钟三消费者协议 / 解码错误不杀线程 / `FailedToStart` 不发 `finished`（§14） |
| 第六轮 review | 资源生命周期与跨片残留 | 硬解下载缓冲 / 1x 下 loudnorm·EQ 失效 / 打包门禁假红（§16） |
| 第七轮 review | 执行路径盲区与门禁假绿 | 无音轨 EOF 双出口 / 10bit 硬解格式 / CI 从未真跑（§17）；挂账由 R92 / R93 清偿（§19 / §20） |
| 第八轮 review | HDR 传递函数专项 | PQ 全白 / HLG 发灰两个 P0——数学代码需要不依赖 GPU 的 oracle（§18） |
| R90 | 设备状态提交 | "打开 + 校验"与"提交"拆开；`xxxLocked` 持锁约定（§15） |
| R91~R93 | 门禁加固 + 挂账清偿 | `wp-color-tests` / `check-ledger.ps1`；时间轴 0 基与 drain；QML 绑定的版本号属性（§18~§20） |
| R94 | 异步子进程看门狗 + 单实例转发身份校验 | `wp::watchProcess` 回调恰好一次；`FailedToStart` 同步回调下进度提示先于 `start()`；窗口级 AppID 才跨进程可读、类名族 ≠ 身份（§22） |
| R95 | 第五轮挂账清零（热键 / 原子写 / 构建 / 快捷方式 / 片段导出 / 声道布局） | `avformat_seek_file` 超界会 clamp 成功；`av_channel_layout_describe` 返回所需字节数、定长缓冲静默截断；`{autoprograms}` 随权限落用户/全机两个目录；`QSaveFile` 替代 remove+rename（§23） |

> review 轮的规模、清偿轮的去向与仍未关闭的条目，以 [PLAN.md](PLAN.md) §7 与 [OPEN-ITEMS.md](OPEN-ITEMS.md) 为准；本表只索引"哪一轮踩了什么坑"。

## 10. R28~R37 深水区批次（2026-09-23 补录）

> R28~R37 八轮的坑当时只在 PLAN 打卡里带过一句，本节统一落账。
> 学习要点（HDR 色度学/流拷贝/键位捕获）见 ARCHITECTURE.md 对应章节，此处只收"坑"。

### 10.1 HDR/10bit（R28）

- **10bit 源静默掉进 RGB24 CPU 回退**：帧分发只认 `YUV420P` 和 `hw_pix_fmt_`，
  `yuv420p10le` 两头不匹配 → 落进 M1 时代的 `sws_`→RGB24 兜底，画质性能双输且无任何日志。
  教训：**分发链新增路径时必须打日志标明走了哪条**——加归一化路径后靠
  `[video] xxx → YUV420P 归一化路径（R28）` 一行日志就能在实机确认命中。
- **`vframe_->format` 是 int 不是枚举**：直接传 `sws_getContext`/`av_get_pix_fmt_name`
  在 MSVC 下 C2664 硬报错（FFmpeg C API 的枚举参数不吃隐式 int），须显式 `(AVPixelFormat)`。
- **GLSL 编译期就查重名**：`hlgToLinear(vec3 c)` 的形参 `c` 与函数内 `const float c`
  重定义，glslang 直接拒绝烘焙且 MSBuild 报错信息不带文件上下文。shader 形参命名避开常量名。
- **std140 对齐**：ColorInfo 从 32B 扩到 48B 不是加多少用多少——`vec4 adjust` 必须
  16 字节对齐（偏移 32），C++ 侧 float 数组按 12 个 float 填，少填齐会在部分驱动上静默读错。

### 10.2 截图/片段截取（R30）

- **grabToImage 抓的不是"看到的画面"**：GPU 主路径（VideoRhiItem）、字幕层、弹幕层
  都是 RGB 兜底 Image 的**兄弟节点**——抓 Image 在 GPU 模式下截出黑图。
  改抓共同父容器（videoStage）整棵子树一并入图。教训：QML 截图抓"容器"不抓"图层"。
- **流拷贝的时基陷阱**：`-c copy` 语义下每个流有自己的 time_base，pts/dts/duration
  都要 `av_rescale_q` 换算再平移片段起点，漏掉一处播放器就显示天文数字时长。
  另：Windows 上 `QFile::rename` 不覆盖已存在文件，先删目标（library.json 同坑）。
- **快捷键键位盘冲突**：`[`/`]` 已被倍速占用，片段标记改用 I/O，A-B 循环用 Ctrl+L。
  新增快捷键前先 grep `sequence:`——QML Shortcut 同键不会报错，只是前者静默失效。

### 10.3 增量扫描/播放列表（R32/R33）

- **`QStringList::filter` 不接受 lambda**（Qt 的 QList 特化只收字符串模式），
  按谓词过滤要手写循环；编译错误报在模板深处不好读。
- **变量遮蔽**：`if (auto* e = find(p))` 与 else 分支的 `QVariantMap e` 同名，
  MSVC C2040 间接寻址级别不同——分支内变量重命名（ne）即可，教训是 if 初始化语句
  的作用域覆盖整个 if/else。

### 10.4 直播语义/键位（R34/R35）

- **直播流的 EOF 不是真 EOF**：HLS 列表刷新间隙 av_read_frame 会报 EOF，
  连播/暂停逻辑都会打断直播——EOF 处理入口必须先问 `isLive()`。
- **QML 不允许重复定义 `Component.onCompleted`**（Property value set multiple times，
  qmlcachegen 报错不带行号上下文）——第二个初始化块要合并进既有块。
- **QVariant 取 JSON 对象是 `toJsonObject()`** 不是 `toObject()`（后者是 JS value 的
  API），C2039"必须初始化 const 对象"这种连带报错容易把人带偏。
- **捕获态改键的按键独占**：改键面板打开时 `keysBlocked` 已禁用全部 Shortcut，
  `Keys.onPressed` 转发捕获才不会被全局快捷键抢走——依赖 H1 的既有约定。

### 10.5 A-B 循环/书签（R37）

- **A-B 门卫放在音频时钟推进处**（audio_loop 写完缓冲取 clock 之后），
  不放视频帧判断——音频即主时钟，回跳一次全管线跟随；门卫直接复用内核 `seek()`
  （只 flush 队列 + 写 `seek_req_`，实际定位在 demux 线程 `do_seek`），线程安全。
- **C++ 侧不要引用 QML 对象的方法**：`resumeTip.fmtTime()` 是 QML 里的东西，
  C++ 返回文案要自己写 `fmtTime37` 格式化——桥接层返回字符串，展示格式归 QML。
- **书签近 2s 去重 + 排序插入**：暂停挂机时连按快捷键会堆一堆同位置书签，
  插入前查前驱；写盘沿用"tmp + rename"原子模式（Windows rename 不覆盖，先删）。

## 11. 第三轮评审加固（遗留中危 + R70~R89 增量）

> 2026 接手后对全仓做多轮 code review，本节记第二轮遗留中危与 R70~R89 新功能引入的真实坑（均已修复、编译 + 单测 + qmllint 通过）。

### 11.1 核心管线 / FFmpeg

| 现象 | 根因与修法 | 出处 |
|---|---|---|
| 网络抖动一下就直接跳下一集 | `demux_loop` 把 `av_read_frame` 的**任何负返回值都当 EOF**。修法：区分 `AVERROR_EOF`（真播完）与 `EAGAIN`/`ETIMEDOUT`（瞬时，退避重试 ≤8 次），重试耗尽才置 `io_error_`；`onEof` 见 `isIoError()` 报错暂停、**不连播** | `VideoPlayer.cpp` demux_loop / `PlayerController.cpp` onEof |
| seek 失败后画面与进度条分叉 | `do_seek` 里容器定位失败时，队列/音频时钟**已被清空**却直接 return，从未知位置继续读包。修法：失败即把容器回跳到 seek 前位置 + 刷解码器参考帧链，`position_` 恢复一致 | `VideoPlayer.cpp` do_seek |
| 转码不规整文件花屏 / 越界写 | 帧尺寸中途变化（流内分辨率切换）时 `sws`/`rgb_buf_` 仍按 open 时探测尺寸 → `sws_scale` 越界。修法：收帧处比对 `vframe_->width/height`，变化即 `rebuild_video_buffers()` 重建缓冲与两条惰性 sws 链 | `VideoPlayer.cpp` video_loop / rebuild_video_buffers |
| 导出的 MP4 片段音频时长错乱、无法定位 | `ClipExporter` 的平移量 `outStart` 用 `streams[0]->time_base` 给**所有流**共用；MP4 视频 1/90000、音频 1/48000，音频 PTS 被减成负值。修法：**逐流**按 `os->time_base` 换算 | `ClipExporter.cpp` |
| 空容器导出崩溃 | `avformat_find_stream_info` 返回 ≥0 不代表 `nb_streams>0`；随后解 `out->streams[0]` 越界。修法：导出前判 `in->nb_streams==0` 直接报错返回 | `ClipExporter.cpp` |

### 11.2 音频设备切换

| 现象 | 根因与修法 | 出处 |
|---|---|---|
| 热切换设备瞬间的数据竞争（UB） | `switchDevice` 从未置 `switching_` 就调 `openDeviceLocked` 无锁改 `dev_/device_rate_/bps_`，而旧设备回调此刻仍持 `mu_` 读这些字段。修法：**先 `switching_.store(true)` 再开新设备**（回调见标志即不取锁输出静音），失败分支立即复位 | `AudioOutput.cpp` switchDevice |

### 11.3 桥接层 / Win32

| 现象 | 根因与修法 | 出处 |
|---|---|---|
| 开片头自动跳过失效（续播点又落回黑段） | R79 黑帧预扫**缓存命中是同步 `applyBlackResult`（内部 seek）**，`open()` 里排在续播 seek 之前会被续播覆盖。修法：`startBlackScan(path)` 移到续播 seek 之后 | `PlayerController.cpp` open |
| 开发环境播放列表时长/分辨率永不显示 | `ffmpegExe().replace("ffmpeg","ffprobe")` 是全局替换，把**目录名** `third_party/ffmpeg/` 也换成不存在的 `ffprobe/`。修法：取 `QFileInfo(ffmpegExe()).absolutePath() + "/ffprobe.exe"` | `PlayerController.cpp` mediaInfoBrief |
| 频繁暂停/播放偶发任务栏图标发黑、GDI 表错乱 | 修 HICON 泄漏时把 `DestroyIcon(old)` 放在 `ThumbBarUpdateButtons` **之前**，shell 只借用句柄需存活到 Update 完成。修法：**先 Update 成功再 Destroy 旧的**；Update 失败则回滚（销毁新建的、恢复旧的） | `main.cpp` updatePlayIcon |

### 11.4 QML

| 现象 | 根因与修法 | 出处 |
|---|---|---|
| 含空格/中文路径拖入/对话框打不开 | 手工 `url.toString().replace(/^file:\/\/\//,"")` **不解 percent 编码**，`%20`/中文变乱码路径查无此人。修法：统一用 `url.toLocalFile()`（自带解码 + 分隔符归一） | `Main.qml` DropArea / FileDialog / FolderDialog / importDialog |
| 悬停进度预览永远无图 | `currentFilePath` 是 `Q_INVOKABLE` **方法不是属性**，写成 `controller.currentFilePath`（漏括号）拿到函数对象：`!== ""` 守卫永真、传参变空串。修法：补 `()` | `Main.qml` onHoverFracChanged |
| 搜索结果条目文字空白 + `Binding loop for "text"` | ListModel 角色名叫 `text`，delegate 里 `Label { text: text }` 右侧优先解析到 Label 自身 → 自引用环。修法：角色改名 `line`，`text: line` | `Main.qml` 字幕搜索 |
| 改键后 F1 提示卡不刷新 | delegate 里直接 `controller.hotkeySequence(...)` 是函数调用，**无 NOTIFY 不可被追踪**，只在创建时求值一次。修法：改读反应性 map `root.hk[action]`（`settingsChanged` 时 `refreshHotkeys()` 刷新） | `Main.qml` hotkeyCard |
| 预设命名框/连拍参数框内输入被快捷键吞 | `keysBlocked` 门控只列了 `urlDialog`/`settingsDialog`，新增对话框漏纳。修法：门控涵盖**所有含输入框的对话框**（+ `presetNameDialog`/`burstDialog`） | `Main.qml` keysBlocked |

## 12. QML 单例与 Controls 样式的失效模式（2026-09-30 第四轮 review 踩坑）

> 这一节的坑有个共同特征：**代码看起来完全正确，qmllint 也不报错**，
> 但运行时整个模块起不来或整屏属性失效。都属于"不跑起来就发现不了"的类型。

### 12.1 `pragma Singleton` 的属性读取返回 undefined

| 症状 | 表现 |
|---|---|
| 单例的**属性**读取返回 `undefined` | `Theme.bg` 等绑定报 `Unable to assign [undefined] to QColor`，**整屏 70+ 处配色静默失效**（界面能跑、颜色全乱） |
| 单例的 **JS 函数**不可用 | `Lang.tr(...)` 报 `Property 'tr' of object Lang is not a function` |

实测环境：**Qt 6.8.3 + msvc2022_64 + 本机构建**。`Theme.qml` / `Lang.qml` 都以
`pragma Singleton` 注册，`qmldir` 路径正确、AOT 产物正常、`qmllint` 零告警，但就是不行。

**有效的排查手段**（`console.warn` 不可靠——QML 引擎的日志不一定到 stderr）：

```powershell
# 强制 Qt 走 stderr，并把规则全开
$env:QT_FORCE_STDERR_LOGGING="1"
$env:QT_LOGGING_RULES="*=true"
cmd /c "build\Release\player-app.exe 2>&1"
# 关键输出行形如：
#   qt.qml.import: ... "X"  =>  ""  TYPE/URL      ← 类型解析不到
#   Main.qml:434:13: Cannot assign to non-existent property "color"
```

**结论与修法**：不要依赖 QML 单例承载真值源。把主题与字典下沉到 C++：

- `Theme` → `src/bridge/Theme.h` 的 `QObject`，经
  `engine.rootContext()->setContextProperty("Theme", &theme)` 注入（走 QObject 属性系统，
  不受单例注册机制影响）
- 语言字典 → `PlayerController::langText()`（`Q_INVOKABLE`，同样绕开）

> 顺带一提：`QQuickStyle::setStyle("Fusion")` 里 `Theme.light` 这类**赋值**是正常的
> （不报错），只有**读取**失效——这个不对称是当时判断"单例已加载、只是属性坏了"
> 而走了弯路的原因。排查时先分别验证读写，别只测一个方向。

### 12.2 `Frame` 没有 `color` / `radius`

`Frame` 是 Fusion 风格的 `Pane`，**既没有 `color` 也没有 `radius`**：

```qml
// 错：让整个 QML 模块加载失败，rootObjects 为空，进程启动即退
Frame { id: infoOverlay; color: "#B0000000"; radius: 4 }

// 错 2：background 可用，但直接写 radius 同样失败
Frame { radius: 4 }

// 对：底色要经 background 覆盖
Frame { background: Rectangle { color: Theme.barBg; radius: 4 } }

// 对：本面板本就是纯背景容器，用 Rectangle 才是对的类型
Rectangle { id: infoOverlay; color: "#B0000000"; radius: 4 }
```

选型判据：**需要 Pane 的 padding/background 结构才用 `Frame`；只是想要个带底色的
容器就用 `Rectangle`**。`Main.qml` 的悬浮控制栏（L756）用 `Frame` 是对的
——它内部有 `Button`/`ComboBox` 等需要 Pane 布局的子项。

### 12.3 Controls 默认样式不支持 background 定制

Win11 上 Controls 的默认样式是 **native**，`background` 属性被静默丢弃，日志只给 warning：

```
The current style does not support customization of this control
(property: "background" ...). Please customize a non-native style
(such as Basic, Fusion, Material, etc)
```

**必须在加载 QML 之前**显式指定样式（否则已经创建的控件不会回溯）：

```cpp
// CMakeLists: find_package(Qt6 ... COMPONENTS ... QuickControls2 ...)
#include <QtQuickControls2/QQuickStyle>          // 头在 QuickControls2 模块里
target_link_libraries(player-app PRIVATE Qt6::QuickControls2)

QQuickStyle::setStyle(QStringLiteral("Fusion"));  // QGuiApplication 之后、engine.loadFromModule 之前
```

### 12.4 调用了从未实现的 QML 函数

`Component.onCompleted` 里 `root.setPosition(sp.x, sp.y)`——该函数从未定义。
抛 TypeError 后**中断 `onCompleted` 后续所有语句**，本例连带命令行启动文件的
自动 `open()` 也不执行，表现为"传了文件参数却没反应"。

QML 的 `function foo(){}` 声明不会因为没人调用而报错，qmllint 也不管跨文件调用。
**排查手段**：日志里搜 `not a function`，`QT_FORCE_STDERR_LOGGING=1` + `2>&1`。

### 12.5 windeployqt 的 `--qmldir` 必须精确到 qml 目录

| 写法 | 结果 |
|---|---|
| `--qmldir app\qml` | ✅ 扫得到 `Main.qml` 的 import，带齐 QtQuick.Controls/Dialogs/Layouts 与 Fusion 样式插件 |
| `--qmldir app` | ❌ 扫 `app` 根目录，找不到 `Main.qml`，**漏掉所有 QML 模块**。DLL 全装齐也照样报 `module "QtQuick.Controls" plugin "qtquickcontrols2plugin" not found` |
| 不给 `--qmldir` | ❌ 同上 |

windeployqt 靠**扫描 import** 决定部署哪些 QML 模块，不是靠二进制依赖。
本项目的部署已固化进 `CMakeLists.txt` 的 POST_BUILD（见 §13 的构建侧教训）。

### 12.6 附加属性（Attached Property）附着失败会静默丢弃功能

`Keys`、`Focus`、`Drag`、`DropArea` 这类**附加属性**只能挂在 `Item` 及其子类上。
挂在非 Item 对象（如 `ApplicationWindow`）上时，引擎报一句 warning 就**静默跳过**，
不抛异常、不中断加载 —— 那一整块代码等于不存在。

```
Could not attach Keys property to: Main_QMLTYPE_0(0x...) is not an Item
```

**本项目实例**：`Main.qml` 的 `Keys.onPressed` 原挂在 `ApplicationWindow` 上。
它的唯一职责是"快捷键捕获态拦截按键"，于是快捷键录制功能整体失效 ——
设置里点"改"、界面提示"请按下新按键"，按任何键都没反应，`captureAction_`
永远等不到清除。常规快捷键因为 R35 已迁到 `Shortcut`（基于窗口、不需要 Item）
而一直能用，正好掩盖了这个洞。

修法：移到铺满窗口的 `Item` 上并显式 `focus: true`：

```qml
Item {
    id: videoStage
    anchors.fill: parent          // 覆盖整个窗口范围
    focus: true
    Keys.onPressed: (e) => { /* ... */ }
}
```

**为什么编译期发现不了**：qmllint 不校验附加属性的宿主类型是否合法；
运行期也只是 warning 而非 error。这类缺陷只能靠**扫 stderr**发现 ——
这也是 `ci-check.ps1` 必须设 `QT_FORCE_STDERR_LOGGING=1` 的原因。
守卫脚本上线第一天就抓到了这个一直存在的洞。

### 12.7 "看起来对"的假设要用实测推翻（本轮实例）

### 12.8 色彩矩阵靠"猜"——最安静的一类显示偏差

第四轮 review 只查了"会不会崩/会不会泄漏"，没查"算得对不对"。
补审渲染正确性时发现：`VideoRhiItem` 判断用哪套 YUV→RGB 矩阵，依据是

```cpp
const float is709 = texSize_.height() >= 720 ? 1.f : 0.f;
```

即**按分辨率猜色彩空间**。矩阵系数本身经核算完全正确（709/601 两套
系数与从 Kr/Kb 推导的结果逐位吻合，中性色自检偏差 0.00），错的是**选择**。

会在两类真实内容上偏色：

| 内容 | 实际 | 被猜成 | 后果 |
|---|---|---|---|
| 老 DVD / 模拟录制 / 早期监控录屏（>=720p） | BT.601 | BT.709 | 整体偏亮、饱和度偏高 |
| 网络小视频 / 竖屏短视频（<720p） | BT.709 | BT.601 | 整体偏暗、发闷 |

**实测偏差**：饱和色最大 39/255（15%），中性色 0。
灰色和肤色完全正常，只有红/绿/蓝/橙/青这类高饱和区域偏。

为什么最难发现：

1. **不崩溃、不报错、不打日志** —— 任何自动化检查都是绿的
2. **第一眼看不出来** —— 中性色正确，大脑会忽略饱和色的偏差
3. **本仓测试素材全部 `color_space=unknown`** —— 本地怎么测都发现不了，
   只有真实用户文件（大多带元数据）才会触发
4. 与其他"静默失效"同源：第四轮的配色失效、控件样式丢失都是这个形态

修法：`VideoPlayer::open()` 读 `codecpar->color_space` / `color_range`，
经 `colorMatrix()` / `fullRange()` 透传到 `presentYuv()`，
渲染层**元数据优先、未标注才按分辨率兜底**（保留旧行为，不引入回归）。

验证方式（这个可以复用）——用 ffmpeg 造带元数据的样本：

```powershell
# 1) 造一个普通样本（LGPL 包没有 libx264，用 mpeg4）
ffmpeg -f lavfi -i "testsrc2=size=320x240:rate=10:duration=1" \
       -c:v mpeg4 -q:v 2 -pix_fmt yuv420p out.mkv

# 2) 重封装打上 bt709 标记（-c copy，不重编码；mkv 能保留 color metadata）
ffmpeg -i out.mkv -c copy -color_primaries bt709 -color_trc bt709 \
       -colorspace bt709 -color_range tv tagged.mkv

# 3) 确认元数据真的进去了
ffprobe -v error -select_streams v:0 -show_entries stream=color_space,color_range \
        -of default=nw=1 tagged.mkv
```

第 2 步有坑：直接编码时给 mpeg4 传 `-colorspace bt709` 会被**丢弃**
（`color_space=unknown`），必须用重封装。第 3 步不能省 ——
不然你测了半天，其实元数据根本没写进去。

修后实测：`[video] 色彩矩阵：BT.709（来自流元数据）` / `[video] 色域范围：limited`。

**没有做成单元测试**：这个行为依赖 FFmpeg 解析真实流的元数据，
构造测试流的开销大于收益。改为记录上面的验证方法 ——
对这类"输入依赖真实文件特性"的修复，可复现的验证步骤比单测更有用。

### 12.9 我写了一个"修复"，实测发现是错的 —— 以及怎么正确验证颜色

承接 §12.8。修完色彩矩阵后顺手怀疑色度通道也有问题（shader 里
`u = texU - 0.5` 没有做 limited range 展开，而 limited 的色度标定是
`[16,240]`、缩放 255/224、Y 用的是 219）。数学上偏差 21/255，看着很真，
于是改了 shader 并加了 `chromaScale` uniform。

**结论：改动无效，已撤回。**

### 正确验证方法（同源对比）

关键在于**两侧必须同源、同尺寸、同内容**，否则比的是两回事。
我第一次的错误做法是拿 `ffmpeg` 解出的 640x360 帧去比 `WP_SHOT` 抓的
1440x900 窗口截图 —— 后者含边框、控制栏、背景，且播放的是不同时刻。
结果算出"红蓝互换"，差点当成新发现的严重 bug。

可行的做法：造 4x4 或 16x16 的**纯色 YUV420 裸流**，两侧都从同一份输入出发。

```powershell
# 造同源输入（16x16 纯红）
python -c "import sys; sys.stdout.buffer.write(bytes([81]*256 + [90]*64 + [240]*64))" > red.yuv

# FFmpeg 参考（swscale）—— 输出裸 RGB，省去 PNG 解析
ffmpeg -f rawvideo -pix_fmt yuv420p -s 16x16 -i red.yuv -frames:v 1 -f rawvideo -pix_fmt rgb24 out.raw
```

### 测出来的真相

| 输入 | swscale 实测 | shader(709,旧色度) | shader(709,新色度) | shader(601,新色度) |
|---|---|---|---|---|
| 纯红 | `(253,0,0)` | `(253,30,6)` | `(255,24,0)` | `(254,0,0)` |
| 纯蓝 | `(0,0,254)` | `(2,16,238)` | `(0,15,255)` | `(0,0,255)` |
| 纯灰 | `(128,128,128)` | `(129,128,129)` | `(128,128,128)` | `(128,128,128)` |

两点关键发现：

1. **swscale 对无元数据裸流按 BT.601 处理**，与 640x360 素材恰好一致
   —— GPU 与 CPU 两条路径本来就不该有偏差，我观察到的 24/255 是
   "709 vs 601" 的差，而 709 是元数据修复前 `height<720` 判不出来的。
2. **swscale 的输出不受 `-colorspace` 参数影响**（三种设置实测同为
   `(253,0,0)`）—— 所以它不能当"标准答案"去评判矩阵选择，只能当
   同输入下的对照。

也就是说：色度展开那 2.3% 的理论偏差真实存在，但它被更大的
"矩阵选择"问题掩盖着，在 §12.8 修好矩阵之前根本观察不到。
单独修它是修错了顺序。

### 三条可复用的教训

- **同源对比**：跨实现比对（A vs B）必须保证输入一致。尺寸不同、
  时刻不同、叠加层不同，任何一条都会让结论无效，且**无效的对比会
  制造出"发现了新 bug"的假象**。
- **理论偏差 ≠ 可见偏差**：21/255 的数学偏差存在，但它被另一个更大
  的偏差盖住了。先修上层（矩阵选择），再评估下层（色度精度）——
  否则你会在错误的层面上花时间。
- **改 uniform buffer 要同步看 buffer 大小**：`std140` 下新增成员要占
  整槽（vec4 = 16 字节）。我一度把 48 字节的 buffer 配 64 字节的数据，
  `updateDynamicBuffer` 会**静默丢弃**超界部分，表现为"参数永远是默认值"，
  不报任何错。已在 `VideoRhiItem.cpp` 该处留下注释提醒。

（撤回色度改动后代码回到只有 §12.8 的色彩矩阵修复，buffer 仍是 48 字节，
`range[12]` 未动。）

### 12.10 音频时钟收敛性：实测结论 + EOF 后 drift 撒谎

前几轮只查崩溃，这次查"算得对不对"，先看音画同步。

### 架构（本身是对的）

`VideoPlayer.h` 头注释写得很清楚：视频 pts **对齐音频时钟**（M3 设计）。
关键在 `AudioOutput::clock()`：

```cpp
return last_end_pts_ - (double)used_ / (double)bps_ * (double)speed_.load();
```

这是**基于 pts 的绝对推导**，不是"每帧累加一个计数器"。
累加式时钟会随采样率误差、舍入误差**持续累积漂移**；绝对推导则不会。
选型正确。

`write()` 里对 atempo 分块的处理也考虑到了：只有首块带真实 pts，
后续块按内容时长向后累加（否则时钟会缺掉时长、回退一截）。

### 实测（180s 素材，3 分钟播放）

```
t=  15s  video= 15.023  audio= 14.954  drift=+0.070
t=  30s  video= 29.223  audio= 29.317  drift=-0.094
t=  60s  video= 57.857  audio= 57.813  drift=+0.044
t= 100s  video= 99.923  audio= 99.859  drift=+0.064
t= 140s  video=140.290  audio=140.394  drift=-0.104
t= 168s  video=168.657  audio=168.657  drift=-0.000
```

**播放期间 drift 在 ±0.23s 内振荡，无累积趋势** —— 收敛性良好，
不存在"慢慢跑偏"的问题。（若有累积趋势，Δdrift 会单调同号。）

拼接点（concat 素材的 30s / 60s 处）drift 也在 ±0.1s 内，无跳变 ——
说明换段时时钟基准重置是正确的，这条路径没有问题。

### 发现的问题：EOF 后 drift 冻结在假值

```
t= 120s  video=179.490  audio=180.221  drift=-0.731   ← EOF 瞬间跳变
t= 130s  video=179.490  audio=180.221  drift=-0.731   ← 永久静止
t= 350s  video=179.490  audio=180.221  drift=-0.731
```

视频停在最后一帧（距结尾 0.53s），音频把缓冲排空后走到 180.221。
此后 `audio_clock()` 不再推进（没有新样本写入），于是 drift **永久冻结
在 -0.731s**。

**这不是失步，是"已经没有音频样本可播了"。** 但报一个具体数字会误导 ——
F3 性能面板会让人以为播完这段出了音画不同步，而实际上一切正常。

严重性中低（不影响播放），但属于典型的"指标在说谎"。

修法：音频时钟越过视频末帧超过 0.4s 即判为"缓冲已排空"，打印 `n/a`。

```
t= 168s  video=168.657  audio=168.657  drift=-0.000s
t= 180s  video=179.490  audio=180.221  drift=n/a (EOF 缓冲排空中)
```

阈值取 0.4s 而非 0：正常播放时 drift 峰值实测到 -0.226s，
留 ~0.17s 余量既能捕获真正的排空（0.7s+），又不会被正常抖动误判。

### 一个测量的坑

第一轮直接用 30s 素材测"长播放收敛性"，结果 23 个采样点里
第 3 个起就完全不变 —— 那是**素材只有 30 秒、早已播完**，
不是卡死。差点误判成"时钟冻结"。

本仓所有测试素材都 ≤30 秒，测不了长时行为。用 concat 无损拼接出长素材：

```powershell
# stream copy 不引入重编码偏差
1..6 | ForEach-Object { "file '$PWD/third_party/testmedia/t3.mp4'" } |
    Out-File -Encoding ascii $env:TEMP\concat.txt
ffmpeg -f concat -safe 0 -i $env:TEMP\concat.txt -c copy long6.mp4   # → 180s
```

**"数据不动"有两种原因：稳定 or 已经结束**，必须先排除后者再下结论。

### 12.11 解析器的"静默失效"：解析成功 ≠ 结果正确

`SrtParser` 审出 4 类问题，共同特征：**不报错、条数看起来正常、结果错了。**
这类缺陷比崩溃难查得多 —— 崩溃会告诉你出事了，静默失效只表现为"效果不对"。

### 1. `end <= start` 产出死条目

`findAt` 用半开区间 `t >= start && t < end`。当 `end <= start` 时该条件
不可能同时成立 —— 条目**永远命中不了**，但它照样被收进列表。

用户视角：字幕文件"加载成功"，某一句就是不显示。条数对得上，
所以完全看不出有问题。真实 srt（尤其 AI 生成 / 转换器产出的）常见倒序时间。

修法是**丢弃**而不是"纠正"：把 `00:00:05-->00:00:02` 猜成 4 秒是编造数据。

### 2. 未闭合 `<` 吞掉后半段文本

```cpp
if (c == '<') { in_tag = true; continue; }   // 进标签态
if (c == '>') { in_tag = false; continue; }  // 出标签态
```

整行没有 `>` 时，后面全部被吞。实测：

| 输入 | 原输出 |
|---|---|
| `a < b and 5<10` | `"a "` |
| `keep <this` | `"keep "` |

字幕里数学式和不等号（`5<10`、`a<b`）都是合法内容。

修法：只有「`<` 与 `>` 配对 **且** 标签体含字母 **且** 不含空白」才当标签。
含空白的 `3 < 4 and 4 > 1` 是表达式不是标签。找 `>` 限制在 64 字节内，
避免整行无 `>` 时白扫到行尾。

### 3. 纯 CR 行尾整份字幕丢失

切行只找 `'
'`。2002 年前的 Mac 格式（纯 `'
'`，至今仍有）会被当成
**一行**处理 —— 整份文件解析结果为空，但"加载成功、0 条"。

这个最恶劣：**用户看到"字幕已加载"却一句都不显示**，而日志里没有任何异常。
改为同时识别 `
` / `
` / `
`，且对 `
` 只切一次。

### 4. 多逗号畸形时间整条丢弃

`00:00:01,000,500`：只归一第一个逗号 → `00:00:01.000,500` →
sscanf 在第二个逗号处失败 → 整块跳过。后续逗号替换为空格即可。

### 一个容易被忽略的关联

前三个问题**都会导致"字幕条数比预期少"**，但表现完全不同：

- 死条目：条数**正常**（收进来了），就是不显示
- 纯 CR：条数为 **0**，但不报错
- 未闭合 `<`：条数**正常**，但每条的文本内容被截断

所以"条数对不对"是一个有效的一级判据 —— 拿到用户的 srt 后，
先数条数与肉眼可见的句子数是否一致，能快速定位是哪一类问题。

### 写边界测试时我错了两次（值得记）

新增的 18 项测试里，**两项是我的预期写错、代码是对的**：

| 我以为 | 实际 |
|---|---|
| `sscanf("%lf")` 能解析 `nan`/`inf`，会产出 NaN 死条目 | MSVC **不解析**，停在 `"0"` 上（ret=3, sec=0.000）。所以 `00:00:00,nan` 退化成 0 秒、条目正常入库。与 glibc 行为不同 |
| 2 万条里 `findAt(末条时间)` 应返回 19999 | 数据里 `start = i % 60`，时间每 60 条重复；`findAt` 返回**首个**命中项，所以是更早的索引 |

这两处已改成断言实际语义。教训：**写"缺陷复现"测试时，
要先确认缺陷真的存在** —— 否则会写出"断言了一个不存在的问题"的测试，
然后去"修"本来正确的代码。（§12.9 记录的"写了又撤回"是同一个模式的更严重版本。）

---

验证 CI 上"无 GPU runner 能否跑 GUI 冒烟"时，遇到一个读起来非常真实的隐患：

    Qt6 Quick 的 RHI 后端按 D3D11 -> D3D12 -> Vulkan -> OpenGL 顺序回退。
    最后那级 OpenGL 在 Qt 官方二进制包里不可用 ——
    缺 opengl32sw.dll（Qt 的 Mesa llvmpipe 软件实现），
    该文件不随官方包分发，windeployqt 也不部署。

    -> 推断：无 GPU 的 CI runner / 虚拟机 / 云桌面会回退到 OpenGL 然后失败
    -> 写了"修复"：QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11)

实测推翻：

    $ QT_QUICK_BACKEND=opengl player-app.exe t3.mp4
    exit=0
    [rhi] 首帧 YUV 640x360 -> GPU 直渲路径激活

Qt 在 OpenGL 失败后**继续回退到 D3D11 并成功**了。那行
`Could not create scene graph context for backend 'opengl'`
只是一次尝试失败的记录，不是终局。

**教训**：这个假设的每一环都成立（回退链顺序对、opengl32sw.dll 确实缺、
那行报错能稳定复现），只有"因此会失败"这一步是错的。
这类缺陷的特点是**差最后一步的推理** —— 而那一步只能靠跑。

**为什么不删掉这段记录**：如果不写"我实测过、结论相反"，
下次有人（包括我自己）会重新推一遍、重新写一遍同样的无效修复。
文档要能拦住"看起来该做但不用做"的事，而不只是记录做了什么。

顺带确认的 DLL 事实：`d3d11.dll` / `dxgi.dll` / `d3dcompiler_47.dll` /
`opengl32.dll` 全由 Windows 系统提供，runner 上必然存在；
只有 `opengl32sw.dll` 是 Qt 私有且缺失 —— 而 Qt 的回退链让它无关紧要。

**另一个同源教训**：环境变量（`QT_QUICK_BACKEND`）的优先级**高于**代码里的
`setGraphicsApi()`。所以"锁定后端"这类改动即使有用，也挡不住用户环境里
已有的变量；而排查时用环境变量去验证代码里的设置是否生效，会得到误导性结论
（我第一次就误以为 `exit=0` 是锁定生效，其实是 Qt 换了后端）。

**怎么验证代码里的设置是否生效**：不要用环境变量去试 ——
改用日志（本项目靠 `[rhi] GPU 直渲路径激活` 这行确认确实拿到了 RHI）。


## 13. 堆损坏（0xC0000374）的定位流程

> 2026-09-30 定位退出期堆损坏的完整过程。**先说结论：这个异常不走
> `SetUnhandledExceptionFilter`**，所以"加崩溃处理器打栈"这条路一开始就是错的。

### 13.1 为什么既有的崩溃处理器没抓到

`STATUS_HEAP_CORRUPTION (0xC0000374)` 由 `RtlpHeapHandleError` 内部 `abort`，
**不经过 SEH 派发**。所以：

- `SetUnhandledExceptionFilter` 注册的处理器不会被调用
- 程序自己的 `wpCrashHandler`（`main.cpp`）也不会触发
- `%APPDATA%\windows-player\player-app\crash.dmp` 不会生成——**这本身就是征兆**：
  崩了却没有 dmp，说明走的是 abort 而非访问违例

### 13.2 `_CrtCheckMemory` 在 Release 下是空操作

排查时曾用它判断"CRT 堆正常"，得出错误结论。该 API 需要 `_DEBUG` 宏，
而 Release + `/MD` 构建里 `_CrtSetDbgFlag` 的调用被编译器优化掉，等于什么都没查。

**Release 下真实有效的手段只有两个**：

| 手段 | 用途 | 代码 |
|---|---|---|
| **`HeapValidate`** | 在若干时点校验进程堆，二分出损坏的产生区间 | `HeapValidate(GetProcessHeap(), 0, nullptr)` |
| **VEH** | 捕获 `0xC0000374`，打印当场堆栈 | `AddVectoredExceptionHandler(1, handler)` + `CaptureStackBackTrace` |

### 13.3 有效的定位流程

```cpp
// 1) 探针：在关键时点校验堆（二分"损坏在哪一步之前产生"）
wpdiag::probe("after-exec");
controller.shutdown();
wpdiag::probe("after-shutdown");
delete engine;
wpdiag::probe("after-engine-delete");

// 2) VEH：捕获损坏，定位是谁在 free
LONG WINAPI vehHandler(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode == 0xC0000374) {
        fprintf(stderr, "[veh] param1=%p\n", ep->ExceptionRecord->ExceptionInformation[0]);
        printStack("[veh]", 1);   // CaptureStackBackTrace + SymFromAddr
    }
    return EXCEPTION_CONTINUE_SEARCH;   // 交回系统默认处理（进程终止）
}
```

**本次的实测输出**（这三条构成了完整证据链）：

```
[heap] after-shutdown        OK          ← 析构前堆完好（含完整播放：解码/GPU/字幕/音频）
[veh] *** 捕获 0xc0000374 ***
[veh] param1 位于模块 ntdll.dll + 0x1cd0e0   ← free 收到 ntdll 静态数据区的指针
[veh] #09 RtlFreeHeap
[veh] #12 QQmlImageProviderBase::~QQmlImageProviderBase
[veh] #14 QQmlApplicationEnginePrivate::~QQmlApplicationEnginePrivate
```

`free()` 收到一个指向 ntdll 内部的指针 = **指针被算错 / 共享计数悬垂**，
而不是"某处越界写"。这直接排除了"缓冲区写溢出"方向。

### 13.4 根因：带锁的类被值复制

`QQmlEngine::addImageProvider` 有两个重载：

- 指针重载 `QQmlImageProviderBase*`：**接管所有权**，引擎析构时 `delete`
- 引用重载 `const QQuickImageProvider&`：**内部值复制**一份

原 `VideoImageProvider` 把 `std::mutex` + `QImage` 直接作为成员：

- **带锁的类被值复制是未定义行为** —— 锁状态被一并复制，两个副本各持一把不同的锁，
  解码线程与引擎线程实际保护的不是同一个状态
- **`QImage` 隐式共享** —— 引用计数跨越副本；引擎析构释放其中一份后，
  另一份的计数指向已释放的控制块

堆栈指向 `~QQmlImageProviderBase` 那一帧**极具迷惑性**——真正的问题在很早之前，
只是恰好在那里 `free` 才被检出。

**修法**（`VideoImageProvider.h` + `VideoFrameSink.h`）：provider 变成无状态适配器，
只持一个指向外部 `VideoFrameSink` 的非拥有指针。同时满足"值复制安全"与
"所有权无关"两个要求，且 owner 归谁都不成问题。

### 13.5 排查时值得沉淀的判断

| 现象 | 含义 |
|---|---|
| 崩了但没有 minidump | 走的是 abort 路径（堆损坏/断言），不是 SEH |
| `HeapValidate` 全程 OK 到某一步才失败 | 损坏在该步**之前**产生，缩小到两次探针之间 |
| `free` 的指针落在某个 DLL 的静态区 | 指针算错/悬垂，不是越界写 |
| 栈顶在析构函数 | **不要顺着析构函数查**——那里只是"检出点"，不是"写入点" |

对照实验也很有用：临时跳过某个注册（本例是 `addImageProvider`），
若堆立刻干净，即锁定嫌疑对象。

### 13.6 构建侧的配套教训

定位过程中顺手发现并修掉的构建陷阱：

- Qt 的 31 个运行时 DLL 过去靠**人工**跑 `windeployqt`，`CMakeLists.txt` 只自动拷
  FFmpeg/SDL2/libass。结果"删掉 `build/` 重建"这种本该无害的操作变成破坏性的
  （`0xC0000135` / `plugin not found`）。已挂进 POST_BUILD。
- 清理时发现 Qt 的 961 MB debug 库（`*d.lib`）**不能删**：Qt6 的 CMake 依赖解析会
  `find_dependency` 检查这些文件是否存在，删后 `find_package(Qt6)` 直接 configure 失败。
  验证方式很关键——**"移走 → 试 configure → 通过再删"**，而不是直接删。
  详见 [PACKAGING.md](PACKAGING.md) 第 1.3 节。

---

## 14. 第五轮 review：失败路径与时钟一致性（2026-10-05）

前四轮的系统性盲区是**红灯路径**——`FailedToStart`/匹配失败/seek 失败这类
"绿灯时全对、红灯时失联"的分支，自动化验证（env 钩子 + 单测 + CI）天然测不到。
本轮 13 个 P1 里有 9 个属于这一类。

### 14.1 音频时钟的三个消费者必须有一致性协议（本轮最大发现）

音频主时钟 `clock() = last_end_pts_ - used/bps × speed` 有三个消费者：
**生产者**（write 写基准）、**解释者**（speed 换算）、**等待者**（video 同步）。
三者无协议时各自制造一类冻结：

1. **seek 清缓冲挡不住背压旧写**：write 线程常年卡在环形缓冲满上（这是设计——
   节拍器），手里捏着旧 pts 的帧。do_seek 的 clear 唤醒它 → 旧帧写入刚清空的
   缓冲并覆写 last_end_pts_ → 时钟基准被拉回旧位置 → 前跳后视频 diff≈+90s 冻结。
   修：定位成功后**二次 clear**（第五轮 review #5）。
2. **切速重解释存量**：缓冲约 5.5 设备秒，全部按旧速产出；只改 speed_ 会让
   clock() 用新速解释存量 → 时钟瞬跳 ±5s。修：**setSpeed 持锁重锚定**
   last_end_pts_ 保持播放头连续（第五轮 review #4）。
3. **等待端一次睡满**：上述任何时钟跳变都会让 video_loop 的 sleep_for(diff)
   一次睡满几秒~几十秒，不可中断。修：**分片等待**，每 ≤20ms 重读时钟
   （第五轮 review #1）。ffplay 同款。

> 教训：时钟类 bug 排查时把三个消费者画在一张图上核对协议，比逐个看函数有效。

### 14.2 解码错误不能杀线程（ffplay 的隐含契约）

`avcodec_receive_frame` 返回 `AVERROR_INVALIDDATA` 等是**预期内事件**（损坏流）。
用 `goto done` 退出 video_loop 的连锁：demux 继续推 → 队列满 → push 永久阻塞
→ 音频断粮 → 时钟冻结 → EOF 永不触发、seek 也救不回（队列再满再堵）。
**一次瞬时错误 = 整个播放器假死**。修：错误计数 + continue 丢帧续播。

### 14.3 QProcess::FailedToStart 不发 finished

只连 `finished` 的子进程状态机在"可执行文件不存在"时**永久卡死**：
`scanning_` 常真、`pending_` 不排空、缓存占位永空。必须补接 `errorOccurred`。
当时写的是"把其余标进挂账"，但一直没登记；2026-12-21 对齐时补为 [OPEN-ITEMS](OPEN-ITEMS.md) O-07——`PlayerController` 里 9 处异步 `QProcess` 至今只接 `finished`。
2026-12-22 **R94** 已把这 9 处（10 个回调注册）全部改走 `wp::watchProcess`（`src/bridge/ProcessWatch.h`），
O-07 转「已修·待实测」；看门狗与顺序坑见文末 §22.1。

### 14.4 修饰键 KeyPress 先于主键到达

组合键录制时，第一个 Ctrl/Alt/Shift 的 KeyPress 就到（主键还没按）。
"收到修饰键就清捕获态"的组合 = 任何组合键都录不上，且单测直调
`hotkeyKeyEvent(P, ctrl=true)` 测不出来（缺了真实事件序列的前置事件）。

### 14.5 隐式 undefined 不抛错（libraryDir 悬空 4 个月）

QML 里引用未声明的 `libraryDir` 求值为 `undefined`——不报错、不警告，
所有比较静默为 false/true：空库引导永不显示、开抽屉误扫进程 CWD。
qmllint 的 undefined 检查在此处也放行（它在表达式上下文里是合法的）。
**新依赖状态先声明后使用**；review 时对 QML 标识符做一次 grep 溯源。

### 14.6 Inno 的相对路径按脚本所在目录解析

把预处理后的 .iss 写到 %TEMP% 再编译，`DistDir "..\dist"` 就指向
`%TEMP%\..\dist`——必然失败。且此前 ISCC 失败只打红字不改退出码，
"缺安装包"在 CI 里是绿的。**临时配置文件里的路径一律写绝对路径；
外部工具失败必须反映到退出码。

## 15. R90：设备状态提交与"锁后缀"约定（2026-10-14）

### 15.1 `xxxLocked` 后缀 = 调用方持锁；再取一次锁会让进程静默死掉

R90 把 `AudioOutput` 的设备打开拆成"打开+校验"（`openDeviceRaw`）与"提交成员"
（`commitDeviceLocked`）两步，好让提交与缓冲处理进同一临界区。第一步重构就踩了：

```cpp
{ std::lock_guard<std::mutex> lk(mu_);
  commitDeviceLocked(d, device);   // ← 它内部又 std::lock_guard lk(mu_)
}
```

`std::mutex` 非递归，二次加锁是 UB，MSVC 直接以 **`0xC0000409`
（STATUS_STACK_BUFFER_OVERRUN / fail-fast）** 终止进程，**且没有任何输出**。

**诊断路径**（值得记住，因为它伪装得很好）：

1. 从 bash 跑：`exit=127` + 零输出 → 看起来像"缺 DLL"（与 §13 那类混淆）。
2. `ctypes.WinDLL()` 能加载 → 依赖链没问题（WinDLL 只跑 DllMain，不跑静态初始化/main）。
3. 把 exe + DLL 拷到 `%TEMP%` 单独跑，仍 127 → 排除目录/沙箱因素。
4. **用 Python `subprocess.run` 取真实返回码** → `0xc0000409`：fail-fast，
   指向运行时主动 abort，而不是加载失败。
5. 位置在 `main` 第一条 printf 之前（零输出）→ 锁定到 `open()`。

教训：
- **bash 的 127 不等于"缺模块"**。拿真实状态码要走 `subprocess` 或
  `Start-Process -PassThru`（后者在本机会被 §3 那个大小写重复代理变量坑掉，
  报"字典中的关键字已添加"）。
- `cmd //c "... & echo %ERRORLEVEL%"` 的 `%ERRORLEVEL%` 是**解析期展开**，
  拿到的是上一条命令的退出码 —— 用它判退出码是错的。
- 给私有函数起 `xxxLocked` 名字时，注释里必须写明"调用方持锁"，
  否则下一个人（包括未来的自己）很容易再加一次锁。

### 15.2 校验失败前不得提交任何可观察状态

`AudioOutput::openDeviceLocked` 原先在**规格校验之前**就写 `device_name_`；
校验失败（声道数不匹配）时会留下"名字指向新设备、句柄仍指向旧设备"的矛盾状态。后果三重：

- `currentAudioDevice()` 说谎（UI 显示一个并不在用的设备）
- **重试同一设备被"同名即已在该设备上"判成成功 → 静默空操作**，用户永远切不过去
- 热插拔判定按错误的名字查列表 → 可能误报"设备已被移除"并擅自切默认

修法：`openDeviceRaw` 只负责打开 + 校验、**不碰任何成员**；`commitDeviceLocked`
在校验通过后、与调用方的缓冲处理**同一临界区**内一次性提交（顺带修掉原先
`bps_/dev_/device_rate_` 无锁写、而 `clock()/write()` 都持锁读的数据竞争）。

**可测性说明（诚实记录）**：声道不匹配这条分支在本机**不可达** —— SDL 2.30.10 在
`allowed_changes=0` 时按请求规格上报（实测 5.1 音源请求 6ch，驱动也报 6ch；
WASAPI 在内部自己做转换）。因此覆盖拆成两层：

- 校验逻辑抽成纯函数 `checkDeviceSpec()`（`core/AudioConfig.h`）用单测覆盖，
  这是可变异验证的部分；
- "失败不改变状态"这条不变量用**可复现的失败路径**覆盖：
  `switchDevice("不存在的设备名")` 走 SDL"按名字查列表"分支，必然失败。

两层合起来 5/5 变异变红，其中一条正是"把设备名写在 `switchDevice` 校验之前"的旧缺陷形态
（红在 `device name unchanged after failure`）。
> 变异踩点：第一次把这条变异落在 `open()` 上 → 没红。测试走的是 `switchDevice()`，
> **变异必须落在被测路径所在的那个函数**，落错地方会得出"测试没有约束力"的错误结论。

### 15.3 `SDL_GetQueuedAudioSize` 在本机两个后端都恒返回 0

挂账项 REVIEW-R5 P2-1（"`clock()` 未扣设备在途延迟，~40-50ms"）要求实测校准。
实测结论（探针按 1s 采样，非推断）：

- **SDL 2.30.10 的 `SDL_GetQueuedAudioSize(dev)` 在 WASAPI 与 dummy 两个后端都返回 0**，
  即"已取走但未播"的量**查询不到**。所以"把它减掉"这个显而易见的修法是个**空操作**。
- 在途量实际在 WASAPI 的设备渲染缓冲里，量级由设备周期决定：
  `kSdlLatencySamples = 2048` 样本，44100Hz 下 = **46.4ms**（与挂账项 ~40-50ms 的估计吻合）。
- 精确校准需要**环录**（放已知脉冲 + 录系统输出比对时戳），本机无法自动完成；
  而且用户可感知的偏差是 `L（音频在途）− V（视频呈现管线延迟）`，V 同样测不到。

结论：该项**保持挂账**，但从"估计值"升级为"有实测边界的待校准项"。上面的数字与
探针方法记在此处，避免后人重复走一遍"以为减掉 SDL 队列就行"的路。

## 16. 第六轮 review：资源生命周期与"跨片/跨会话"残留（2026-10-16）

完整清单见 [REVIEW-R6](REVIEW-R6.md)。本轮 8 项里三条最容易再踩、且都是"自动化测不到"的，
单列在此：

### 16.1 硬解下载目标必须自己 `av_frame_get_buffer`（#1，P1）

`VideoPlayer` 的 D3D11VA 路径：`av_hwframe_transfer_data(hw_sw_frame_, vframe_, 0)` 把 GPU 帧
下载到 `hw_sw_frame_`。**契约要求 dst 已按 `NV12 / 帧尺寸` 分配**（`hwcontext.h:394`："display
dimensions … have to be equal for both frames"；`frame_copy_video` 对 `dst->width < src->width`
直接回 `EINVAL`）。旧代码只在 `open()` 里 `hw_sw_frame_ = av_frame_alloc()`（结构体，无缓冲、
宽高为 0），从没 `av_frame_get_buffer` → 传输每帧失败 → 硬解帧全丢 → **硬解画面黑**。

为什么漏了五轮：**无 GPU 的开发 / CI / soak 环境根本进不到这条分支**（`get_format` 协商不出
D3D11VA 格式就回退软解）。这类"只有真硬件才触达"的路径，自动化永远覆盖不到，必须显式标注
"需 GPU 实测"，而不是默认已验证。修法与同函数里 `hw_yuv_frame_` 的惰性分配同口径：
传输前按 `NV12 / vframe_ 尺寸` 建好，分辨率变化时重建。

### 16.2 一次性标志 + 持久化成员跨片残留（#2，P1）

`ln_req_` / `eq_req_` 是**一次性**重建标志（音频线程 `exchange(false)` 消费），
`loudnorm_` / `eqPreset_` 是**持久化**成员（跨 `close()` 不重置、随 settings 落盘）。
旧 `open()` 只在 `pending_speed_ != 1.0f` 时 `apply_tempo` 建图——于是"前一片开过 loudnorm、
以 1x 开新片"时：`pending_speed_==1.0`、`ln_req_` 已被前片消费 → 不建图 → **本片的
loudnorm/EQ 静默失效**。凡"靠一次性标志驱动、但状态源是持久化成员"的逻辑，都该在
`open()` 里按**持久化状态**重新驱动，不依赖被消费过的标志。

### 16.3 新建 `.ps1` 必须 UTF-8 with BOM（本轮亲踩，§3 的又一面）

无 BOM 的 `.ps1` 被 PowerShell 5.1 按本地码页(936) 解析：中文 / `→` 的字节会吃掉行尾换行或
引号，报"字符串缺少终止符"。本轮新建 `scripts/tests/package_checks.tests.ps1` 就中招，补 BOM
即解。仓里 `package.ps1` / `ci-check.ps1` 都带 BOM（`ef bb bf`），新脚本必须同口径。与 C++ 的
`/utf-8` 是同一个坑的两副面孔（§3）。

## 17. 第七轮 review 批次 1：执行路径盲区与门禁假绿（2026-10-23）

### 17.1 "双出口"缺陷：通知只挂在一条可能根本不启动的路径上

`eof_cb_` 全仓只有 `audio_loop` 尾部一处调用，而 `audio_loop` 的创建条件是
`if (acodec_)` —— 无音轨文件（以及"音频设备打不开 → 降级无声"）时它**根本不存在**，
于是播完后自动连播 / 列表循环 / 看完关机全部静默失效，UI 永远停在"播放中"。
仓库里一直躺着测试素材 `third_party/testmedia/v_only.avi`（10s、无音轨），
但九轮 review 没人把它**播到结尾**。

排查口径（可套用到任何"通知/回调/清理"）：

1. 列出这个动作所在的函数，再列出**它的调用者**；
2. 反向列出"逻辑上应该走到同一动作、但执行路径不经过该函数"的所有路径；
3. 对每条路径跑一次端到端，取**日志 / 数值**判据（不是"看画面正常"）。

修法形态：把通知抽成单一出口（`notifyEofOnce()`，内部 `eof_fired_` 防重），
让不同路径各自调它；"等缓冲播空"这类**路径特有**的前置条件留在原路径里。

### 17.2 写死的像素格式：8bit 世界永远正确，一进 10bit 就每帧失败

`hw_sw_frame_->format = AV_PIX_FMT_NV12` 与 `sws_getContext(..., AV_PIX_FMT_NV12, ...)`
在 8bit 源上永远对。但 D3D11VA 的 `AVHWFramesContext.sw_format` 随位深变化
（8bit=NV12、10bit=P010/P016），而 `av_hwframe_transfer_data` 的契约是
**dst.format 必须在可传输格式列表里**（`hwcontext.h`）→ 10bit 硬解每帧传输失败、
画面黑而声音正常。更隐蔽的是：P010 按 NV12 尺寸分配只有一半大小，
某些 FFmpeg 版本不做格式校验，会直接越界写（比黑屏更糟）。

口径：凡是硬编码的**像素格式 / 采样格式 / 字节宽度 / 声道数**，都要问
"源变化时它还成立吗"，优先从上游元数据取（`hw_frames_ctx->sw_format`、`AVCodecParameters`），
而不是从"我测过的那一种输入"取。

### 17.3 热切换设备率：清缓冲只解决了存量，没解决增量

`AudioOutput::switchDevice` 在设备格式变化时会清空环形缓冲（正确：存量字节是按旧 `bps_`
计的样本），但**增量**样本仍由 `swr` 按旧目标率产出 —— 设备按新率播放 → 音调 / 速度整体
偏移（44.1k→48k 快 8.8%），`clock()` 每设备秒少算同样比例，视频持续落后并周期性丢帧。
`AudioOutput.h` 自己写着"调用方须用 `deviceRate()` 建 swr"，但只对 `open()` 生效。

口径：**"参数在创建时读一次"的组件，在参数可能变化的运行时入口必须重新同步**。
重建类操作要放回拥有该资源的线程（`audio_loop`）执行，投递请求而不是在 GUI 线程抢锁
（`build_swr` 要持 `speed_mu_`，与 `write()` 背压互等 → 死锁，同 H2）。

### 17.4 脚本调用方式：`-File` 与 `-Command` 的参数语义不同（PS 5.1）

```
powershell -File   scripts\ci-check.ps1 -Only check,build,test,smoke    # ✗ 收到单个字符串
powershell -Command "& .\scripts\ci-check.ps1 -Only check,build,test,smoke; exit $LASTEXITCODE"  # ✓
```

`-File` 把剩余参数**按原始命令行**传入，不做 PowerShell 的逗号分词 → `[string[]]$Only`
得到单元素 `"check,build,test,smoke"`，脚本走"未知阶段"分支 `exit 3`。
实测：CI 里编译 / 单测 / 冒烟**一步都没跑**，而脚本头部自己就写着这条警告。

两条附加口径：

- `-Command` 下还要 `; exit $LASTEXITCODE` 才能保留原始退出码（否则 PowerShell 会把
  `exit 3` 折成 1）。
- "在脚本里写警告注释"不是防线。凡是 CI 调用方式，必须**在 CI 里真跑一次**并确认它进了
  预期的阶段（看日志里的阶段名 / 耗时），不能只看"这一步是绿的"。

### 17.5 无 BOM 的 `.ps1`：不是"编码问题"，是"脚本无法执行"

`fetch-libass-runtime.ps1` 无 BOM，PS 5.1 按 936 解析，中文注释的字节吞掉后续引号 / 换行：
`[Parser]::ParseFile` 报 3 处语法错（L110 字符串缺终止符、L80 缺 `}` ×2），
**整份脚本连解析都过不去**，`fetch-deps.ps1` 调它必然失败 → 干净机器上 libass 依赖链无法重建。
这与"运行时乱码"不是同一级别：它是 100% 失败，但只有真去跑才看得见。

口径：新建 / 改写 `.ps1` 一律 UTF-8 **with BOM**；并在门禁里加一条 `[Parser]::ParseFile`
遍历 `scripts\*.ps1`，`$errs.Count -gt 0` 即红（把"编码 → 语法"变成可自动发现的项；
本轮体检后全部 0 错误）。

#### 17.5.1 第八轮 review 复发：**编辑动作本身**会抹掉 BOM（第三次踩）

第八轮 review 里用结构化编辑工具改 `ci-check.ps1` / `fetch-deps.ps1` / `package.ps1` 等 6 份脚本，
改完 BOM **全部消失**（实测：`HEAD` 首三字节 `EF BB BF`，工作区变成 `35 2C 63`）。后果立即可见——
`ci-check.ps1` 直接 `Unexpected token`：

```
At scripts\ci-check.ps1:273 char:39
+ ...  n = "鏃犻煶杞?;     a = @("third_party\testmedia\v_only.avi"); q = 8  },
```
（注意乱码本体：`无音轨` 的 UTF-8 被 936 重新解读成 `鏃犻煶杞?`，其中 `?` 把一个双引号吃掉了。）

三条口径，比 17.5 更硬：

1. **改 `.ps1` 之后必须复查首三字节**，不能假设编辑工具保留了原编码；
2. **语法检查挡不住这一类**：`ParseFile` 对"用错编码解出来的乱码文件"可能**解析通过**——
   第七轮 review 就是这么报出"全部 0 错误"的。真正的判据是**字节级**：含非 ASCII 却无 BOM 即红；
3. 门禁 `check` 阶段已加这条守卫（`ci-check.ps1` 里读 `[System.IO.File]::ReadAllBytes`，
   判 `EF BB BF`）。它比 `ParseFile` 更早、更准，且与 PS 版本无关。

### 17.6 脚本假绿的三种叠加形态

`run_tests.sh` 原实现同时具备三种：

1. **路径写死**：`MSBUILD` 指到 BuildTools 绝对路径、`PATH` 指到作者机器仓库位置 → 换机即空转；
2. **失败不算数**：构建失败只记 `SKIP`，`FAILED` 只统计"运行失败" → 测试代码编译不过也绿；
3. **前置条件为零仍成功**：`BUILT==0` 时照样走 `ALL PASS（0 个目标）` + `exit 0`。

三者叠加的输出极具欺骗性：**"ALL PASS" + 退出码 0 + 一个测试都没跑**。

口径：

- 构建失败与运行失败**分别计数，都进退出码**；
- 成功分支必须加"至少跑了一个"的前置断言（`BUILT > 0`）；
- 路径一律由脚本自身位置推导（`cd "$(dirname "$0")/.."`）或交给构建系统（`cmake --build`），
  不写死绝对路径；
- 目标清单要与构建系统**同源**（本轮 `wp-tempo-tests` 就同时漏在 `package.ps1` 与
  `run_tests.sh` 两处）。

### 17.7 指标失真：计时的起点与"真正开始静音"的时刻不一致

R27 上报的"静音窗口"从"新设备开好"（`t_open`）起算，但 `switching_` 在**开新设备之前**
就置位了 —— 旧设备从那一刻起回调直接静音返回。于是 73~286ms 的开新设备时间被排除在
统计外，指标永远看起来 ≤200ms 达标，而用户真实听到的静音可能长得多。

修法是让两者对齐：把 `switching_` 推迟到"停旧设备"前一刻，计时同刻开始（旧设备在开新
设备期间继续出声，静音窗口只剩"停旧 + 启动新"）。

**验证这个改动是否真的成立**，不要只看日志里的新数字：缓冲未播秒数的减少量应与"开新设备
耗时"吻合 —— 实测 277ms ↔ −0.28s、53ms ↔ −0.05s。改造前 `switching_` 一置位就不再消费
缓冲，秒数不会减少，这个对照正好把"旧设备是否在出声"变成可测量的事实。

口径：凡是给用户/验收看的耗时指标，先确认**计时起点 = 用户开始感知的那一瞬**；
两者错位时，指标越"好看"越危险。

### 17.8 `Q_INVOKABLE` 当绑定源：绑定只在创建时求值一次

QML 里 `text: controller.globalHotkey(x)`、`text: controller.mediaInfoCached(p)` 这类写法看着
像绑定，实际是**一次性调用**：`Q_INVOKABLE` 没有 NOTIFY，绑定表达式也没有其它可通知依赖，
delegate 建好后再也不会重算。于是"改键后标签还是旧值""探测完成后时长列仍为空"。

本轮在 C++ 侧早就有 `playlistModelVersion` 这类"代数"属性（`mediaInfoReady` 时 +1），
但 QML 零引用 —— 契约留了、这一端没接。修法统一为：

```qml
text: { const _v = controller.???Version; return controller.someInvokable(...) }
```

口径：**凡是放进绑定表达式的 `Q_INVOKABLE`，都要问"它变了谁来通知"**。
没有可通知来源时，加一个整型代数属性（递增 + NOTIFY），让绑定读一次即可。
本轮按此新增 `hotkeyVersion`，并复用既有的 `playlistModelVersion`。

## 18. 第八轮 / R91：数学代码需要"不依赖 GPU 的 oracle"

**症状**：`yuv.frag` 的 PQ/HLG 传递函数从 R28 起就是错的（PQ 分母写成 `c3*(c1-p)`，
HLG 两段全错），直到第八轮 review 用自制 HDR 片源逐像素取样才发现——中间从 R28 到第八轮 review 之间的
二十余轮迭代、当时的单测与完整门禁全绿。原因不是"没人看"，而是**没有任何判据能在
没有人眼、没有 GPU 时区分对错**。

**修法（R91 固化）**：给数学代码配两层不需要 GPU 的 oracle：

1. **公开锚点**：用标准里的已知点断言数值，而不是用同一份实现自证。
   - PQ：0.5081 ≈ 100 nits（0.01）、0.7518 ≈ 1000 nits（0.10）、1.0 = 10000 nits；
   - HLG：逆 OETF(0.5) = 1/12、0.75 ≈ 0.2032（含 γ=1.2 OOTF）、1.0 ≈ 1。
2. **源码不变量**：测试直接读 shader 源文件，校验关键公式与常量。
   注意先剥掉 `//` 注释——修复记录里往往写着旧错误公式，不剥会把"注释里提到过"
   误判成"代码里还在用"。

**变异验证**：把分母改回 `c3 * (c1 - p)`，`wp-color-tests` 必须立刻变红（实测 2 项
FAIL）；只跑一遍绿色不算数，能对已知坏实现变红才算门禁。

**边界**：源码守卫只能防"公式被改回去"，不能证明 GPU 上的实际像素正确；HDR 片源 +
`WP_SHOT` 逐像素取样仍是最终验收，二者是"快速回归"与"端到端确认"的分工。

## 19. R92：FFmpeg `-1` 通道是 0 基，补 `start_time` 会二次偏移

**症状**：给 `.ts` 做 `start_time` 归一化后，`open()` 把音视频 PTS 都减了容器起点，
`seek()` 为"保持同轴"又把目标加了 `start_time_`。结果 `t_ts_offset.ts`
（`start_time=1.44s`、6s）开头 1 秒被吞，seek(4.0) 直接越过 6s 片尾而失败。

**根因**：`av_seek_frame` / `avformat_seek_file` 在 `stream_index = -1` 时走的是
**0 基时间轴**，FFmpeg 内部自己会加 `fmt->start_time`。对外 API 已经归零到文件内时间后，
seek 目标必须保持 0 基；回卷用的 `prev_pos` 同理。

**判据**：不要只看 seek 返回值。用已知 GOP 的素材断言**落点**：seek(4.0) 实测 3.52
（25fps、`-g 25` 的一个 GOP 内）；若二次偏移会落到 2.0 附近，一眼可辨。

**drain 的测试设计**：回归素材必须能"区分修复"。首版用无 B 帧 MPEG-2，去掉
`send_packet(vcodec_, nullptr)` 仍能出 149 帧，测试全绿——假阴性。换
`mpeg4 -bf 2` 后，修复前 134 帧/末帧 5.32，修复后 150 帧/末帧 5.96，两项断言转红，
才算真正的回归网。

**小文件 seek 的时序坑**：6s / 150 个包 < 队列容量 256，demux 线程启动后瞬间读完并退出
（`demux_done_=1`），播放中投的 seek 请求没人消费。测试改成 `open → seek → start`；
"EOF 后 seek 由桥接层重开文件"是另一个契约，别混用。

**音频时钟**：SDL 回调一次从环形缓冲拉走 2048 帧，这些样本已离开 `used_` 但还没出声。
`clock()` 不扣这段会恒定超前 2048 / 设备率（44.1kHz ≈ 46ms）。补偿只在播放时做；
暂停时设备不再拉数据，环形缓冲里的剩余量就是全部未播，不能扣。

## 20. R93：QML 绑定、测试与"语义容器"的三个坑

**坑 1：无 NOTIFY 的 `Q_INVOKABLE` 不能直接当绑定源。**
`controller.chaptersList()` / `statsTop(10)` / `eqBand(i)` / `isFavorite(p)` / `hotkeySequence(a)`
都是函数调用，QML 绑定只在建立时求值一次，之后数据变了也不重算——表现是"菜单空一次、
统计永不刷新、滑杆拖了回弹、星标点了不亮、改键标签不动"。
修法不是给函数加信号（QML 绑定不跟踪函数内部），而是配一个**版本号属性**：
```qml
value: { controller.eqVersion; return controller.eqBand(index) }
```
C++ 侧在数据变化处 `++eqVersion_; emit eqChanged();`。
排查口径：QML 里凡是 `model:` / `text:` / `value:` 直接写 `controller.xxx()` 的，都要问
"这个函数什么时候会变？它靠什么 NOTIFY 重算？"。R93 一次性找出 5 处，其中 3 处是
前几轮修过同类问题后漏掉的。

**坑 2：测试抄实现，改了实现测试还是绿的。**
`package_checks.tests.ps1` 把 DLL 匹配和 iss 替换抄了一份；第八轮把 iss 改成
`__APP_VERSION__`/`__DIST_DIR__` 占位符后，package.ps1 改了，测试仍在测旧格式且全绿——
它测的是"测试自己"，不是"要发布的脚本"。
修法：纯逻辑抽到 `scripts/lib/package-lib.ps1`，package.ps1 与测试都 dot-source 同一份；
测试必须有 CI 入口（接进 `ci-check.ps1`），否则等于没有。
顺带抓出 `Get-AppVersion` 的显式 `-Version` 分支不可达（先读 CMake 就 return 了）。

**坑 3：别拿一个容器当另一个语义的判据。**
`subs_.empty()` 只表示"没有外挂 srt 条目"，不表示"没有外挂字幕"——外挂 `.ass` 走 libass
原生路径，不进 `subs_`。用它挡内挂流的结果是：`.ass` 用户画面叠两层字，而且
`assFedInternal_` 被置真，换轨 `clear()` 把外挂 track 一起清掉。
修法：单独维护 `extSubActive_`，按外挂**实际装载结果**置位（srt 条目数 > 0 或 ass 装载成功）。
排查口径：每个 `empty()` / `size() == 0` 判断，都问"这个容器真的代表我想表达的那个集合吗？"。

**坑 4：QThreadPool 任务捕获 `this`，析构必须先等计数归零。**
`DanmakuClient` 的 16MB 哈希任务在全局线程池跑，捕获 `this` 读 `generation_` 并
`invokeMethod(this)`。对象先析构、任务后跑 = UAF（退出时才触发，平时测不到）。
修法：析构置 `shuttingDown_`，用 `tasks_` + condition_variable 等已投递任务退出；
任务体用 RAII 收尾，任何提前 return 都减计数。任务只读文件/局部变量、不依赖 GUI
事件循环，等待是毫秒级；队列回调随 QObject 析构自动丢弃。

## 21. 台账颗粒度：一个 `R` 被三套粒度共用（2026-12-21 对齐）

**症状**：拉取对表时，同一条缺陷在四份 REVIEW 里各有一行、状态各写各的；同一轮的"规模"
在不同文档里有三个答案；`R11` 既是路线图的 async_lock 根因轮，又是 2026-12-18 的桥接清偿轮。
根因不是哪一次写错，而是**没有约定"一个 R 指多大的一件事"**——功能轮（R25 = 一个功能）、
review 轮（R8 = 一次全量审查）、清偿轮（R11 = 8 条挂账）共用一个前缀和一套编号。

**口径**（全文见 [PLAN.md](PLAN.md) §7）：`R#` 只用于工作轮，全局单一序列、不复用；
review 轮写"第 N 轮 review"；审查批次 ≠ 规划批次；**条数与级别按表格行计**。

**教训**：

1. **汇总数必须能由条目行加总得出。** 第五轮表头"13 P1 + 31 P2"对不上表格的 13 + 17；
   第七轮批次 1 的"9 P1 + 4 P2"对不上原作者的逐条标签 8 + 5。写汇总之前先数行。
2. **一条缺陷只在一个地方有状态。** 挂账散在各轮文档里时，后一轮清偿了没人回去改前一轮
   ——第六轮的"仍开 12 条"里有 4 条早已关闭、1 条已补偿、1 条部分清偿，清单却没更新。
   所以挂账只看 [OPEN-ITEMS.md](OPEN-ITEMS.md)。
3. **"承诺入账"要当场入账。** §14.3 写"其余使用点标进挂账"却没登记，9 处 `QProcess`
   裸奔了六轮才在对齐时被找回。
4. **能机检的口径交给守卫。** `check-ledger.ps1` 现在校验工作轮标题不撞号、OPEN-ITEMS 的
   编号 / 状态词 / 条数——人定口径，脚本兜底。

## 22. R94：子进程看门狗与"自己的窗口"（2026-12-22）

### 22.1 `FailedToStart` 可能在 `start()` 里同步回调——进度提示要先于 `start()` 发出

`wp::watchProcess` 同时接 `finished` 与 `errorOccurred`（`shared_ptr<bool>` 去重，保证 handler 恰好一次；
`FailedToStart` 以 `(-1, CrashExit, failedStart=true)` 回调，其余 error 忽略）。接上之后暴露了一个顺序
问题：四处导出 / 连拍 / 打包都是「`proc->start(...)` 之后紧接着 `emit animationExported("…中…")`」——
若 `FailedToStart` 同步回调，用户先看到「失败」再看到「导出中…」，最终状态看上去仍是"卡在导出中"。
修法：进度提示统一挪到 `start()` 之前。回归：`wp-process-tests` 用真 QProcess 验 exit 0 / 程序不存在 /
exit 7 三种结局 handler 恰好一次（不真起子进程测不到 FailedToStart 只发 errorOccurred）。

### 22.2 单实例转发："Qt 类名族"不是身份——跨进程只读得到窗口级 AppUserModelID

`Qt<digits>QWindowIcon` 是所有带图标 Qt 窗口共用的类名族，旧实现还 `FindWindowW(cls)` 二次查找（连自己的
枚举结果都不认）。身份校验走窗口级 `PKEY_AppUserModel_ID`——注意 `SHGetPropertyStoreForWindow` **只读窗口级
属性**，不会回退到进程级 `SetCurrentProcessExplicitAppUserModelID`：所以首实例主窗口必须显式
`markWindowAppId` 写一份，第二实例再按它比对（读不到时兜底比对窗口所属进程 exe 与本进程相同）。
另外两条时序：首实例窗口晚于互斥量创建（二实例最多等 8s，每 100ms 枚举）；`FileForwardFilter` 晚于窗口
创建装好（`WM_COPYDATA` 用 `SendMessageTimeoutW` 看回执，回 0 说明没接住，隔 50ms 重发、最多 3s）。

### 22.3 能机检的口径要经得起"条目转列"

`check-ledger.ps1` 第 7 项原要求「小节内编号连续」。O-07 从「未动」转列「已修·待实测」后该节是
O-20~O-33 + O-07——编号必须跟条目走（转列不改号），"连续"判据与账本语义冲突，故去掉；保留
「全文不重复 / 状态词合法 / 标题条数 = 表格行数」。

## 23. R95：第五轮挂账清零（2026-12-22）

### 23.1 `avformat_seek_file` 对超界入点会"成功"——先把 duration 校验做在 seek 前

写 `wp-clip-tests` 时用 `start=99999s` 以为会触发 seek 失败分支，结果 `avformat_seek_file` 返回成功、
从文件尾部吐了 30 个包、`exportClipStreamCopy` 报"已导出"——旧代码的 seek 失败分支（只打日志继续
从头拷）没走到，却暴露了另一个同性质缺陷：入点越界不报错。修法：`startSec < 0` 与
`startSec >= duration` 在 `avformat_seek_file` 之前直接拒绝；seek 真失败才走报错 + 关输出 + 删空文件。
教训：FFmpeg 对越界 seek 常 clamp 成功，边界校验别指望 seek 帮你做。

### 23.2 `av_channel_layout_describe` 的返回值是"所需字节数"——定长缓冲静默截断，且往往不止一处

旧代码 `char layout_desc[64]; av_channel_layout_describe(&ch, layout_desc, sizeof(layout_desc));` 不看
返回值；8 声道自定义名布局需要 117 字节，被截成 63 字节后 `abuffer` / `aformat` 拿到残缺串。
更隐蔽的是同一变量还拼进 `args[256]` 与 `s16args[128]` 两个定长缓冲——只修第一个仍会在第二个截断。
修法：`core::describeChannelLayout` 两段式取长度、按需扩容；两处滤镜参数都用 `std::string` 动态拼。
回归：`wp-tempo-tests` 用 8 声道自定义名布局（`need=117 > 64`）验证完整描述且可还原。

### 23.3 安装器 `{autoprograms}` 随权限落在"当前用户"或"所有用户"开始菜单

`ensureShortcut()` 过去只查 `CSIDL_PROGRAMS`（当前用户）。管理员安装时 Inno 的 `{autoprograms}`
解析到 `CSIDL_COMMON_PROGRAMS`，运行期判定"没装"→ 再自装一份到用户目录 → 开始菜单两个同名快捷方式。
修法：双端一起改——`installer.iss` 两条 `[Icons]` 写 `AppUserModelID`；运行期先查用户目录、再查全机
目录，全机已有就收工，旧版全机快捷方式就地补写 AppID，无权限则不自装第二份。`package_checks.tests.ps1`
加断言锁两份文件的 AppID 一致（`kAppId` 是唯一真值源）。

### 23.4 挂账写"未能定位"≠ 真的没有：按 UI 文本回文件搜一次

O-42「播放列表抽屉双标题」在第五轮对齐时被判"两个抽屉各只有一个标题 Label"，留作"需复现或撤销"。
这轮直接对 `Main.qml` 搜 `播放列表 (`：`playlistDrawer` 顶部有一个标题、列表上方还有一个过滤区的同名
标题 Label——两个都是真的。删掉第二个即修。教训：UI 类挂账别只凭印象读结构，按文本 grep 一遍成本极低。

### 23.5 原子写：`remove + rename` 的窗口期会连旧文件一起丢，换 `QSaveFile`

`writeJson` / `writeBookmarks` / `MediaLibrary::save` 原本写 `.tmp` 后 `QFile::remove(目标)` 再
`rename`；remove 与 rename 之间崩溃/断电，旧文件已经没了、新文件还没就位。收口成
`wp::writeJsonFile`（`QSaveFile`，`commit()` 时原子替换），`wp-bridge-tests` 用临时目录验证写读回环、
覆盖与失败不破坏目标。
