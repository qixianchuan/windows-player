; installer.iss — windows-player 安装包脚本（R13）
; 编译: ISCC.exe scripts\installer.iss
; 特性: 便携内容安装 + 开始菜单/桌面快捷方式 + 温和文件关联
;       （OpenWithProgids 注册到"打开方式"列表，不抢占用户默认选择）

#define AppName "windows-player"
#define AppVersion "1.3.0"
#define AppId "{{8B7E1C42-5D3A-4E8B-9C21-7F0A2E4D6B13}}"
#define DistDir "..\dist\windows-player-1.3.0-portable"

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
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\player-app.exe"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\player-app.exe"; Tasks: desktopicon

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
