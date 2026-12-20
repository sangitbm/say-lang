[Setup]
AppName=Say Programming Language
AppVersion=0.6.0
DefaultDirName={autopf}\Say
DefaultGroupName=Say
OutputBaseFilename=SaySetup-0.6.0
#if FileExists("assets\say.ico")
SetupIconFile=assets\say.ico
UninstallDisplayIcon={app}\say.ico
#endif
Compression=lzma
SolidCompression=yes
ChangesEnvironment=yes

[Files]
Source: "say.exe"; DestDir: "{app}"; Flags: ignoreversion
#if FileExists("assets\say.ico")
Source: "assets\say.ico"; DestDir: "{app}"; Flags: ignoreversion
#endif
Source: "examples\*"; DestDir: "{app}\examples"; Excludes: "say.c"; Flags: recursesubdirs

[Registry]
Root: HKLM; Subkey: "SYSTEM\CurrentControlSet\Control\Session Manager\Environment"; \
    ValueType: expandsz; ValueName: "Path"; ValueData: "{olddata};{app}"; \
    Check: NeedsAddPath('{app}')

[Code]
function NeedsAddPath(Param: string): boolean;
var
  OrigPath: string;
begin
  if not RegQueryStringValue(HKEY_LOCAL_MACHINE,
    'SYSTEM\CurrentControlSet\Control\Session Manager\Environment',
    'Path', OrigPath)
  then begin
    Result := True;
    exit;
  end;
  Result := Pos(';' + Param + ';', ';' + OrigPath + ';') = 0;
end;
