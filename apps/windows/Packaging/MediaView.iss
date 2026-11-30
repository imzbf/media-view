#ifndef AppVersion
  #error AppVersion must be supplied by the build script.
#endif
[Setup]
AppId={{B584AC30-FCEF-48BB-9DBD-CE6EA40D702A}
AppName=MediaView
AppVersion={#AppVersion}
AppPublisher=imzbf
DefaultDirName={localappdata}\Programs\MediaView
DefaultGroupName=MediaView
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19045
OutputDir={#OutputDir}
OutputBaseFilename=MediaView-{#AppVersion}-windows-x64-setup
SetupIconFile=AppIcon.ico
UninstallDisplayIcon={app}\MediaView.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ChangesAssociations=yes
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "chinesesimplified"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; Flags: unchecked

[Files]
Source: "{#PublishDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "legacy-1.0.0-files.txt"; Flags: dontcopy

[Icons]
Name: "{autoprograms}\MediaView"; Filename: "{app}\MediaView.exe"
Name: "{autodesktop}\MediaView"; Filename: "{app}\MediaView.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Classes\MediaView.Media"; ValueType: string; ValueData: "MediaView 媒体文件"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\MediaView.Media\DefaultIcon"; ValueType: string; ValueData: "{app}\MediaView.exe,0"
Root: HKCU; Subkey: "Software\Classes\MediaView.Media\shell\open\command"; ValueType: string; ValueData: """{app}\MediaView.exe"" ""%1"""
Root: HKCU; Subkey: "Software\Classes\Applications\MediaView.exe"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "MediaView"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\Applications\MediaView.exe\shell\open\command"; ValueType: string; ValueData: """{app}\MediaView.exe"" ""%1"""
Root: HKCU; Subkey: "Software\Classes\.jpg\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.jpeg\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.jpe\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.png\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.heic\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.heif\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.gif\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.tif\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.tiff\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.webp\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.dng\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.cr2\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.cr3\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.nef\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.nrw\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.arw\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.sr2\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.srf\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.raf\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.orf\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.rw2\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.rwl\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.pef\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.srw\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.3fr\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.fff\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.iiq\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.raw\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.mp4\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.mov\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.m4v\OpenWithProgids"; ValueType: string; ValueName: "MediaView.Media"; ValueData: ""; Flags: uninsdeletevalue

[Run]
Filename: "{app}\MediaView.exe"; Description: "启动 MediaView"; Flags: nowait postinstall skipifsilent

[Code]
const
  ReparseAttribute = $400;
var
  PreviousInstallRoot: String;

function GetFileAttributesW(Name: String): LongWord;
external 'GetFileAttributesW@kernel32.dll stdcall';

function InitializeSetup(): Boolean;
begin
  Result := True;
  RegQueryStringValue(HKCU64, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{B584AC30-FCEF-48BB-9DBD-CE6EA40D702A}_is1', 'InstallLocation', PreviousInstallRoot);
end;

{ Reject links in both the installation root and the relative path before cleanup. }
function SafeLegacyPath(const Relative: String; var FullPath: String): Boolean;
var
  Root, Current, Component, ParentPath: String;
  Parts: TArrayOfString;
  I: Integer;
  Attributes: LongWord;
begin
  Result := False;
  Root := RemoveBackslashUnlessRoot(ExpandFileName(ExpandConstant('{app}')));
  if (Pos(':', Relative) > 0) or (Copy(Relative, 1, 1) = '\') or (Pos('/', Relative) > 0) then Exit;
  Parts := StringSplit(Relative, ['\'], stAll);
  Current := Root;
  ParentPath := Root;
  while ParentPath <> '' do begin
    Attributes := GetFileAttributesW(ParentPath);
    if (Attributes = $FFFFFFFF) or ((Attributes and ReparseAttribute) <> 0) then Exit;
    Current := ExtractFileDir(ParentPath);
    if Current = ParentPath then Break;
    ParentPath := Current;
  end;
  Current := Root;
  for I := 0 to GetArrayLength(Parts) - 1 do begin
    Component := Parts[I];
    if (Component = '') or (Component = '.') or (Component = '..') then Exit;
    Current := Current + '\' + Component;
    Attributes := GetFileAttributesW(Current);
    if (Attributes <> $FFFFFFFF) and ((Attributes and ReparseAttribute) <> 0) then Exit;
  end;
  FullPath := ExpandFileName(Current);
  Result := CompareText(Copy(FullPath, 1, Length(Root) + 1), Root + '\') = 0;
end;

procedure RemoveEmptyLegacyParents(Path: String);
var Root, Next: String;
begin
  Root := RemoveBackslashUnlessRoot(ExpandFileName(ExpandConstant('{app}')));
  Path := ExtractFileDir(Path);
  while (Length(Path) > Length(Root)) and (CompareText(Copy(Path, 1, Length(Root) + 1), Root + '\') = 0) do begin
    if not RemoveDir(Path) then Exit;
    Next := ExtractFileDir(Path);
    if Next = Path then Exit;
    Path := Next;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Lines, Fields: TArrayOfString;
  I, Removed, Preserved: Integer;
  Name, FullPath, Digest, Root: String;
begin
  if CurStep <> ssPostInstall then Exit;
  Root := RemoveBackslashUnlessRoot(ExpandFileName(ExpandConstant('{app}')));
  if (PreviousInstallRoot = '') or (CompareText(RemoveBackslashUnlessRoot(ExpandFileName(PreviousInstallRoot)), Root) <> 0) then Exit;
  ExtractTemporaryFile('legacy-1.0.0-files.txt');
  if not LoadStringsFromFile(ExpandConstant('{tmp}\legacy-1.0.0-files.txt'), Lines) then Exit;
  Removed := 0; Preserved := 0;
  for I := 0 to GetArrayLength(Lines) - 1 do begin
    Fields := StringSplit(Lines[I], ['|'], stAll);
    if GetArrayLength(Fields) <> 3 then Continue;
    Name := Fields[0];
    { Never remove an entry in the new native payload. }
    if (CompareText(Name, 'MediaView.exe') = 0) or (CompareText(Name, 'package-manifest.json') = 0) or
      (CompareText(Name, 'THIRD-PARTY-NOTICES.txt') = 0) or (CompareText(Name, 'licenses\nlohmann-json.txt') = 0) then Continue;
    if not SafeLegacyPath(Name, FullPath) then begin Preserved := Preserved + 1; Continue; end;
    if not FileExists(FullPath) then Continue;
    try
      Digest := GetSHA256OfFile(FullPath);
      { Only remove unchanged files from the known legacy package. }
      if CompareText(Digest, Fields[2]) = 0 then begin
        if DeleteFile(FullPath) then begin Removed := Removed + 1; RemoveEmptyLegacyParents(FullPath); end
        else Preserved := Preserved + 1;
      end else Preserved := Preserved + 1;
    except
      Preserved := Preserved + 1;
    end;
  end;
  Log(Format('Native migration: removed %d verified legacy files; preserved %d changed, linked, or inaccessible entries.', [Removed, Preserved]));
end;
