#define AppName "SPX3"
#define AppVersion "0.9.0"
#define AppPublisher "MeiKinosaki"
#define SourceDir AddBackslash(SourcePath) + "..\\..\\build\\Release"

[Setup]
AppId={{7A5A1E39-9D7A-4D11-A3B7-9D0E2B3A0F31}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher={#AppPublisher}
DefaultDirName={autopf}\SPX3
DefaultGroupName=SPX3
OutputDir=..\..\dist
OutputBaseFilename=SPX3-Setup-Windows-x64
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
ArchitecturesInstallIn64BitMode=x64

[Files]
Source: "{#SourceDir}\spx3.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\SPX3"; Filename: "{app}\spx3.exe"
Name: "{autodesktop}\SPX3"; Filename: "{app}\spx3.exe"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Criar atalho na área de trabalho"; GroupDescription: "Atalhos:"
