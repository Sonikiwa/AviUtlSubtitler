@echo off
setlocal
cd /d "%~dp0"
call "%~dp0tools\vcvars.cmd" x64
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /utf-8 /MT /O2 /W4 /I tools\sdk-utf8 tests\native_test.cpp /Fo:dist\native_test.obj /Fe:dist\native_test.exe /link user32.lib gdi32.lib shell32.lib comdlg32.lib
if errorlevel 1 exit /b 1
dist\native_test.exe
exit /b %errorlevel%
