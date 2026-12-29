; Invoked by build-windows-installer.ps1 after the portable zip is sealed.
[Setup]
AppId=ikari-pl.konCePCja
AppName=konCePCja
AppVersion={#Version}
AppPublisher=ikari-pl
AppPublisherURL=https://koncepcja.link/
DefaultDirName={localappdata}\Programs\konCePCja
PrivilegesRequired=lowest
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\koncepcja.exe
SetupIconFile=..\resources\koncepcja.ico
OutputBaseFilename=koncepcja-windows-{#Arch}-setup
MinVersion=10.0
CloseApplications=no
#if Arch == "ARM64"
ArchitecturesAllowed=arm64
ArchitecturesInstallIn64BitMode=arm64
#elif Arch == "x64"
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#endif

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{userprograms}\konCePCja"; Filename: "{app}\koncepcja.exe"; WorkingDir: "{app}"

[Run]
Filename: "{app}\koncepcja.exe"; Description: "Launch konCePCja"; Flags: postinstall nowait skipifsilent
