# Changelog

本文件记录 windows-player 的版本演进。格式参考 Keep a Changelog；
版本号遵循语义化版本（MAJOR.MINOR.PATCH）。

## [Unreleased]

第四轮全量 code review（2026-09-30）：分内核 / 桥接 / 应用三批推进，共修复 35 项，
均为修复，无新增用户功能。本轮最关键的发现是**应用在本环境启动即完全失效**，
以及一个长期存在的退出期堆损坏。

### 阻塞级（应用此前在本环境不可用）

- **QML 模块加载失败**：`Main.qml` 给 `Frame` 赋 `color` 属性——Fusion 风格的 `Frame`
  （Pane）既没有 `color` 也没有 `radius`。这会让**整个 QML 模块加载失败**，
  `engine.rootObjects()` 为空，进程启动即退。改用 `Rectangle`（本面板本就是纯背景容器）。
- **调用了从未定义的函数**：`Component.onCompleted` 里 `root.setPosition(...)`
  （R88 窗口位置记忆）该函数从未实现，抛 TypeError 中断后续语句，连带命令行启动
  文件的自动 `open()` 也不执行。已补实现。
- **主题单例属性读取返回 undefined**：`Theme.*` 全部 70+ 处绑定报
  `Unable to assign [undefined] to QColor`——**整屏配色静默失效**（界面能跑但配色全乱）。
  Qt 6.8.3 + 本机构建下 `pragma Singleton` 的属性读取失效、JS 函数也不可用
  （`Lang.tr` 报 `not a function`）。已把 Theme 下沉为 C++ context property
  （新增 `src/bridge/Theme.h`）、Lang 字典下沉为 `PlayerController::langText()`。
- **Controls 样式不支持 background 定制**：Win11 默认 native 风格下，控制栏与进度条的
  自定义底色被静默丢弃。已显式 `QQuickStyle::setStyle("Fusion")`。

### 修复

- **字幕边界：4 类静默失效**（解析成功但结果不对，不报错）：
  - `end <= start` 产出**死条目** —— `findAt` 用半开区间
    `t >= start && t < end`，这类条目永远命中不了，却照样收进列表，
    条数看起来正常但字幕不显示，每次查找还要白扫一遍。真实 srt
    （尤其 AI 生成 / 转换器产出）常见这种倒序时间。现直接丢弃 ——
    把 `00:00:05-->00:00:02` 猜成 4 秒是编造数据。
  - **未闭合 `<` 吞掉后半段文本** —— 原实现遇到 `<` 就进入标签态直到见到
    `>`；整行没有 `>` 时后半段全丢。字幕里 `5<10`、`a<b` 是合法内容
    （数学式、不等号）。实测 `a < b and 5<10` 只剩 `"a "`。
    现在只有「`<` 与 `>` 配对 + 标签体含字母且不含空白」才当标签剥离。
  - **纯 CR 行尾整份字幕丢失** —— 只找 `\n` 切行，2002 年前的 Mac 格式
    （至今仍有）会被当成一行处理，解析结果为空。改为同时识别 `\n` / `\r\n` / `\r`。
  - 多逗号畸形时间（`00:00:01,000,500`）整条丢弃 —— 原实现只归一第一个逗号。

  测试同步补 18 项边界回归（原 17 项 + 新增）。其中两条是**我的测试预期
  写错、代码是对的**：MSVC 的 `sscanf("%lf")` 不解析 `nan`/`inf`（停在 `0`
  上），所以那类输入退化成 0 秒而非 NaN；以及 2 万条测试数据里
  `start = i % 60` 让时间每 60 条重复，`findAt` 返回首个命中而非最后一条。
  两处都已改成断言实际语义。



- **性能面板在播放结束后显示假的音画偏差**：EOF 后视频停在末帧而音频把缓冲排空
  （实测多走约 0.2s），此后音频时钟不再推进，drift 永久冻结在 -0.731s。
  那不是失步，是"已经没有音频样本可播了"，但报一个具体数字会让人误以为
  播放结束这段出了不同步。音频时钟越过视频末帧超过 0.4s 即判为缓冲已排空，
  打印 `drift=n/a`。
  顺带实测确认（180s 素材 3 分钟播放）：**播放期间 drift 在 ±0.23s 内振荡、
  无累积趋势**；concat 素材的拼接点（30s/60s）也无跳变，时钟基准重置正确。
  音频时钟采用基于 pts 的绝对推导（`last_end_pts_ - used/bps*speed`）而非
  逐帧累加，结构上就不会累积漂移 —— 这点原设计是对的。


