# windows-player 打包指南

面向团队成员：从零环境准备到产出可分发包的完整操作手册。

- **一句话版本**：`powershell -ExecutionPolicy Bypass -File scripts\package.ps1`
- **脚本位置**：`scripts/package.ps1`
- **产物目录**：`dist/`

## 我想做什么 → 跑哪个脚本

| 我想… | 跑什么 | 耗时 |
|---|---|---|
| **装上提交门禁**（一次性，之后每次 commit 自动跑） | `scripts\install-hooks.ps1` | 秒级 |
| 提交前自查（环境 + 编译 + 6 个单测） | `scripts\ci-check.ps1 -Fast` | ~1 min |
| 确认"能不能用"（上面 + 打包校验 + 便携包冒烟） | `scripts\ci-check.ps1` | ~5 min |
| 出可分发的包（便携包 / 安装器） | `scripts\package.ps1` | ~6 min |
| 换机器、或依赖丢了，重新准备 `third_party/` | `scripts\fetch-deps.ps1` | ~15 min |
| 看手工命令（换 Ninja 生成器 / 自定义裁剪） | `scripts\package.ps1 -Manual` | 秒 |

> **为什么要有 ci-check**：编译通过 ≠ 应用能跑。第四轮 review 查出 4 个 P0 级
> 故障会让 QML 模块加载失败、进程启动即退（`engine.rootObjects()` 为空直接
> `return -1`），而编译与 qmllint 全程零告警。它同时检查**进程退出码**与
> **stderr 里的 QML 错误**，后者才能抓住"跑起来了但功能不对"。
> 详见 [PITFALLS §12](PITFALLS.md)。

> **三个脚本的分工**：`fetch-deps` 只管把依赖放进 `third_party/`；
> `ci-check` 是守门（判定能不能用，可只跑局部）；`package.ps1` 面向发版
> （产出可分发的包）。CI 里三者是流水线的前三个阶段，见 §9。

---

## 目录

