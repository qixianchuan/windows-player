; installer.iss — windows-player 安装包脚本（R13）
; 编译: ISCC.exe scripts\installer.iss
;       ⚠ 直接手工编会用到下面的占位值（1.7.x-placeholder），产物不可分发。
;       正式出包请用 scripts\package.ps1（会把这些 #define 替换成真实版本号与绝对路径）。
; 特性: 便携内容安装 + 开始菜单/桌面快捷方式 + 温和文件关联
;       （OpenWithProgids 注册到"打开方式"列表，不抢占用户默认选择）

#define AppName "windows-player"
; R8：版本号与 dist 目录改成显式占位符，由 package.ps1 强制替换。
; 原先是硬编码 "1.7.1"，而 project(VERSION) 已经是 1.7.2 —— package.ps1 的正则覆盖
; 掩盖了它，但 -Manual 打印的命令与手工 ISCC 都会指向不存在的 1.7.1-portable。
; 占位值写成明显非法/不可用的形态，让"忘了替换"立刻暴露而不是静默产出错包。
#define AppVersion "__APP_VERSION__"
#define AppId "{{8B7E1C42-5D3A-4E8B-9C21-7F0A2E4D6B13}}"
#define DistDir "__DIST_DIR__"

[Setup]
AppId={#AppId}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=windows-player learning project
DefaultDirName={autopf}\{#AppName}
PrivilegesRequiredOverridesAllowed=commandline dialog
OutputDir=..\dist
OutputBaseFilename=windows-player-{#AppVersion}-setup
Compression=lzma2
SolidCompression=yes
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\player-app.exe
WizardStyle=modern
ChangesAssociations=yes

[Files]
Source: "{#DistDir}\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Icons]
; R95（O-05）：快捷方式必须带 AppUserModelID，与 main.cpp 的 JumpList::kAppId 一字不差——
; 不带的话运行期 ensureShortcut() 判定"未安装"会再自装一份 → 开始菜单出现两个同名快捷方式，
; 跳列表（任务栏右键）也认不到安装凭证
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\player-app.exe"; AppUserModelID: "Qixianchuan.WindowsPlayer"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\player-app.exe"; AppUserModelID: "Qixianchuan.WindowsPlayer"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加任务:"
Name: "assoc"; Description: "注册到视频文件的打开方式列表 (.mp4 .mkv ...)"; GroupDescription: "附加任务:"

[Registry]
Root: HKCU; Subkey: "Software\Classes\{#AppName}.video"; Flags: uninsdeletekey; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\{#AppName}.video"; ValueType: string; ValueName: ""; ValueData: "windows-player 视频文件"; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\{#AppName}.video\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\player-app.exe,0"; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\{#AppName}.video\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\player-app.exe"" ""%1"""; Tasks: assoc
; 各扩展名挂 OpenWithProgids（温和：不覆盖用户已有默认程序）
Root: HKCU; Subkey: "Software\Classes\.mp4\OpenWithProgids"; ValueType: string; ValueName: "{#AppName}.video"; Flags: uninsdeletevalue; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\.mkv\OpenWithProgids"; ValueType: string; ValueName: "{#AppName}.video"; Flags: uninsdeletevalue; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\.avi\OpenWithProgids"; ValueType: string; ValueName: "{#AppName}.video"; Flags: uninsdeletevalue; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\.mov\OpenWithProgids"; ValueType: string; ValueName: "{#AppName}.video"; Flags: uninsdeletevalue; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\.webm\OpenWithProgids"; ValueType: string; ValueName: "{#AppName}.video"; Flags: uninsdeletevalue; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\.flv\OpenWithProgids"; ValueType: string; ValueName: "{#AppName}.video"; Flags: uninsdeletevalue; Tasks: assoc
Root: HKCU; Subkey: "Software\Classes\.ts\OpenWithProgids"; ValueType: string; ValueName: "{#AppName}.video"; Flags: uninsdeletevalue; Tasks: assoc

[Run]
Filename: "{app}\player-app.exe"; Description: "运行 {#AppName}"; Flags: nowait postinstall skipifsilent