- **色彩矩阵按分辨率猜，导致饱和色偏色**（静默失效，无告警）：渲染层一直用
  `height >= 720 ? BT.709 : BT.601` 判断色彩空间，矩阵系数本身经核算完全正确
  （与从 Kr/Kb 推导逐位吻合，中性色自检偏差 0.00），错的是**选择**。
  会在两类真实内容上偏色：>=720p 的 BT.601 内容（老 DVD / 模拟录制 / 早期监控录屏）
  被当成 709；<720p 的 BT.709 内容（网络小视频 / 竖屏短视频）被当成 601。
  实测饱和色偏差最大 39/255（15%），中性色 0 —— 灰色和肤色正常，只有高饱和区域偏，
  所以第一眼看不出来，看久了只觉得"发闷/发艳"。
  本仓全部测试素材的 `color_space` 都是 `unknown`，本地怎么测都发现不了。
  现改为 `VideoPlayer::open()` 读 `codecpar->color_space` / `color_range`，
  经 `colorMatrix()` / `fullRange()` 透传到 `presentYuv()`，
  元数据优先、未标注仍按分辨率兜底（保留旧行为不引入回归）。
  验证：用 ffmpeg 重封装造带 bt709 元数据的样本，运行后打印
  `[video] 色彩矩阵：BT.709（来自流元数据）`。



- **快捷键录制功能整体失效**（守卫脚本首日抓到）：`Keys.onPressed` 原挂在 `ApplicationWindow` 上，而 `ApplicationWindow` 不是 `Item`，附加属性附着必然跳过（引擎报 `Could not attach Keys property ... is not an Item`）。设置里点「改」后按任何键都无反应，捕获状态卡住不退出。已移至铺满窗口的 `Item videoStage` 并加 `focus: true`。常规快捷键因 R35 已迁至 `Shortcut`（基于窗口、不需要 Item）而一直可用，恰好掩盖了这个洞。
- **CI 门禁缺少 QML 运行时判据**：新增 `scripts/ci-check.ps1`，同时检查进程退出码与 stderr 中的 QML 错误 —— 后者才能抓住「跑起来了但功能不对」（配色静默失效、附加属性附着失败）。已实测可复现拦截：注入 `Frame.color` 后应用 `exit=-1`，守卫报出首条根因 `Cannot assign to non-existent property "color"`。


- **退出期堆损坏（0xC0000374，长期存在）**：`VideoImageProvider` 把 `std::mutex` +
  `QImage` 作为成员，而 `QQmlEngine::addImageProvider` 会**值复制** provider——
  带锁的类被值复制是未定义行为，且 `QImage` 隐式共享计数跨越副本。引擎析构释放其中
  一份后，残留计数指向已释放控制块。已把帧状态外移到 `VideoFrameSink`
  （新增 `src/bridge/VideoImageProvider.h` / `VideoFrameSink.h`），provider 变无状态适配器。
- **内核·分辨率切换崩溃**：`rebuild_video_buffers()` 释放 `sws_` 后从不重建，而
  `sws_getContext` 只在 `open()` 调过一次。任何分辨率中途变化（转码拼接流、HLS 自适应
  切档）后，RGB 回退路径的 `sws_scale(sws_, ...)` 解引用空指针。已重建 + 补空指针防护。
- **内核·均衡器静默失效**：`apply_tempo()` 的 1x 直通判据漏了 `eqPreset_`，
  用户在 1x 下开 EQ 时滤镜图被销毁，EQ 完全不生效。已修正判据。
- **内核·违反架构约束**：`chapters()` 用了 `QString`，但内核约定不含任何 Qt 头
  （此前靠 player-app 的 `/FI` 强制包含才编过）。已改为 `snprintf`。
- **内核·分配检查缺失**：`av_frame_alloc`/`av_malloc` 返回值未检查，OOM 即崩；
  尺寸乘法在 4K 下已接近 `int` 边界。已补全部检查并改用 `size_t`。
