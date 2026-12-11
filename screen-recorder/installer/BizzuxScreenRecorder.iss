; Inno Setup script for Bizzux Screen Recorder (alpha). Build with: ISCC.exe BizzuxScreenRecorder.iss
#define AppName "Bizzux Screen Recorder"
#define AppVersion "0.2.0"
#define AppExe "BizzuxScreenRecorder.exe"

[Setup]
AppId={{6E1F6B7C-3A44-4C58-9B63-5D2C0E1B7A91}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion} (alpha)
AppPublisher=Bizzux
DefaultDirName={autopf}\Bizzux Screen Recorder
DefaultGroupName=Bizzux
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.18362
OutputDir=..\dist
OutputBaseFilename=BizzuxScreenRecorder-Setup-{#AppVersion}
SetupIconFile=..\resources\icon.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
AppMutex=Local\Bizzux.ScreenRecorder.SingleInstance
CloseApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Shortcuts:"

[Files]
Source: "..\dist\BizzuxScreenRecorder\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "THIRD-PARTY-NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Bizzux Screen Recorder"; Filename: "{app}\{#AppExe}"
Name: "{autodesktop}\Bizzux Screen Recorder"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExe}"; Description: "Start Bizzux Screen Recorder"; Flags: nowait postinstall skipifsilent
