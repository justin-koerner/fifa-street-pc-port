@echo off
rem Milestone-2 differential test (docs/recompiler.md). Run scripts\recomp-build.cmd first.
rem Usage: scripts\recomp-diff.cmd <path\to\default.xbe> [cases per function] [build dir]
setlocal
if "%~1"=="" (echo usage: recomp-diff.cmd default.xbe [cases] [build dir] & exit /b 2)
set REPO=%~dp0..
set OUT=%~3
if "%OUT%"=="" set OUT=%REPO%\..\workspace\build\recomp\all
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VS=%%i
if not defined VS (echo MSVC with x86 tools not found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
if not exist "%OUT%\diff" mkdir "%OUT%\diff" || exit /b 1
cl /nologo /c /O1 /W3 /D_CRT_SECURE_NO_WARNINGS /I "%REPO%\src\runtime" /I "%OUT%" "%REPO%\tests\recomp_diff.c" /Fo"%OUT%\diff\\" || exit /b 1
cl /nologo /c /O1 /GS- "%REPO%\tests\recomp_diff_host.c" /Fo"%OUT%\diff\\" || exit /b 1
link /nologo /DLL /OUT:"%OUT%\diff\recomp_diff.dll" "%OUT%\diff\recomp_diff.obj" "%OUT%\gen_*.obj" "%OUT%\table.obj" "%OUT%\runtime.obj" "%OUT%\kernel.obj" "%OUT%\d3d.obj" "%OUT%\input.obj" "%OUT%\sound.obj" "%OUT%\gpu.obj" "%OUT%\nv2a.obj" "%OUT%\render_d3d8.obj" xinput.lib user32.lib shell32.lib || exit /b 1
rem the host's own image must cover the XBE range, so it is fixed at 0x10000
link /nologo /BASE:0x10000 /FIXED /DYNAMICBASE:NO /OPT:NOREF /NODEFAULTLIB /ENTRY:start /SUBSYSTEM:CONSOLE /OUT:"%OUT%\diff\recomp_diff.exe" "%OUT%\diff\recomp_diff_host.obj" "%OUT%\diff\recomp_diff.lib" kernel32.lib || exit /b 1
set CASES=%~2
if "%CASES%"=="" set CASES=10
python "%REPO%\tests\recomp_diff_run.py" "%OUT%\diff\recomp_diff.exe" "%~f1" %CASES%