- **内核·字幕日志刷屏**：每条字幕打 2 行 stderr（上千条 = 上万行），拖慢 demux 供料
  线程。已改为只报异常。
- **内核·片段导出**：`ClipExporter` 缺流索引越界检查、忽略 `av_write_trailer` 返回值
  ——损坏文件仍报"成功"。已修。
- **桥接·配置写入非原子**：`settings.json` 是全部设置的唯一真值源，原实现直接
  truncate 覆盖，写到一半被杀则 `fromJson` 失败静默返回空对象 = 用户设置全丢。
  已统一为 `.tmp`+rename 原子写（含 `library.json`/`bookmarks.json`）。
- **桥接·预览缓存泄漏**：`previewPending_` 只 insert 不 delete，浏览媒体库几小时
  累积上千项，且该 key 被永久标记"正在抽"——缓存被淘汰后再也请求不回来。已修。
- **桥接·RHI 资源泄漏**：`VideoRhiRenderer` 无析构函数，纹理/缓冲/管线/srb 全不释放。
  已补析构，并修好 shader 加载失败时的"永久黑屏无恢复路径"。
- **桥接·弹幕串台**：换片时上一集的弹幕响应会覆盖当前集。加世代号丢弃过期响应，
  并把 16MB 文件哈希移出 GUI 线程。
- **桥接·路径比较不一致**：`MediaLibrary::removeEntry` 用 `==` 而 `find` 用
  `samePath`（归一 + 大小写不敏感），导致"找得到却删不掉"。已统一。
- **桥接·关机权限误判**：`acquireShutdownPrivilege` 先 `CloseHandle` 再读
  `GetLastError`，句柄关闭会重置 last error，把"权限没给上"误判成成功。已修正取值顺序。
- **应用·minidump 无效**：`ClientPointers=FALSE` 等于声明"没有异常上下文"，
  dump 里没有 ExceptionRecord，WinDbg 无法定位崩溃帧。已改为 `TRUE`。
- **应用·单实例转发失效**：硬编码窗口类名 `Qt683QWindowIcon`（含 Qt 小版本号），
  Qt 一升级即失效。改为类名族匹配（`Qt6<digits>QWindowIcon`）。
- **应用·多选打开丢文件**：单实例只转发 `argv[1]`，资源管理器多选打开时其余文件被
  静默丢弃。已改为转发全部参数。
- **应用·静态局部对象生命周期倒置**：`ThumbBar`/`JumpList` 是 `static` 局部变量，
  活到 `main` 返回——晚于栈上的 `QGuiApplication` 析构，析构时调 COM 已无源之水。
  已改为栈对象。
- **其他**：`SrtParser` 负时间轴防护；`AudioOutput` 的 FFT 暂存从函数级 static
  改为成员；`DanmakuClient` 死条件清理；teardown 守卫（弹幕 item 在
  `Component.onDestruction` 回写已释放父对象 = use-after-free）。

### 构建与工程

- **Qt 运行时自动部署**：此前 `CMakeLists.txt` 只自动拷 FFmpeg/SDL2/libass 的 DLL，
  Qt 的 31 个运行时 DLL 靠人工跑 `windeployqt`。"删掉 `build/` 重建"这种本该无害的
  操作会变成破坏性的（`0xC0000135` 或 `plugin not found`）。已挂到 POST_BUILD，
  与 `--qmldir app/qml`（**必须带 `/qml`**）一起固化在 CMake 里。
- **打包脚本重写**：`scripts/package.ps1` 改为单命令完成"环境体检 → 构建 → 跑测试
  → 组装 → 校验"，版本号单一真值源（`project(VERSION ...)`），新增 `-SkipBuild`/
  `-NoZip`/`-Installer`/`-CheckOnly`/`-Manual` 五个参数与产物完整性校验。
  新增 [docs/PACKAGING.md](docs/PACKAGING.md)。
- **PITFALLS 补两节**：§12 QML 单例/样式的失效模式与调试手法；§13 堆损坏定位流程
  （`_CrtCheckMemory` 在 Release 下是空操作、`HeapValidate`+VEH 才是有效手段）。

## [1.7.0] — 2026-09-25（R85~R88）

