[Setup]
AppId={{8D6B4A21-7E2F-4C6B-9E11-5B9F2E1A8D01}
AppName=Surround BT
AppVersion=1.1
AppPublisher=Surround BT
AppPublisherURL=https://github.com/danielmatzenj-png/surround-bt
DefaultDirName={localappdata}\Surround BT
DefaultGroupName=Surround BT
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=..\out
OutputBaseFilename=Surround-BT-Windows-Setup
SetupIconFile=..\build\SurroundBT.ico
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\build\dist\Surround BT\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Surround BT"; Filename: "{app}\Surround BT.exe"
Name: "{autodesktop}\Surround BT"; Filename: "{app}\Surround BT.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Surround BT.exe"; Description: "{cm:LaunchProgram,Surround BT}"; Flags: nowait postinstall skipifsilent
