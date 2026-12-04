; ============================================================================
; KPT 应用程序安装脚本 (Inno Setup 6)
; 项目: KPT - Qt6 C++ 桌面客户端
; 基于 Qt 6 + MSVC, 使用 Widgets/Network/SVG/SQL 模块
; ============================================================================

#define MyAppName "KPT"
#define MyAppVersion "1.0.0"
#define MyAppPublisher "KPT"
#define MyAppURL "https://www.kpt.com/"
#define MyAppExeName "KPT.exe"

[Setup]
; 安装程序基础信息
AppId={{A1B2C3D4-E5F6-7890-ABCD-EF1234567890}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}

; 默认安装目录 (Program Files)
DefaultDirName={autopf}\{#MyAppName}

; "在开始菜单中创建文件夹" 默认勾选
DefaultGroupName={#MyAppName}

; 允许用户修改安装目录
DisableDirPage=no

; 安装器输出目录和文件名
OutputDir=.\installer_output
OutputBaseFilename=KPT_Setup_v{#MyAppVersion}

; 安装器外观
SetupIconFile=.\Resources\icons\ico.ico
; 注意: 不要用 lzma2/ultra64 —— 64MB 字典 + 整体固实压缩峰值内存约 650MB,
; 32 位 ISCC 在内存紧张时会报 "Out of memory"。lzma2/max 峰值约 115MB,
; 安装包只大约 1.5%。若目标机内存仍吃紧, 可再降为 lzma2/normal 或 no。
Compression=lzma2/max
SolidCompression=yes
; 内存不足时的官方建议: 让 LZMA 在独立(64 位)进程中压缩, 避免 32 位地址空间限制
LZMAUseSeparateProcess=yes
WizardStyle=modern

; 权限: 以管理员权限运行安装 (推荐, 因为默认装到 Program Files)
PrivilegesRequired=admin

; 架构
ArchitecturesInstallIn64BitMode=x64compatible
ArchitecturesAllowed=x64compatible

; 卸载信息
UninstallDisplayName={#MyAppName}
UninstallDisplayIcon={app}\ico.ico

; 互斥体检查 — 安装/卸载时自动检测程序是否运行
AppMutex=KPT_AppMutex

; ========================================================================
; 安装程序界面语言 (简体中文)
; ========================================================================
[Languages]
Name: "chinesesimplified"; MessagesFile: "ChineseSimplified.isl"


[Tasks]
Name: "desktopicon";     Description: "{cm:CreateDesktopIcon}";     GroupDescription: "{cm:AdditionalIcons}"; Flags: checkedonce
Name: "quicklaunchicon"; Description: "{cm:CreateQuickLaunchIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
; ========================================================================
; 主可执行文件
; ========================================================================
Source: "release\{#MyAppExeName}"; DestDir: "{app}"; Flags: ignoreversion

; 软件图标 (用于卸载面板显示)
Source: "Resources\icons\ico.ico"; DestDir: "{app}"; Flags: ignoreversion

; ========================================================================
; Qt6 运行时 DLL
; ========================================================================
Source: "release\Qt6Core.dll";      DestDir: "{app}"; Flags: ignoreversion
Source: "release\Qt6Gui.dll";       DestDir: "{app}"; Flags: ignoreversion
Source: "release\Qt6Widgets.dll";   DestDir: "{app}"; Flags: ignoreversion
Source: "release\Qt6Network.dll";   DestDir: "{app}"; Flags: ignoreversion
Source: "release\Qt6Sql.dll";       DestDir: "{app}"; Flags: ignoreversion
Source: "release\Qt6Svg.dll";       DestDir: "{app}"; Flags: ignoreversion
Source: "release\Qt6SerialPort.dll"; DestDir: "{app}"; Flags: ignoreversion

; ========================================================================
; 图形依赖 (ANGLE / OpenGL 软件渲染)
; ========================================================================
Source: "release\D3Dcompiler_47.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "release\opengl32sw.dll";      DestDir: "{app}"; Flags: ignoreversion

; ========================================================================
; Qt 平台插件 (必需 - qwindows.dll)
; ========================================================================
Source: "release\platforms\qwindows.dll"; DestDir: "{app}\platforms"; Flags: ignoreversion

; ========================================================================
; Qt 样式插件
; ========================================================================
Source: "release\styles\qmodernwindowsstyle.dll"; DestDir: "{app}\styles"; Flags: ignoreversion

; ========================================================================
; 图片格式插件
; ========================================================================
Source: "release\imageformats\qgif.dll";  DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qicns.dll"; DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qico.dll";  DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qjpeg.dll"; DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qsvg.dll";  DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qtga.dll";  DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qtiff.dll"; DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qwbmp.dll"; DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "release\imageformats\qwebp.dll"; DestDir: "{app}\imageformats"; Flags: ignoreversion

; ========================================================================
; 图标引擎插件 (SVG 图标支持)
; ========================================================================
Source: "release\iconengines\qsvgicon.dll"; DestDir: "{app}\iconengines"; Flags: ignoreversion

; ========================================================================
; SQL 数据库驱动 (SQLite + 其他)
; ========================================================================
Source: "release\sqldrivers\qsqlite.dll";  DestDir: "{app}\sqldrivers"; Flags: ignoreversion
Source: "release\sqldrivers\qsqlodbc.dll";  DestDir: "{app}\sqldrivers"; Flags: ignoreversion
Source: "release\sqldrivers\qsqlpsql.dll";  DestDir: "{app}\sqldrivers"; Flags: ignoreversion
Source: "release\sqldrivers\qsqlibase.dll"; DestDir: "{app}\sqldrivers"; Flags: ignoreversion
Source: "release\sqldrivers\qsqlmimer.dll"; DestDir: "{app}\sqldrivers"; Flags: ignoreversion
Source: "release\sqldrivers\qsqloci.dll";   DestDir: "{app}\sqldrivers"; Flags: ignoreversion

; ========================================================================
; 网络信息插件
; ========================================================================
Source: "release\networkinformation\qnetworklistmanager.dll"; DestDir: "{app}\networkinformation"; Flags: ignoreversion

; ========================================================================
; TLS 插件 (HTTPS 支持)
; ========================================================================
Source: "release\tls\qcertonlybackend.dll";  DestDir: "{app}\tls"; Flags: ignoreversion
Source: "release\tls\qschannelbackend.dll";   DestDir: "{app}\tls"; Flags: ignoreversion

; ========================================================================
; 通用插件 (触摸输入)
; ========================================================================
Source: "release\generic\qtuiotouchplugin.dll"; DestDir: "{app}\generic"; Flags: ignoreversion

; ========================================================================
; Qt 翻译文件
; ========================================================================
Source: "release\translations\qt_zh_CN.qm"; DestDir: "{app}\translations"; Flags: ignoreversion
Source: "release\translations\qt_en.qm";    DestDir: "{app}\translations"; Flags: ignoreversion

; ========================================================================
; 运行时数据
; ========================================================================
Source: "release\qlite\kst_login.db"; DestDir: "{app}\qlite"; Flags: ignoreversion onlyifdoesntexist

; ========================================================================
; VC++ 运行时 (MSVC 2022 / v143, 与项目 /MD 动态链接匹配)
; 直接随包分发运行时 DLL, 免去在目标机单独安装 VC_redist
; ========================================================================
Source: "release\vcruntime140.dll";           DestDir: "{app}"; Flags: ignoreversion
Source: "release\vcruntime140_1.dll";         DestDir: "{app}"; Flags: ignoreversion
Source: "release\vcruntime140_threads.dll";   DestDir: "{app}"; Flags: ignoreversion
Source: "release\msvcp140.dll";               DestDir: "{app}"; Flags: ignoreversion
Source: "release\msvcp140_1.dll";             DestDir: "{app}"; Flags: ignoreversion
Source: "release\msvcp140_2.dll";             DestDir: "{app}"; Flags: ignoreversion
Source: "release\msvcp140_atomic_wait.dll";   DestDir: "{app}"; Flags: ignoreversion
Source: "release\msvcp140_codecvt_ids.dll";   DestDir: "{app}"; Flags: ignoreversion
Source: "release\concrt140.dll";              DestDir: "{app}"; Flags: ignoreversion
Source: "release\vccorlib140.dll";            DestDir: "{app}"; Flags: ignoreversion

[Icons]
; 开始菜单快捷方式
Name: "{group}\{#MyAppName}";            Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"

; 桌面快捷方式
Name: "{autodesktop}\{#MyAppName}";      Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

; 快速启动栏
Name: "{userappdata}\Microsoft\Internet Explorer\Quick Launch\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: quicklaunchicon

[Run]
; 安装完成后可选启动程序
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

; VC++ 运行时静默安装 (如需要请取消下面这行的注释)
; Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/quiet /norestart"; StatusMsg: "正在安装 VC++ 运行时..."; Flags: waituntilterminated