1.6 发布后的第十批：字幕深水区 + 导航与多屏补件（小批快跑延续）。

### 字幕（R85）

- 字幕样式预设：字号/边距/双语间距/次行颜色四参数打包为命名快照（presets.json），
  设置页存为/切换/删除；应用走既有 setter（预设是快照不是第二真值源，改参数后
  预设不跟着变）；当前档名随 settings.json 记忆

### 导航（R86/R87）

- 章节导航：上一/下一章 Shift+Left/Right（章内已播 >3s 先回本章开头的标准 prev
  语义），章节菜单点亮当前章（有内挂章节的 mp4/mkv 生效）
- F1 快捷键提示卡：汇总表读 R35 键位表实时渲染（改键后即时反映），改键面板与
  提示卡共用一份 action→名称映射

### 多屏（R88）

- 窗口位置按屏记忆：关窗记 x/y + 屏 displayName，重启回原屏原位；屏已拔/坐标
  越界时回落系统默认定位（NaN 哨兵，不硬设）

## [1.6.0] — 2026-09-24（R79~R83）

1.5 发布后的第九批：智能播放 + 体验补件（批次缩至 5 轮，小批快跑）。

### 智能播放（R79）

- 自动跳过片头/片尾：open 后台 blackdetect 预扫（前 90s/后 60s 窗口，全异步链式），
  片头黑段自动越过、片尾一次性提示"实质播完"；结果 md5 缓存（二次打开即命中）；
  网络流跳过；开关持久化、默认关（预扫有 IO 成本）

### 体验补件（R80/R81/R82）

- 播放列表搜索过滤：Drawer 搜索框 300ms 防抖、view-only 语义（过滤条目携带原始
  索引防点击错位，连播推进不被过滤打断），过滤态禁拖拽
- HDR 亮度微调修复：亮度对 HDR 改为 tonemap 前曝光（±1 档，Reinhard 缓滚），
  不再把已压到 1.0 的高光裁平（SDR 行为不变）
- 视频旋转按片记忆：rotation.json（竖拍片转一次重启自动转正），双击复位即清记忆

### 桌面集成（R83）

- 拖拽到任务栏图标：DragAcceptFiles + WM_DROPFILES（窗口最小化时的唯一拖拽入口），
  语义对齐 QML DropArea（字幕装载/文件夹展开/视频打开），完成后前置窗口

## [1.5.0] — 2026-09-24（R71~R77）

1.4 发布后的第八批：交互密度 + 系统协同 + 内容管理。

### 画面与交互（R72/R74）

- 显示比例：适应源（默认）/ 16:9 / 4:3 / 拉伸填满四档（几何层实现，与画面手势
  transform 分层互不冲突；持久化）
- 截图连拍参数化：帧数（2~30）/采样率（1~24fps）对话框 + 最近值记忆（右键菜单
  "连拍 PNG…"）

### 系统协同（R73/R76/R77）

- 播放防休眠：真在播时系统/屏幕保持常亮（SetThreadExecutionState，
  QueuedConnection 单点重算保证 per-thread 语义正确；暂停/停止即恢复休眠计划；
  默认开，可关）
- 设置导出/导入：schemaVersion 校验（未来版本拒绝）、导入后热应用（无需重启）
- 任务栏进度条：播放=绿色进行、暂停=黄色、停止清除（复用 R21-2 ITaskbarList3
  栈，1s 节流防拖累任务栏重绘）

### 内容管理（R75）

- 章节标记：播放中打点（3s 去重防手抖）→ OBS/YouTube 兼容格式导出（每行
  `M:SS 标题`，可贴进视频简介）；会话级，换片自动清空

（R71 缩略图条经调研确认 R36 悬停预览已覆盖核心价值，零代码改动顺延）

## [1.4.0] — 2026-09-24（R63~R69）

1.3 发布后的第七批：字幕/信息深水区 + 性能可视化。

### 字幕与列表（R63/R65/R67）

- libass 特效标签：srt 的 `{...}` ASS 标签透传（卡拉OK `\k`/定位 `\pos` 生效）+
  `\fn` 字体切换过滤（不可信 srt 的字体回退注入面 + 统一样式）
- 播放列表媒体信息列：条目右侧显示 时长·分辨率（delegate 可见时惰性 ffprobe +
  进程内缓存 + 代数计数刷新，大列表不卡 UI）
