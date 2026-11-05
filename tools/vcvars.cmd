@echo off
set "AVIUTL_VSROOT="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "AVIUTL_VSROOT=%%i"
if not defined AVIUTL_VSROOT exit /b 1
call "%AVIUTL_VSROOT%\VC\Auxiliary\Build\vcvarsall.bat" %1 >nul
exit /b %errorlevel%
