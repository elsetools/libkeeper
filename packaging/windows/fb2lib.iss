; Inno Setup 6 script for fb2lib. Normally run by build-windows.ps1:
;   ISCC.exe /DAppVersion=0.1.0 /DSourceDir=<stage\fb2lib> /DOutputDir=<dist> /DToolchain=msvc
;            /DRepoRoot=<repo> packaging\windows\fb2lib.iss

#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef SourceDir
  #error Pass /DSourceDir=<folder with fb2lib.exe and the windeployqt output>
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
AppName=fb2lib
AppVersion={#AppVersion}
AppVerName=fb2lib {#AppVersion}
AppPublisher=fb2lib
DefaultDirName={autopf}\fb2lib
DefaultGroupName=fb2lib
DisableProgramGroupPage=yes
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=fb2lib-{#AppVersion}-setup-{#Toolchain}-x64
SetupIconFile={#RepoRoot}\packaging\icons\fb2lib.ico
UninstallDisplayIcon={app}\fb2lib.exe
LicenseFile={#RepoRoot}\LICENSE
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

; fb2lib keeps its settings (sttings.ini) in the working directory, which must be writable:
; Program Files is not, so the shortcuts start it in %LOCALAPPDATA%\fb2lib.
[Dirs]
Name: "{localappdata}\fb2lib"

[Icons]
Name: "{autoprograms}\fb2lib"; Filename: "{app}\fb2lib.exe"; WorkingDir: "{localappdata}\fb2lib"
Name: "{autodesktop}\fb2lib"; Filename: "{app}\fb2lib.exe"; WorkingDir: "{localappdata}\fb2lib"; Tasks: desktopicon

[Run]
Filename: "{app}\fb2lib.exe"; WorkingDir: "{localappdata}\fb2lib"; Description: "{cm:LaunchProgram,fb2lib}"; Flags: nowait postinstall skipifsilent
