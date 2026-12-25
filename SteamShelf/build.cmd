@echo off
setlocal
cd /d "%~dp0"
if not defined VSCMD_VER (
  for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%i\VC\Auxiliary\Build\vcvars64.bat"
)
if not exist bin mkdir bin
cl /nologo /utf-8 /W4 /O2 /MT /DUNICODE /D_UNICODE /Fo:bin\ /Fe:bin\EpicBridge.exe EpicBridge.c EpicSteam.c /link /SUBSYSTEM:WINDOWS user32.lib advapi32.lib shell32.lib winhttp.lib || exit /b 1
"%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /codepage:65001 /target:winexe /platform:x64 /optimize+ /win32icon:SteamShelf.ico /r:Microsoft.VisualBasic.dll /r:System.Net.Http.dll /r:System.Web.Extensions.dll /resource:Library.js,Library.js /out:bin\SteamShelf.exe SteamShelf.cs Editor.cs GameMetadata.cs WidgetSync.cs || exit /b 1
if not exist bin\titles.json (
  if exist titles.json (
    copy titles.json bin\titles.json >nul || exit /b 1
  ) else (
    copy titles.example.json bin\titles.json >nul || exit /b 1
  )
)
