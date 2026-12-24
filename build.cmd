@echo off
rem Builds plugin\bin\bgreview.exe with the Visual Studio C tools.
setlocal
cd /d "%~dp0"
if not exist build mkdir build
where cl >nul 2>nul && goto compile
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" echo Visual Studio C++ build tools not found.& exit /b 1
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR echo Visual Studio C++ build tools not found.& exit /b 1
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
:compile
if not exist plugin\bin mkdir plugin\bin
cl /nologo /std:c11 /utf-8 /W4 /WX /O2 /MT /Fobuild\ /Feplugin\bin\bgreview.exe ^
  src\main.c src\changes.c src\library.c src\merge.c src\review.c src\json.c src\util.c src\platform_win.c ^
  /link /MANIFEST:EMBED /MANIFESTINPUT:src\bgreview.manifest
