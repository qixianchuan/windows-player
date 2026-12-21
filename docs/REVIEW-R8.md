# 第八轮 Code Review（2026-11-07，1.7.2 之后）

本轮以**实测为准**：先跑通构建、7 套单测与完整门禁（`ci-check.ps1` 含 smoke）作为基线，
再用自制片源与逐像素取样验证图形路径。所有结论都带 file:line 与可复现证据；与第五~七轮 review
已修/已挂账条目重复的一律不重复计数。

**计数口径**：本轮共 **27 条** = P0 2 + P1 6 + P2 10 + P3 9（25 条代码/构建 + 2 条文档）。
提交信息里的"17 项 P2/P3"按代码/构建计（10 P2 + 7 P3），不含 2 条文档修正。

## 本轮最重要的发现：HDR 传递函数是错的（P0，两条）

两个 shader 函数自 R28 引入起就写错了，而当时的验收备注是"实机观感核对留待用户"——
**从未被任何自动化覆盖**（CI 无 GPU 断言、无 HDR 素材）。本轮用 ffv1 编码的自制片源
（PQ/HLG 打标，8bit 与 10bit 各一份）配 `WP_SHOT` 抓窗逐像素取样，得到硬证据。

### P0-1 PQ（HDR10）EOTF 逆变换分母写错 → 整画面全白

| | 修前 | 修后 |
|---|---|---|
| PQ 中灰（源 Y=144，R150） | **R255 G255 B255** | R176 G172 B175 |
| PQ 黑场（源 Y=16，R0） | **R255 G255 B255** | R0 G0 B0 |
| PQ 0→235 渐变 | **整行恒 255** | 正常渐变 |
| SDR 中灰（对照组） | R150（正确） | R150（不变） |

- **位置**：`app/shaders/yuv.frag:19-30`
- **根因**：`pow(num / (c3 * d), 1/m1)` 而 `d = max(c1 - p, 1e-6)`。标准 ST 2084 的分母是
  `c2 - c3*p`（恒正，p≤1 时 = 0.164）。写成 `c3*(c1-p)` 后，只要 p > c1（约 0.1 nits 以上，
  即几乎所有可见像素）分母就趋近 1e-6，再经 `1/m1 ≈ 6.28` 次幂放大到 **1e32 量级**，
  Reinhard 恒返回 1.0。
- **修复**：`num = max(p-c1,0); den = max(c2-c3*p, 1e-6); return pow(num/den, 1/m1)`。

### P0-2 HLG 逆 OETF 与 OOTF 两段全错 → 黑电平抬到中灰

| | 修前 | 修后 |
|---|---|---|
| HLG 黑场（源 Y=16） | **R135 G134 B134** | R0 G0 B0 |
| HLG 中灰（源 Y=144） | R12（本该居中） | 正常 |

- **位置**：`app/shaders/yuv.frag:33-42`
- **根因**：低段写成 `g*g*x + b*g`（一次函数），标准是 `x²/3`（二次）；高段写成
  `(exp((x-b)/a) - 1) * a²/12`，标准是 `(exp((x-c)/a) + b)/12`。
- **修复**：按 ARIB STD-B67 重写，并按 `maxLum` 把 1.0 归一化到源峰值（PQ 是 /10000，
  HLG 是 /1000）——原先 `tonemapSDR` 里的 `srcPeak/100` 是对"未归一化的不同量纲"乘的，
  两条路径的白点差 10 倍。

## P1

| # | 问题 | 证据 | 修复 |
|---|---|---|---|
| 1 | **CI 的 gate 阶段退出码恒 0** | `-Command "…; exit $LASTEXITCODE"` 用**双引号**，外层 PowerShell 先展开 → 子进程拿到无参 `exit`。实测：双引号 exit=0、单引号 exit=3（同一份会 `exit 3` 的脚本） | 改单引号；第七轮 #10 修了 `-File` 分词，引号又开了第二个洞 |
| 2 | **ci-check build 阶段不校验产物** | `Select-String "player-app.vcxproj ->"` 只打印、不当判据。实测 `-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=TRUE` → configure 0 / build 0 / **无 player-app.exe**，而 pre-commit（-Fast 不含 smoke）照样绿 | 硬判 `Test-Path build\Release\player-app.exe` + 判"是本次构建产出" |
| 3 | **「关闭内挂字幕」关不掉** | QML 传 `subPref=-1`，而 `av_find_best_stream` 的 `wanted_stream_nb=-1` 语义是"自动挑最佳"。实测 t3sub.mkv：`-1 → 2`（仍选中）、`-2 → -1`（真关闭） | 新增 `VideoPlayer::kSubtitleOff = -2` 哨兵；桥接把 QML 的 -1 映射成它 |
| 4 | **播放列表"时长·分辨率"列恒空** | `ffprobe -of csv=p=0` 对 `format=duration:stream=width,height` 输出**两行**（`640,360` / `30.023`），`split(',')` 只有 2 段而判据要 `>=3`。实测 5 个文件全部 parts=2 | 改为按行解析：含逗号行=宽高，纯数字行=时长 |
| 5 | **EOF「列表播完」后 seek/play 全失效** | 该分支清空 `currentPath_`，而 `seek()` 的重开判据是 `finished() && !currentPath_.isEmpty()` → 恒假 → 落到无人消费的 `player_.seek()`（解码线程已 join）。`play()` 也只解暂停 | EOF 不再清 `currentPath_`；`play()` 在 `finished()` 时走重开路径 |
| 6 | **流偏好跨片残留** | `audioPref_/subPref_` 只在换轨时写、从不清零 → 上一部选了流 2，下一部只有 1 条音轨时 `av_find_best_stream(wanted=2)` 返回 `AVERROR` → 判成"无音频" | `open()` 里复位为 -1 |

