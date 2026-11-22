; Inno Setup 6 script for libkeeper. Normally run by build-windows.ps1:
;   ISCC.exe /DAppVersion=0.1.0 /DSourceDir=<stage\libkeeper> /DOutputDir=<dist> /DToolchain=msvc
;            /DRepoRoot=<repo> packaging\windows\libkeeper.iss

#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef SourceDir
  #error Pass /DSourceDir=<folder with libkeeper.exe and the windeployqt output>
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif
#ifndef Toolchain
  #define Toolchain "msvc"
#endif
#ifndef RepoRoot
  #define RepoRoot "..\.."
#endif

[Setup]
AppId={{6F3E2B9C-0A57-4C1D-9E6B-0FB2118B0001}
AppName=LibKeeper
AppVersion={#AppVersion}
AppVerName=LibKeeper {#AppVersion}
AppPublisher=LibKeeper
DefaultDirName={autopf}\libkeeper
DefaultGroupName=LibKeeper
DisableProgramGroupPage=yes
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=libkeeper-{#AppVersion}-setup-{#Toolchain}-x64
SetupIconFile={#RepoRoot}\packaging\icons\libkeeper.ico
UninstallDisplayIcon={app}\libkeeper.exe
LicenseFile={#RepoRoot}\LICENSE
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

; Settings live in the per-user config folder; the shortcuts start the app in %LOCALAPPDATA%\libkeeper
; (writable, unlike Program Files) so relative paths and a portable settings.ini there still work.
[Dirs]
Name: "{localappdata}\libkeeper"

[Icons]
Name: "{autoprograms}\LibKeeper"; Filename: "{app}\libkeeper.exe"; WorkingDir: "{localappdata}\libkeeper"
Name: "{autodesktop}\LibKeeper"; Filename: "{app}\libkeeper.exe"; WorkingDir: "{localappdata}\libkeeper"; Tasks: desktopicon

[Run]
Filename: "{app}\libkeeper.exe"; WorkingDir: "{localappdata}\libkeeper"; Description: "{cm:LaunchProgram,LibKeeper}"; Flags: nowait postinstall skipifsilent