1. [环境准备与依赖检查](#1-环境准备与依赖检查)
2. [打包流程（标准操作）](#2-打包流程标准操作)
3. [命令与参数说明](#3-命令与参数说明)
4. [产物输出位置与验证](#4-产物输出位置与验证)
5. [产物验证方法（冒烟测试）](#5-产物验证方法冒烟测试)
6. [常见问题与报错解决](#6-常见问题与报错解决)
7. [进阶：手动分步执行](#7-进阶手动分步执行)
8. [附录](#附录)
9. [CI 流水线](#9-ci-流水线)

---

## 1. 环境准备与依赖检查

### 1.1 系统要求

| 项目 | 要求 |
|---|---|
| 操作系统 | Windows 10 1809+ / Windows 11（x64） |
| 磁盘空间 | 源码 + 构建 ≈ 2.4 GB（其中 `third_party` 占 2.1 GB） |
| 架构 | 仅 x64（项目未提供 x86 构建） |

### 1.2 需要安装的工具

| 工具 | 版本 | 用途 | 安装方式 |
|---|---|---|---|
| **Visual Studio 2022** | 2022（任一 SKU） | C++20 编译器 + MSBuild | 官网安装器勾选工作负载 **"使用 C++ 的桌面开发"**；命令行方式：<br>`vs_BuildTools.exe --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --quiet` |
| **CMake** | ≥ 3.24 | 构建系统 | <https://cmake.org/download/>（安装时勾选 "Add to PATH"） |
| **Inno Setup 6** | 6.x | **仅在需要安装包时** | <https://jrsoftware.org/isdl.php>（默认装到 Program Files，无需配置） |

> 💡 只做开发调试的话，**Inno Setup 可以不装**。脚本会自动跳过并给出提示。

### 1.3 第三方依赖（放在 `third_party/`，不进版本库）

这些是大型二进制包，需要单独下载。**不装齐会导致 configure 或编译直接失败。**

先确认目录结构（`package.ps1 -CheckOnly` 会自动检查）：

```
third_party/
├── qt/6.8.3/msvc2022_64/     Qt 6.8.3      约 1.8 GB
├── ffmpeg/                   FFmpeg 7      约 180 MB
├── sdl2/                     SDL2          约 20 MB
├── libass/                   libass + 字体栈  约 18 MB
└── testmedia/                测试素材（可选，soak/手工验证用）
```

**获取方式：**

#### Qt 6.8.3

用官方 `aqtinstall` 工具（推荐，只装需要的模块，可省 1.2 GB）：

```powershell
pip install aqtinstall
aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 `
    --archives qtbase qtdeclarative qtquickcontrols2 qtquick3d `
    -O third_party/qt
```

> `--archives` 只取用得上的模块。**不要用完整包**——完整 SDK 里 `QmlLS`（语言服务器）和
> `QmlDom` 两组库就占 1.4 GB，而本项目从不链接它们。
> 另外 Qt 的 CMake 配置会检查 debug 库（`*d.lib`）是否存在，**裁剪时务必保留它们**，
> 否则 `find_package(Qt6 ...)` 会直接失败。

#### FFmpeg（BtbN shared 包）

必须用 **shared** 构建（`.dll` + `.lib` 分开），static 包无法按需链接：

```powershell
# 下载 win64-lgpl-shared 包，解压到 third_party/ffmpeg
#   → third_party/ffmpeg/{bin,include,lib,presets}
# 国内网络：GitHub 直连会被重置，需走镜像
#   仓库内 third_party/mtget.py 是多线程分段下载器（gh-proxy 镜像）
python third_party\mtget.py
```

#### SDL2

从 <https://github.com/libsdl-org/SDL/releases> 下 `SDL2-devel-*-VC.zip`，
解压到 `third_party/sdl2`（需含 `include/`、`lib/x64/SDL2.lib`、`lib/x64/SDL2.dll`）。

#### libass + 字体栈

需要 `ass.lib` 与运行时依赖（freetype/harfbuzz/fribidi/glib/iconv/unibreak 等 30+ 个 DLL）：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\fetch-libass-runtime.ps1
```

> 缺 libass 时项目**仍可编译**，只是特效字幕（`.ass`/`.ssa`）回退到纯文本渲染。

### 1.4 一键体检

随时运行，确认环境齐备：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -CheckOnly
```

输出示例：

```
=== windows-player 打包 ===

[1/4] 环境体检
  [OK] cmake version 3.29.0
  [OK] Visual Studio: C:\Program Files\Microsoft Visual Studio\2022\Community
  [OK] third_party\ffmpeg
  [OK] third_party\sdl2
  [OK] third_party\qt\6.8.3\msvc2022_64
  [OK] third_party\libass
  [OK] 环境体检通过
  版本: 1.7.2

[额外] 校验现有 build\Release 产物
  [OK] player-app.exe
  [OK] platforms\qwindows.dll
  [OK] qml
  [OK] Qt6Quick.dll

[OK] 体检完成，未产出任何文件
```

体检失败会列出全部缺失项并以退出码 `1` 结束。

---

## 2. 打包流程（标准操作）

### 2.1 完整流程

```powershell
cd C:\path\to\windows-player
powershell -ExecutionPolicy Bypass -File scripts\package.ps1
```

脚本按 4 步依次执行：

```
[1/4] 环境体检      验证 cmake / VS / 四个第三方依赖
                    读取版本号（来自 CMakeLists 的 project(VERSION ...)）

[2/4] 构建          cmake -S . -B build -G "Visual Studio 17 2022" -A x64
                    cmake --build build --config Release
                    ├─ 自动部署 Qt 运行时（windeployqt，CMake 的 POST_BUILD 钩子）
                    └─ 跑 12 个单元测试套件（任一失败即中止打包）

[3/4] 校验+组装     校验 build\Release 的 Qt 运行时完整性
                    组装 dist\windows-player-<版本>-portable\

[4/4] 产出          压缩 .zip
                    （-Installer 时额外编译安装包）
                    最终产物完整性校验
```

首次执行（含编译）约 3-8 分钟；之后用 `-SkipBuild` 约 30 秒。

### 2.2 发版流程

版本号是**单一真值源**：`CMakeLists.txt` 第 2 行的 `project(... VERSION x.y.z)`。

```powershell
# 1) 改版本号
#    编辑 CMakeLists.txt：
#    project(windows-player VERSION 1.8.0 LANGUAGES CXX)

# 2) 更新变更日志
#    编辑 CHANGELOG.md，把 [Unreleased] 段落归入新的版本节

# 3) 打包（版本号自动跟随，无需在脚本里再填一遍）
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -Installer

# 4) 提交
git add CMakeLists.txt CHANGELOG.md
git commit -m "release: 1.8.0"
git tag v1.8.0
git push --tags
```

> 打包脚本会自动把 `installer.iss` 里的 `AppVersion` 与 `DistDir` 替换成当前版本，
> **不需要手工同步** `scripts/installer.iss`。

### 2.3 迭代打包（开发期最常用）

改完代码只想快速验证产物：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -SkipBuild -NoZip
```

省掉重新编译和 zip 压缩，30 秒内出包。

---

## 3. 命令与参数说明

### 3.1 打包脚本参数

| 参数 | 作用 | 适用场景 |
|---|---|---|
| （无参数） | 环境体检 → 构建 + 测试 → 便携包 + zip | 日常发版 |
| `-SkipBuild` | 跳过编译，直接用 `build\Release` 已有产物 | 只改了 QML/资源，或反复试打包 |
| `-NoZip` | 不生成 `.zip`，只保留便携目录 | 产物很大（240 MB），只在本机测试时 |
| `-Installer` | 额外用 Inno Setup 产出 `.exe` 安装包 | 对外发布 |
| `-CheckOnly` | 只做体检，不产出任何文件 | 新机器配环境、CI 预检 |
| `-Manual` | 打印**可复制粘贴的手工分步命令**后中止，不执行任何操作 | 想换 Ninja / 并行编译 / 自定义裁剪，或想看清脚本到底做了什么 |
| `-Version <ver>` | 仅覆盖**产物目录名**的版本号 | 想打一个不带正式版本号的测试包<br>（不改 `CMakeLists.txt`） |
| `-Help` / `-?` | 显示帮助 | 忘了参数 |

**参数可组合**，例如：

```powershell
# 快速重打测试包（不编译、不压缩、目录名标 test）
powershell -File scripts\package.ps1 -SkipBuild -NoZip -Version 1.7.2-test

# CI 预检
powershell -File scripts\package.ps1 -CheckOnly

# 导出等价的手工命令（不执行任何操作）
powershell -File scripts\package.ps1 -Manual
```

### 3.2 退出码

| 退出码 | 含义 | 排查方向 |
|---|---|---|
| `0` | 成功 | — |
| `1` | 环境体检或构建/测试失败 | 看脚本输出的 `[X]` 行 |
| `2` | 产物完整性校验未通过 | 产物缺关键文件，**不要分发**，见第 6 节 |

### 3.3 底层命令（脚本内部执行，便于手工排查）

```powershell
# 配置
cmake -S . -B build -G "Visual Studio 17 2022" -A x64

# 构建（POST_BUILD 会自动跑 windeployqt 部署 Qt 运行时）
cmake --build build --config Release

# 只构建主程序（快）
cmake --build build --config Release --target player-app

# 构建 + 跑单元测试
cmake --build build --config Release --target `
    wp-core-tests wp-srt-tests wp-audio-tests `
    wp-packet-tests wp-ass-tests wp-danmaku-tests wp-tempo-tests wp-color-tests wp-timeline-tests wp-process-tests `
    wp-bridge-tests wp-clip-tests
$env:SDL_AUDIODRIVER="dummy"
build\Release\wp-core-tests.exe

# 手动部署 Qt 运行时（正常不需要，POST_BUILD 已自动做）
third_party\qt\6.8.3\msvc2022_64\bin\windeployqt.exe `
    --release --no-translations `
    --qmldir app\qml `
    --dir build\Release build\Release\player-app.exe

# 安装包（脚本已自动处理版本号，一般不需手动）
"C:\Program Files (x86)\Inno Setup 6\ISCC.exe" scripts\installer.iss
```

### 3.4 关键参数为什么是这些

| 参数 | 原因 |
|---|---|
| `windeployqt --qmldir app\qml` | **必须带 `/qml`**。windeployqt 靠扫描 import 决定部署哪些 QML 模块；只写 `--qmldir app` 扫不到 `Main.qml`，会漏掉 `QtQuick.Controls` 等模块，运行时报 `plugin "qtquickcontrols2plugin" not found` |
| `windeployqt --no-translations` | 项目不用 Qt Linguist（国际化走 C++ 字典表，见 `PlayerController::langText`），省掉无用的翻译资源 |
| `-A x64` | 与 Release x64 产物、`dist` 输出保持一致；混用 x86 会导致运行库缺失 |
| `SDL_AUDIODRIVER=dummy` | 让单元测试在无声卡的机器/CI 上也能跑（内核用 SDL 的虚拟输出设备） |

---

## 4. 产物输出位置与验证

### 4.1 产物清单

```
dist/
├── windows-player-1.7.2-portable/          便携目录（可直接运行）
│   ├── player-app.exe                       主程序
│   ├── README.txt                           使用说明（脚本自动生成）
│   ├── Qt6*.dll (约 31 个)                  Qt 运行时
│   ├── avcodec-63.dll / avformat-63.dll /   FFmpeg 运行时
│   │   avutil-61.dll / swscale-10.dll /     （共约 81 个 DLL，含 SDL2/libass 依赖）
│   │   swresample-7.dll
│   ├── vcruntime140.dll 等                 MSVC 运行时（目标机可能没装 VC++ 运行库）
│   ├── platforms/qwindows.dll               Qt 平台插件【缺则无法启动】
│   ├── qml/                                 QML 模块树（含 Fusion 样式）【缺则控件报错】
│   ├── tls/                                 TLS 后端【缺则更新检查/弹幕的 HTTPS 静默失败】
│   └── plugins/, imageformats/              其余 Qt 插件
│
├── windows-player-1.7.2-portable.zip        便携包压缩档（约 240 MB）
└── windows-player-1.7.2-setup.exe           安装包（-Installer 时）
```

### 4.2 便携包与安装包的选择

| | 便携包 | 安装包 |
|---|---|---|
| **分发形式** | `.zip`，解压即用 | 单个 `.exe` 安装器 |
| **体积** | ~240 MB（zip） | ~120 MB（lzma2 压缩） |
| **写注册表** | 否 | 是（可选关联文件类型） |
| **卸载** | 直接删目录 | 控制面板卸载 |
| **适合** | 内部测试、绿色使用、快速试用 | 面向普通用户发布 |

安装包的可选任务（在安装向导里勾选）：
- **创建桌面快捷方式**
- **注册到"打开方式"**（`.mp4 .mkv .avi .mov .webm .flv .ts`）

> 安装包只写 `HKCU`（当前用户），不需要管理员权限即可安装。

### 4.3 脚本内置的产物校验

打包末尾会自动检查以下项，**任一缺失则以退出码 2 中止**：

| 检查项 | 为什么必须 |
|---|---|
| `player-app.exe` | 主程序 |
| `platforms\qwindows.dll` | Qt 平台插件，缺它直接拒绝启动 |
| `qml\QtQuick\Controls\Fusion\qmldir` | Fusion 样式（代码里 `QQuickStyle::setStyle("Fusion")`） |
| `Qt6Quick.dll` | Qt Quick 运行时 |
| `Qt6QuickControls2.dll` | Qt QuickControls2 运行时 |
| `vcruntime140.dll` | MSVC 运行时 |
| `avformat/avcodec/avutil/swscale/swresample` | FFmpeg 解码链路（注意 `sw*` 也是必需） |

---

## 5. 产物验证方法（冒烟测试）

打包脚本保证了**文件齐全**，但还需要确认**能真正跑起来**。

### 5.1 在包目录内运行（最真实）

```powershell
cd dist\windows-player-1.7.2-portable

# 无人值守冒烟：6 秒后自动退出，退出码 0 = 正常
$env:SDL_AUDIODRIVER="dummy"
$env:WP_QUIT_AFTER="6"
.\player-app.exe "D:\video\测试影片.mp4"
$LASTEXITCODE     # 期望 0；-1073740940 等非 0 值说明有问题
```

> 用**包目录里的 exe**，而不是 `build\Release\player-app.exe` —— 前者才是真正要分发的。

### 5.2 带截图的功能验证

```powershell
$env:SDL_AUDIODRIVER="dummy"
$env:WP_QUIT_AFTER="10"          # 10 秒后退出
$env:WP_SHOT="6,shot.png"        # 第 6 秒截图到 shot.png
.\player-app.exe "D:\video\测试影片.mp4"
```

**通过判据：**
- stderr 出现 `[rhi] 首帧 YUV` 或 `[video] 首帧到达`（画面已渲染）
- stderr 出现 `[audio] 设备已打开`（音频链路通）
- stderr 出现 `[sync] video=... audio=... drift=...`，drift 在 ±0.1s 内
- `shot.png` 大小 > 10 KB（不是纯黑画面）
- 退出码 0

**若 stderr 出现 QML 错误**（`Error:` / `not a function` / `Cannot assign`），说明 QML 模块没部署全，重跑 `windeployqt` 并检查 `--qmldir` 是否带 `/qml`。

### 5.3 便携包独立性验证（关键）

便携包的价值在于"换台机器也能跑"。用一个**干净环境**验证：

```powershell
# 临时清空 PATH 中的 Qt/FFmpeg 路径，模拟没配开发环境的机器
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
cd dist\windows-player-1.7.2-portable
$env:SDL_AUDIODRIVER="dummy"
$env:WP_QUIT_AFTER="6"
.\player-app.exe "D:\video\测试影片.mp4"
echo $LASTEXITCODE     # 期望 0
```

或者更直接：**把 zip 拷到另一台没装过本项目的机器上解压运行**。

### 5.4 自动化回归（多场景）

```powershell
$env:SDL_AUDIODRIVER="dummy"
$cases = @(
  @{n="空载";   a=@();                                              q=4},
  @{n="H.264";  a=@("third_party\testmedia\t3.mp4");                 q=9},
  @{n="ASS字幕"; a=@("third_party\testmedia\t3ass.mkv");            q=9},
  @{n="无音轨";  a=@("third_party\testmedia\v_only.avi");          q=8},
  @{n="4K";     a=@("third_party\testmedia\uhd4k.mp4");             q=10}
)
foreach ($c in $cases) {
    $env:WP_QUIT_AFTER = "$($c.q)"
    $p = Start-Process "dist\windows-player-1.7.2-portable\player-app.exe" `
         -ArgumentList $c.a -NoNewWindow -Wait -PassThru
    "{0,-10} exit={1}" -f $c.n, $p.ExitCode
}
```

**全部 `exit=0` 才算打包合格。**

### 5.5 关键环境变量（自动化测试用）

| 变量 | 作用 | 示例 |
|---|---|---|
| `WP_QUIT_AFTER` | N 秒后自动退出 | `10` |
| `WP_SHOT` | N 秒后截图；`秒,路径` | `6,shot.png` |
| `WP_PLAYLIST` | 启动时入列并播第一集 | `a.mp4,b.mp4` |
| `WP_LOOP` | `1` = 列表循环播放（压 EOF 重开路径） | `1` |
| `WP_SEEK_STRESS` | 每 200ms 随机 seek N 次 | `25` |
| `WP_OPENCLOSE` | 循环 open/close N 次（泄漏体检） | `5` |
| `WP_SPEED` / `WP_VOLUME` | 启动即设倍速/音量 | `2.0` / `0.5` |
| `SDL_AUDIODRIVER=dummy` | 用虚拟音频设备（无声卡/CI 必加） | — |

---

## 6. 常见问题与报错解决

### 6.1 环境体检类

#### `[X] cmake 未安装`

**解决**：安装 CMake ≥ 3.24 并勾选 "Add to PATH"，重开 PowerShell。

#### `[X] 未找到 Visual Studio（含 C++ 桌面开发工作负载）`

**原因**：只装了 VS 的其他工作负载，或装的是精简版。

**解决**：打开 VS Installer → 修改 → 勾选 **"使用 C++ 的桌面开发"** → 完成。

命令行方式（静默安装）：

```powershell
.\vs_BuildTools.exe --add Microsoft.VisualStudio.Workload.VCTools `
    --includeRecommended --quiet
```

#### `[X] 缺依赖: third_party/qt/6.8.3/msvc2022_64`

**解决**：见 [1.3 Qt 6.8.3](#13-第三方依赖放在-third_party不进版本库)。

#### `[X] 缺依赖: third_party/ffmpeg`

**最常见的坑：下载了 static 包。**

本项目需要 **shared** 构建（`bin/` 下有 `avcodec-63.dll` 等，且 `lib/` 下有对应 `.lib`）。

```powershell
# 自检
Test-Path third_party\ffmpeg\bin\avcodec-63.dll
Test-Path third_party\ffmpeg\lib\avcodec.lib
# 两者都要返回 True
```

若为 False，重新下载 `win64-lgpl-shared` 包。

#### `[X] 缺依赖: third_party/libass`

**解决**：`powershell -File scripts\fetch-libass-runtime.ps1`

> 这个不是硬性阻断 —— 缺失时项目仍能编译，只是 `.ass`/`.ssa` 特效字幕回退到纯文本。

### 6.2 配置与编译类

#### `CMake Error: Could NOT find FFmpeg`

**原因**：`FFMPEG_ROOT` 指向的目录结构不对，或 `lib/` 下缺 `.lib`。

**排查**：

```powershell
# 检查 CMakeLists 的默认值是否符合实际
# 默认：third_party/ffmpeg，需含 bin/ include/ lib/
Get-ChildItem third_party\ffmpeg
Get-ChildItem third_party\ffmpeg\lib\*.lib
```

**解决**：目录结构修正，或显式指定：

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
    -DFFMPEG_ROOT=C:/tools/ffmpeg `
    -DSDL2_ROOT=C:/tools/sdl2
```

#### `CMake Error: Could NOT find a package configuration file provided by "Qt6"`

**原因 1**：Qt 路径不对。检查 `third_party/qt/6.8.3/msvc2022_64/lib/cmake/Qt6/Qt6Config.cmake` 是否存在。

**原因 2（更容易踩）**：**裁剪 Qt 时把 debug 库（`*d.lib`）删了。**

Qt 的 CMake 依赖解析会检查 debug 库文件是否存在，缺了就报：

```
CMake Error at .../Qt6EntryPointPrivateTargets.cmake:
  Qt6EntryPointPrivateTargets.cmake:55 (include)
  .../QtPublicDependencyHelpers.cmake:145 (find_dependency)
Configuring incomplete, errors occurred!
```

**解决**：恢复被删的 `*d.lib`，或重装 Qt。**不要试图靠改 CMakeLists 绕过。**

#### `error C1083: 无法打开包括文件: "QQuickStyle.h"`

**原因**：用了 `QQuickStyle` 但 CMake 没链 `Qt6::QuickControls2`。

**解决**：确认 `CMakeLists.txt` 的 `find_package(Qt6 ... COMPONENTS ... QuickControls2)` 与
`target_link_libraries(... Qt6::QuickControls2 ...)` 都在。

#### `error LNK2019 / LNK2001: 无法解析的外部符号`

**原因**：CMakeLists 里某个源文件没加进 target 的源列表（例如新增了 `.cpp` 却忘了写进 `CMakeLists.txt`）。

**解决**：把新文件加到 `qt_add_executable(player-app ...)` 的源列表，**然后必须重新 configure**：

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

### 6.3 产物类

#### `[X] build\Release 产物不完整：platforms\qwindows.dll`

**原因**：绕过了 POST_BUILD 的 `windeployqt` 自动部署。常见于：
- 手动 `msbuild player-app.vcxproj` 构建
- 用 `-target probe` 之类只构建别的目标
- 换了构建目录后没重新完整构建

**解决**：

```powershell
cmake --build build --config Release --target player-app
```

或手工部署：

```powershell
third_party\qt\6.8.3\msvc2022_64\bin\windeployqt.exe `
    --release --no-translations --qmldir app\qml `
    --dir build\Release build\Release\player-app.exe
```

#### 运行时 `0xC0000135`（STATUS_DLL_NOT_FOUND）

**症状**：双击即闪退，命令行运行提示缺 DLL。

**排查**：

```powershell
# 用 dumpbin 看 exe 依赖了哪些 DLL
dumpbin /dependents build\Release\player-app.exe
```

常见缺 `Qt6*.dll` → 重跑 `windeployqt`；缺 `av*.dll` → 检查 FFmpeg 的 `bin/` 是否在部署目录。

#### 运行时 `module "QtQuick.Controls" plugin "qtquickcontrols2plugin" not found`

**原因**：`windeployqt` 没拿到 `--qmldir app\qml`，漏了 QML 模块。

**关键**：参数必须是 `--qmldir app\qml`（带 `/qml`），不是 `--qmldir app`。
后者会扫描 `app` 根目录，找不到 `Main.qml` 里的 import。

#### 运行时 `This application failed to start because no Qt platform plugin could be initialized`

**原因**：缺 `platforms/qwindows.dll`。

**解决**：重跑 `windeployqt`；脚本也有兜底逻辑（从 Qt 安装目录补拷），但仍建议先检查 `--dir` 参数指向对不对。

#### 界面配色全失效 / 日志刷 `Unable to assign [undefined] to QColor`

**症状**：界面能跑但所有颜色是默认/黑色；日志大量 `undefined` 报错。

**原因**：本项目**不使用 QML 单例**（`Theme` 是 C++ 侧的 context property，见 `src/bridge/Theme.h`）。
如果有人在 QML 里写了 `import player` 取 `Theme`/`Lang`，就会命中 Qt 6.8 在部分环境下
"单例属性读取返回 undefined" 的问题。

**解决**：QML 里直接用 `Theme.xxx`（由 `main.cpp` 注入的 context property），不要 `import player`。

### 6.4 打包类

#### `[X] FFmpeg DLL 缺失: swresample`

**原因**：FFmpeg 的重采样库叫 `swresample-7.dll`（`sw*` 前缀，不是 `av*`）。
如果校验规则写成了只查 `av*.dll` 会误报 —— 脚本已按核心 5 库逐个检查。

**排查**：

```powershell
Get-ChildItem dist\*-portable\*.dll | Where-Object { $_.Name -match "^(av|sw)" }
# 期望看到：avcodec / avdevice / avfilter / avformat / avutil / swresample / swscale
```

#### 压缩很慢 / zip 太大

**正常**：240 MB 的目录用 `Compress-Archive` 需要 1-3 分钟。中间过程无进度输出属正常。

**加速**：本地测试用 `-NoZip`；正式发版再压。

#### `-Installer` 提示找不到 ISCC.exe

**解决**：安装 Inno Setup 6（<https://jrsoftware.org/isdl.php>），默认路径无需配置。
装好后重跑 `-Installer`。

### 6.5 PowerShell 执行策略

#### `无法加载文件 ... 因为在此系统上禁止运行脚本`

**解决**（三种任选）：

```powershell
# 1) 单次绕过（推荐用这个）
powershell -ExecutionPolicy Bypass -File scripts\package.ps1

# 2) 当前用户永久放行
Set-ExecutionPolicy -Scope CurrentUser -ExecutionPolicy RemoteSigned

# 3) 改用 cmd 调用
powershell -ExecutionPolicy Bypass -Command "& '%CD%\scripts\package.ps1'"
```

#### 脚本输出中文乱码

**原因**：`package.ps1` 需保存为 **UTF-8 with BOM**。PowerShell 5.1 靠 BOM 识别脚本编码，
没有 BOM 会按 ANSI 解析导致中文乱码（且 BOM 缺失时语法也可能出错）。

**检查/修复**：

```powershell
$b = [IO.File]::ReadAllBytes("scripts\package.ps1")
if ($b[0] -ne 0xEF) { "缺少 BOM，需重新保存为 UTF-8 with BOM" }
```

用 VS Code / Notepad++ 保存时选择 `UTF-8 with BOM`。

---

## 7. 进阶：手动分步执行

需要定制产物、或排查脚本问题时，可绕过脚本手工执行。

> **不必手抄**——用 `-Manual` 让脚本把当前环境下等价的命令直接打出来：
>
> ```powershell
> powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -Manual
> ```
>
> 它会先做环境体检（保证清单在你这台机器上真的能跑），再打印 6 段可复制粘贴的命令：
> 配置 / 编译 / 单元测试 / 组装 / 部署 Qt 运行时 / 压缩+安装包，末尾附产物校验与冒烟命令。
> 其中 `windeployqt` 与 `ISCC.exe` 的路径是**探测出来的实际路径**，不是写死的模板。
>
> 下面的 7.1 是等价的静态版本，供阅读与离线参考。

### 7.1 完整手工流程

```powershell
# 1) 配置
cmake -S . -B build -G "Visual Studio 17 2022" -A x64

# 2) 编译（自动部署 Qt 运行时）
cmake --build build --config Release

# 3) 跑测试
cmake --build build --config Release --target `
    wp-core-tests wp-srt-tests wp-audio-tests wp-packet-tests wp-ass-tests wp-danmaku-tests
$env:SDL_AUDIODRIVER="dummy"
Get-ChildItem build\Release\wp-*.exe | ForEach-Object { & $_.FullName; $LASTEXITCODE }

# 4) 组装便携目录
$ver = "1.7.2"
$out = "dist\windows-player-$ver-portable"
Remove-Item -Recurse -Force $out -EA SilentlyContinue
New-Item -ItemType Directory -Force -Path $out | Out-Null
Copy-Item build\Release\player-app.exe $out
Copy-Item build\Release\*.dll           $out
foreach ($d in @("qml","platforms","plugins","imageformats","tls","networkinformation")) {
    if (Test-Path "build\Release\$d") { Copy-Item -Recurse "build\Release\$d" $out }
}
foreach ($rt in @("vcruntime140.dll","vcruntime140_1.dll","msvcp140.dll")) {
    Copy-Item "$env:SystemRoot\System32\$rt" $out -EA SilentlyContinue
}

# 5) 压缩
Compress-Archive -Path $out -DestinationPath "$out.zip"

# 6) 安装包（先改 installer.iss 的 AppVersion 与 DistDir）
& "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" scripts\installer.iss
```

### 7.2 定制产物

```powershell
# 只保留最小运行时（去掉调试符号、多余插件）
$out = "dist\windows-player-min-portable"
Remove-Item -Recurse -Force $out -EA SilentlyContinue
Copy-Item -Recurse "dist\windows-player-1.7.2-portable" $out
Remove-Item -Recurse -Force "$out\qml\QtQuick\Controls\FluentWinUI3"  # 没用到的样式
Remove-Item -Recurse -Force "$out\qml\QtQuick\Controls\Imagine"
Remove-Item -Recurse -Force "$out\qml\QtQuick\Controls\Universal"
Remove-Item -Recurse -Force "$out\imageformats"                        # 不需读非 Qt 支持的图片
```

> ⚠️ 裁剪后**必须**重跑 [5.3 便携包独立性验证](#53-便携包独立性验证关键)。
> 尤其别删 `qml\QtQuick\Controls\Fusion`——代码里显式 `setStyle("Fusion")`。

### 7.3 版本号速查

| 位置 | 作用 |
|---|---|
| `CMakeLists.txt:2` `project(... VERSION x.y.z)` | **唯一真值源**。包名、exe 内嵌版本、设置页显示、更新检查比较全用它 |
| `scripts/installer.iss` `AppVersion` | 打包时由脚本自动覆盖，一般不用手改 |
| `scripts/installer.iss` `DistDir` | 同上，自动覆盖 |
| `CHANGELOG.md` | 人工维护的变更日志 |

---

## 附录

### A. 目录速查

| 路径 | 说明 |
|---|---|
| `scripts/package.ps1` | **打包脚本**（本文主角） |
| `scripts/installer.iss` | Inno Setup 安装包定义 |
| `scripts/fetch-libass-runtime.ps1` | 下载 libass + 字体栈 |
| `scripts/soak.ps1` | 长时间稳定性压测 |
| `scripts/leakcheck.ps1` | 内存/句柄泄漏体检 |
| `build/Release/` | 构建产物（Qt 运行时已自动部署在此） |
| `dist/` | **打包输出**（已 gitignore） |
| `third_party/` | 第三方依赖（已 gitignore） |
| `docs/ARCHITECTURE.md` | 架构说明 |
| `docs/DEBUGGING.md` | 崩溃/性能排查（含 `resolve_rva.py`） |
| `docs/PLAN.md` | 迭代规划 |

### B. 相关文档

- [USER-GUIDE.md](USER-GUIDE.md) — 面向终端用户的功能与快捷键
- [DEBUGGING.md](DEBUGGING.md) — 崩溃符号化、性能剖析
- [ARCHITECTURE.md](ARCHITECTURE.md) — 内核/桥接/UI 三层设计
- [PLAN.md](PLAN.md) — 迭代记录与验收标准

### C. 命令速查卡

```powershell
# 环境体检
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -CheckOnly

# 导出等价的手工分步命令（不执行任何操作）
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -Manual

# 标准打包（便携包 + zip）
powershell -ExecutionPolicy Bypass -File scripts\package.ps1

# 快速重打（不编译不压缩）
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -SkipBuild -NoZip

# 发版（便携包 + zip + 安装包）
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -Installer

# 打测试包
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -SkipBuild -NoZip -Version 1.7.2-rc1

# 帮助
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -Help

# 便携包冒烟
$env:SDL_AUDIODRIVER="dummy"; $env:WP_QUIT_AFTER="6"
.\dist\windows-player-1.7.2-portable\player-app.exe "D:\video\x.mp4"; echo $LASTEXITCODE
```

---

## 9. CI 流水线

配置文件：`.workflow/build-and-test.yml`（Gitee Go 格式）。推送与合并请求时触发。

### 9.1 三个阶段

| 阶段 | 做什么 | 关键点 |
|---|---|---|
| `fetch` | 跑 `fetch-deps.ps1 -CacheDir D:\ci-cache` | Qt 开发包 961 MB，缓存命中与否差别是 15 分钟 vs 2 分钟 |
| `gate` | 跑 `ci-check.ps1 -Only check,build,test,smoke`（**必须用 `-Command`，`-File` 不分词**） | 编译 + 单测 + QML 冒烟，这就是本轮 review 建的门禁 |
| `pack` | 跑 `package.ps1 -SkipBuild -NoZip` | 不重复链接，只做产物完整性校验（脚本内 7 项检查） |

`gate` 通过才会进 `pack` —— 编译或单测失败就不会浪费打包时间。

### 9.2 为什么 `third_party/` 必须单独一个阶段

`.gitignore` 排除了整个 `third_party/`（Qt 光开发包就 961 MB，不能入库），
所以 CI runner 上必然是空的。`fetch-deps.ps1` 负责补齐，且做了**幂等**处理：

- 目标目录已存在且非空 → 直接跳过下载（CI 上靠这个命中缓存）
- `-SkipQt` / `-SkipFfmpeg` / `-SkipSdl2` / `-SkipLibass` 可分别跳过
- `WP_DEPS_MIRROR` 环境变量可指向内网镜像（国内访问 qt.io/github 慢时用）
- 缺 7-Zip 时回退到 Win10 自带的 `tar`（bsdtar 支持 .7z）

### 9.3 GUI 冒烟在 CI 上能不能跑

**实测结论：可以。** 以下是验证过程，不是推断。

Qt6 Quick 的 RHI 后端按 D3D11 → D3D12 → Vulkan → OpenGL 顺序回退。
最后那级 OpenGL 在 Qt 官方二进制包里不可用（缺 `opengl32sw.dll`，
即 Qt 的 Mesa llvmpipe 软件实现；该文件不随官方包分发，windeployqt 也不部署）。

于是这里存在一个看似真实的隐患：无 GPU 的 runner 会回退到 OpenGL 然后失败。
用 `QT_QUICK_BACKEND=opengl` 强制走那一级实测：

```
exit=0
[rhi] 首帧 YUV 640x360 -> GPU 直渲路径激活
```

**Qt 在 OpenGL 失败后继续回退到 D3D11 并成功** —— 那行
`Could not create scene graph context for backend 'opengl'` 只是
一次尝试失败的记录，不是终局。D3D11 在无 GPU 时走 WARP
（`d3d11.dll` 由 Windows 系统提供），实测可用。

DLL 依赖实测：`d3d11.dll` / `dxgi.dll` / `d3dcompiler_47.dll` /
`opengl32.dll` 全部由 Windows 系统提供，runner 上必然存在。

**另一个结论：不建议显式 `setGraphicsApi(Direct3D11)` 锁定后端。**
它防的是 Qt 已经处理好的情况，会挡住 Qt 在更合适场景下的自主选择。
（曾写过这个"修复"，实测发现无效后撤回。）

Windows runner 通常没有交互式桌面会话，但 Qt 的 `windows` 平台插件
不依赖 X11 —— 窗口能创建、能渲染。因此 GUI 阶段在 Windows runner
上可以正常执行。

若 runner 环境确实无法创建窗口（例如策略限制），设置：

```yaml
env:
  WP_CI_NO_GUI: '1'
```

GUI 冒烟会被跳过，但**编译与单元测试仍会正常把关** —— 这两阶段是无头的，
不依赖显示器。反过来说，QML 层的问题也就失去了自动拦截，需要人工补一轮。

### 9.4 本地模拟 CI

不需要 CI 环境也能验证整条链路：

```powershell
# 依赖（若 third_party 已就绪会秒退）
powershell -ExecutionPolicy Bypass -File scripts\fetch-deps.ps1 -CacheDir D:\ci-cache

# gate（注意：必须 -Command。 -File 模式不做逗号分词，-Only 会收到单个
#       "check,build,test,smoke" → 走"未知阶段"分支 exit 3，一步都不跑）
powershell -ExecutionPolicy Bypass -Command "& .\scripts\ci-check.ps1 -Only check,build,test,smoke; exit $LASTEXITCODE"

# pack
powershell -ExecutionPolicy Bypass -File scripts\package.ps1 -SkipBuild -NoZip
```

无显示器环境加 `-SkipGui` 或 `$env:WP_CI_NO_GUI = '1'`。

---

## 10. 提交门禁（git pre-commit hook）

### 10.1 装 / 卸

```powershell
powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1            # 装
powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1 -Status    # 查状态
powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1 -Uninstall # 卸
```

装完每次 `git commit` 自动跑 `ci-check.ps1 -Fast`（约 1 分钟），不通过就拦下提交。
单次跳过：`git commit --no-verify`。

### 10.2 为什么用 `core.hooksPath` 而不是直接放 `.git/hooks`

`.git/` 不受版本控制 —— 新克隆或换机器就失效。真正生效的写法是把 hook 放在
仓库内的 `.githooks/`（随代码走），再让 git 指过去：

```powershell
git config core.hooksPath '.githooks'
```

这样每个人 clone 一次就自动拥有同一套门禁，不依赖谁记得手工配。

`install-hooks.ps1` 还会顺手把 `.githooks/pre-commit` 的 CRLF 转成 LF ——
CRLF 会让 sh 在 shebang 后看到 `\r` 而报 `bad interpreter`，
这是 Windows 上装 hook 最常见的坑。

### 10.3 为什么只跑 `-Fast`，不跑完整门禁

pre-commit 必须**快**。完整门禁含打包 + 便携包 GUI 冒烟，要 5 分钟 ——
每次提交都等 5 分钟，坚持不过三天就会开始习惯性 `--no-verify`，门禁也就废了。

所以分工是：

| 时机 | 命令 | 内容 | 耗时 |
|---|---|---|---|
| 每次 commit（自动） | `ci-check.ps1 -Fast` | 体检 + 编译 + 6 个单测 | ~1 min |
| push 前（手动） | `ci-check.ps1` | 上面 + 打包校验 + 便携包冒烟 | ~5 min |

真正危险的那类问题（QML 模块加载失败、附加属性附着失败、退出崩溃）**编译期
和单测都抓不到**，只在完整门禁的冒烟阶段暴露。所以 push 前那次不能省。

### 10.4 hook 的三个设计取舍

- **非交互式终端自动跳过**：IDE 内建 git（VS/Rider/VSCode）与部分 CI 容器
  会把 stdin 关掉，PowerShell 读控制台可能异常或挂住。跳过时会打印原因，
  不静默放行 —— 否则你会以为有门禁其实没有。
- **非 Windows 平台直接放行**：本项目是 MSVC 构建，Linux/macOS 上的
  hook 去跑 PowerShell 只会制造假失败。
- **给出可操作提示**：拦截时不只说"失败"，而是区分"环境没配好"（跑
  `fetch-deps.ps1`）与"代码有问题"（修 or 应急 `--no-verify`，
  但提醒 push 前补跑完整门禁）。
