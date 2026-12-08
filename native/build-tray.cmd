@echo off
setlocal
cd /d "%~dp0"
if not exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
  echo Visual Studio with Desktop development with C++ and Windows SDK is required.
  exit /b 1
)
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
for /f "delims=" %%i in ('vswhere.exe -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "VS=%%i"
popd
if not defined VS exit /b 1
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
set "OUT=ScreenPeekTray.exe"
if "%~1"=="--verification" set "OUT=ScreenPeekTray-staged.exe"
cl /nologo /O2 /MT /EHsc /std:c++17 /permissive- /W4 /DUNICODE /D_UNICODE ScreenPeekTray.cpp /link /SUBSYSTEM:WINDOWS /OUT:%OUT% shell32.lib user32.lib gdi32.lib dwmapi.lib d3d11.lib windowscodecs.lib ole32.lib advapi32.lib windowsapp.lib
exit /b %ERRORLEVEL%