- 字幕偏移导出（R57 挂账）：调好的时间偏移一键固化成 `<原名>.shifted±x.xs.srt`
  （时间戳平移重写 + 重编号，任意播放器直接对上口型）

### 诊断与体验（R66/R68）

- 启动性能剖析：`WP_BOOT_PROF=1` 输出五阶段耗时（proc-start/qt-app/controller/
  qml-loaded/window-ready），瓶颈定位不盲优化
- 截图格式选项：PNG 无损 / JPEG+质量滑杆（`saveToFile` 无质量参数，落盘改走
  controller 侧 `QImage::save`；格式/质量持久化）

### 音频可视化（R69）

- 频谱条：音频回调线程 256 点 FFT → 16 个对数频带（40Hz~16kHz，attack 即时/
  decay 平滑），视频区底部 Canvas 50ms 轮询渲染，零锁（原子频带数组）；开关
  持久化默认关

（R64 弹幕屏蔽词经调研确认 R26 已全链路建成，零代码改动——记录教训后顺延）

## [1.3.0] — 2026-09-24（R53~R61）

1.2 发布后的第六批：挂账清偿（R53/R54）+ 进阶用户补件。

### 挂账清偿

- 精确剪辑重编码导出（R53，R30 挂账）：片段起止点 → 帧精确 MP4（libx264 CRF /
  NVENC/QSV/AMF 硬编探测，-ss 前置逐帧解码），与流拷贝模式并存（快但不精确 vs
  帧精确但慢），右键菜单直达
- HDR 白点色调映射（R54，R28 挂账）：MaxCLL/mastering 元数据进 shader 替换固定
  ×2 余量（高光不死白/暗场提得动）；顺带修复 R29 画面调节四参数因 std140 布局
  错位从未生效的隐性 bug

### 进阶用户（R55/R57/R58/R60）

- 播放列表智能排序：剧名-季-集自然排序（QCollator numericMode，S2E10 排在
  S2E9 后），批量入列生效、手动拖拽不被覆盖
- 字幕时间轴偏移：±60s 滑杆（对白不同步补偿，持久化）
- 音轨延迟：±5s 滑杆（音画不同步补偿，只动同步比较不动进度条，持久化）
- 截图连拍：当前时刻起 N 帧 PNG 序列（image2，独立子目录）

### 可靠性与扩展（R56/R59/R61）

- 崩溃反馈包一键导出：dmp + 环境说明 → 桌面 zip（无 dump 也可打包，info.txt
  提醒脱敏）
- 看完关机/睡眠：列表播完触发 60s 可取消倒数（不持久化——误触发代价高）
- 语言包外部化：lang/en.json 覆盖内置英文词典，热加载（用户可自译免重编译）

## [1.2.0] — 2026-09-24（R43~R51）

1.1 发布后的第五批：挂账清偿 + 体验补件 + 可诊断性。

### 全局与诊断（R43/R51）

- 全局热键：Ctrl+Alt+P 暂停 / Ctrl+Alt+N 下一集（RegisterHotKey，最小化也生效；
  冲突提示；随 settings.json 持久化，R35 挂账清偿）
- 崩溃报告离线包：minidump 落盘（AppData/crash.dmp，WinDbg/VS 可直接打开）+
  三件套收集说明（dmp/启动日志/版本，复现步骤由用户补填）

### 画质与音质（R46）

- 响度归一化（loudnorm，EBU R128）：开关 + 目标响度可调（对白忽大忽小拉平）；
  前置滤镜链架构（插在 atempo 前，响度统计按原始时间轴）
- 均衡器：人声/音乐/电影三预置 + 自定义 10 段（改段自动进自定义档，即时生效）

### 播放与导出（R44/R47/R50）

- 进度条悬停缩略图缓存上限：超 200MB 按 mtime 淘汰最旧（R36 挂账清偿）
- 动图导出：片段起止点 → GIF（palettegen/paletteuse 两遍法调色板）或 APNG，
  三档帧率/宽度，视频区右键菜单直达
- 画面手势：双指缩放/平移/旋转（PinchHandler），Ctrl+滚轮鼠标模拟，
  缩放态拖拽平移，双击复位（未变换时保持全屏语义）

