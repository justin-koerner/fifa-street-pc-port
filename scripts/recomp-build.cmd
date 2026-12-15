@echo off
rem Milestone-2 build (docs/recompiler.md): translate every function of your default.xbe to C,
rem compile it with MSVC x86 and link it with the runtime and a smoke test.
rem Usage: scripts\recomp-build.cmd <path\to\default.xbe> [build dir, default ..\workspace\build\recomp\all]
setlocal
if "%~1"=="" (echo usage: recomp-build.cmd default.xbe [build dir] & exit /b 2)
set REPO=%~dp0..
set OUT=%~2
if "%OUT%"=="" set OUT=%REPO%\..\workspace\build\recomp\all
if not exist "%OUT%" mkdir "%OUT%" || exit /b 1
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VS=%%i
if not defined VS (echo MSVC with x86 tools not found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
python "%REPO%\tools\recomp.py" "%~1" --all "%OUT%" || exit /b 1
rem C4102 unreferenced label, C4189/C4101 unused locals, C4146 unary minus on unsigned, C4244 conversions
cl /nologo /MP /c /O1 /Oi /W3 /wd4102 /wd4146 /wd4244 /D_CRT_SECURE_NO_WARNINGS /I "%REPO%\src\runtime" /I "%OUT%" "%OUT%\gen_*.c" "%OUT%\table.c" "%REPO%\src\runtime\runtime.c" "%REPO%\src\runtime\kernel.c" "%REPO%\src\runtime\d3d.c" "%REPO%\src\runtime\input.c" "%REPO%\src\runtime\sound.c" "%REPO%\src\runtime\gpu.c" "%REPO%\src\runtime\nv2a.c" "%REPO%\src\runtime\render_d3d8.c" "%REPO%\src\runtime\main.c" "%REPO%\tests\recomp_link.c" /Fo"%OUT%\\" || exit /b 1
link /nologo /OUT:"%OUT%\recomp_link.exe" "%OUT%\gen_*.obj" "%OUT%\table.obj" "%OUT%\runtime.obj" "%OUT%\kernel.obj" "%OUT%\d3d.obj" "%OUT%\input.obj" "%OUT%\sound.obj" "%OUT%\gpu.obj" "%OUT%\nv2a.obj" "%OUT%\render_d3d8.obj" xinput.lib user32.lib "%OUT%\recomp_link.obj" || exit /b 1
rem the game itself, with image.xbe (the user's default.xbe without the translated code bytes, tools/recomp.py)
rem embedded as resource 1 (main.c loads it from there): run it with fifastreet.exe [extracted disc dir] [data dir]
set XBE=%OUT%\image.xbe
> "%OUT%\fifastreet.rc" echo 1 RCDATA "%XBE:\=/%"
rc /nologo /fo "%OUT%\fifastreet.res" "%OUT%\fifastreet.rc" || exit /b 1
link /nologo /OUT:"%OUT%\fifastreet.exe" "%OUT%\fifastreet.res" /DEBUG /STACK:16777216 /LARGEADDRESSAWARE "%OUT%\gen_*.obj" "%OUT%\table.obj" "%OUT%\runtime.obj" "%OUT%\kernel.obj" "%OUT%\d3d.obj" "%OUT%\input.obj" "%OUT%\sound.obj" "%OUT%\gpu.obj" "%OUT%\nv2a.obj" "%OUT%\render_d3d8.obj" xinput.lib user32.lib "%OUT%\main.obj" || exit /b 1
"%OUT%\recomp_link.exe" "%~1"