## P2

| # | 问题 | 修复 |
|---|---|---|
| 7 | **多选拖入"什么都不播"**：`clearPlaylist()+addToPlaylist()`，C++ 侧因 `currentPath_` 非空而不自动播 | QML 改走 `open(paths[0]) + addToPlaylist(其余)`，与单实例转发同口径 |
| 8 | **拖文件夹不播、也不监视**：只有 FolderDialog 分支调 `watchFolder` | 拖拽分支补 `open(files[0]) + addToPlaylist + watchFolder` |
| 9 | **文件夹监视只追加不删除**：目录里删掉/改名的文件仍留在列表，连播到它 `open` 失败停住 | 全量 diff：新增追加、消失移除（新增 `removeFromPlaylist` 并维护 `current_` 下标） |
| 10 | **内挂字幕只留最近 60 条**（≈2 分钟）：往回拖时更早字幕整段消失 | 改为按时间窗裁剪（保留当前位置往前 120s）+ 2000 条兜底 |
| 11 | **`MediaLibrary::find()` 返回内部指针**，`entries_` 扩容即悬垂 | 改 `findIndex()` + `at(idx)`，不跨修改点持有 |
| 12 | **依赖脚本在干净机器上建不出依赖却打印 [OK]** | `New-Item` 建目标目录；判原生工具退出码；解压后重排顶层目录（Expand-Archive 保留 zip 顶层，实测）；`fetch-libass-runtime` 补 `param([string]$DestDir)`（原先 `-DestDir` 被静默丢弃）并创建 `{lib,bin,include\ass}` |
| 13 | **`crashinfo.ps1` 无 BOM + 中文正则** → PS 5.1 按 936 解码、永不命中（实测 NOMATCH / 带 BOM 时 MATCH） | 改写为带 BOM + `\u` 转义 |
| 14 | **`subSecondColorAss()` 裸 `std::stoi`**（第六轮挂账）：手改/导入坏 settings 即 abort | 改 `QString::toInt(&ok,16)`，非法按整色无效回默认 |
| 15 | **测试空断言**：`nanSafe` 全称量化（整条丢弃时恒 true）、`CHECK(true, …)` | 先固定"必须入库"，`test_ass` 改等值断言 |
| 16 | **`VideoPlayer.h` 用 `std::clamp` 却未 include `<algorithm>`**（单独 include 该头的 TU 编不过，实测 C2039） | 补 include |

## P3（9 条：代码/构建 7 + 文档 2）

| # | 问题 | 修复 |
|---|---|---|
| 17 | **`CMakeLists.txt`：`/FI"…"` 在 Ninja 下被原样传给 cl → C1083（实测全仓编不过）** | 拆成两个参数 |
| 18 | **`CMakeLists.txt`：QtGui 版本化 include 少一层 `include/`（实测路径不存在）** | 修正 + `EXISTS` 守卫 |
| 19 | **`cmake --install` 注释是空承诺（全文件 0 条 `install()`，实测 exit 0 产出 0 文件）** | 改为指向 `package.ps1` |
| 20 | **`installer.iss`：`AppVersion "1.7.1"` 硬编码（project 已是 1.7.2）** | 改 `__APP_VERSION__/__DIST_DIR__` 占位；`package.ps1` 替换后校验占位符是否残留 |
| 21 | **`soak.ps1` / `leakcheck.ps1`：全文 0 个 `exit`、不判退出码 → 秒崩也 exit 0** | 补"非零退出 + 样本 <2 判失败" |
| 22 | **`Main.qml`：重复 `id: ma`** | 改 `libTileMouse` |
| 23 | **`Main.qml`：死 Timer（`perfText.text = perfText.text` 自赋值）** | 删除并留单一定时器 + `triggeredOnStart` |
| 24 | **`docs/PACKAGING.md` §9.1/§9.4 仍教 `-File … -Only check,build,test,smoke`（实测 exit 3）** | 改 `-Command` |
| 25 | **README/ci-check 文案"6 个单元测试套件"（实际 7 个）** | 已改；README 里重复的一行命令已删 |

## 本轮亲踩并固化

**`edit` 工具会丢掉 `.ps1` 的 UTF-8 BOM**。我改完 6 个脚本后，`ci-check.ps1` 直接变成
PS 5.1 解析失败（`Unexpected token`），与第七轮 #11 是同一个坑的第三次复发。处置：
① 全部补回 BOM；② 在 `ci-check.ps1` 的 check 阶段新增**字节级**守卫——含非 ASCII 的
`.ps1` 必须带 BOM。语法检查（`ParseInput`）挡不住这条，因为**用错编码解出的乱码也能解析通过**
（第七轮 review 那次"全 0 错误"的体检就是这么漏的）。

## 验证

- 构建：VS2022 Release，0 error（仅 2 条既有环境 warning：translations / VCindir）
- 单测：7 套全绿（含本轮改过断言的两套）
- 门禁：`ci-check.ps1` 完整跑通（check → build → test → package → smoke，5 个冒烟场景全绿）
- HDR 修复：PQ/HLG 各 2 个片源 + SDR 对照组，逐像素取样（见上文表格）
- 字幕关闭：链接 `VideoPlayer.obj` 的独立探针实测 `-1 → 2`、`-2 → -1`
- 反向验证：`-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=TRUE` 建出的目录里无 `player-app.exe`，新判据会 `Step-Bad`