### 界面与信息（R45/R48/R49）

- 字幕双语叠放：次行间距/颜色可调（libass 双事件 Sub2 样式）+ 字幕全文搜索
  （防抖搜索框，命中列表点击跳转）
- F4 视频信息面板：codec/pix_fmt/HDR 元数据/码率/轨道统计（与 ffprobe 同源）
- 播放历史统计：观看时长/完成度/最常播放 Top10（全本地，无网络上报）

## [1.1.0] — 2026-09-24（R23~R41）

1.0 发布后的功能批次：稳定性债清偿 + 深水区功能 + 体验横向铺开。

### 稳定性（R23/R24 收官）

- 1 小时循环 soak + 200 次开/关泄漏体检（docs/SOAK-R23.md）：0 崩溃、无资源泄漏
- 修复跨线程 `QQuickItem::update()` 崩溃（解码线程改 QueuedConnection 投递，
  消灭 soak 中 79,054 条警告与实测恶化的 0xc0000005）
- PacketQueue 世代计数：flush 唤醒阻塞生产者丢弃旧包（评审修复，含单测回归网）
- 退出时先停内核 join 视频线程（rhiItem_ UAF）；HICON 泄漏；AVIO 中断回调
  （网络断流不再冻结 GUI）；COPYDATA 尾部 NUL 修正
- 更新检查（Gitee Release latest 异步比较，仅提示可关）

### 字幕与弹幕（R25/R26/R31）

- libass 特效字幕落地：ASS/SRT 经 ass_render 出 RGBA 位图，第 4 纹理进 GPU 合成
- 弹幕打磨：字号/不透明度/显示区域/密度/屏蔽词 + 滚动/顶部/底部三模式轨道
- 外挂字幕自动匹配：同目录扫描 + 语言后缀评分（双语>简中>繁中>zh>eng）；
  手动拖入支持 .ass/.ssa

### 画质（R28/R29）

- HDR/10bit：PQ/HLG 色调映射 + BT.2020→709 色域收敛（shader 端）；
  高位深源归一化进 GPU 渲染路径（不再掉 RGB24 CPU 回退）
- 画面调节：亮度/对比度/饱和度/色温滑杆，实时生效，随文件记忆

### 播放功能（R30/R32/R34/R37）

- 截图升级：整视频区容器抓取（GPU+字幕+弹幕一并入图）
- 片段截取 v1：I/O 标记 + Ctrl+E 流拷贝导出（-c copy）
- 播放列表 2.0：拖拽排序、收藏置顶（持久化）、文件夹监视自动入列
- 流媒体进阶：直播流判定（禁拖动、EOF 不触发连播）；性能面板显示码率/直播标记
- 进度条悬停缩略图预览（5s 桶磁盘缓存 + ffmpeg 后台抽帧）
- A-B 循环（Ctrl+L）、书签（Ctrl+B，按文件持久化）、章节导航（章节菜单跳转）
- 音频输出设备热切换（不断播）+ 重采样器参数（soxr）

### 界面（R35/R38/R39/R40）

- 键位自定义：设置页可视化改键（捕获态）+ 冲突检测 + 持久化
- 画中画：主窗口变身 mini 模式（置顶/无边框/几何记忆，Ctrl+P）
- 主题 2.0：亮色主题 + 强调色（Theme 单例，运行时热切）
- 界面语言：中文/English 切换（轻量字典方案，Lang 单例）
- 媒体库 2.0：mtime 增量扫描（文件替换自动重取时长/缩略图）

## [1.0.0] — 2026-09-13（M0~M22）

首个正式版。自研播放内核（C++/FFmpeg/SDL2）+ Qt QML 界面：

- 播放核心：软解/硬解 D3D11VA、GPU YUV 渲染（QQuickRhiItem）、音频主时钟同步
- 字幕：SRT 解析渲染 + 内挂字幕流 + 多轨切换
- 播放列表/文件夹导入/EOF 连播/续播/倍速（atempo 变速不变调）
- 网络流 http/m3u8；弹弹play 弹幕对接
- Windows 桌面集成：单实例、任务栏缩略图按钮、跳列表
- 分发：Inno Setup 安装包（文件关联）+ 便携包；1h soak 验证
