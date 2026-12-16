@echo off
rem Milestone-1 check (docs/recompiler.md): recompile hash_djb2 from your default.xbe,
rem build the 32-bit differential test with MSVC and run it against the original code.
rem Then run the offline x87, sound and kernel tests.
rem Usage: scripts\recomp-test.cmd <path\to\default.xbe> [build dir, default ..\workspace\build\recomp]
setlocal
if "%~1"=="" (echo usage: recomp-test.cmd default.xbe [build dir] & exit /b 2)
set REPO=%~dp0..
set OUT=%~2
if "%OUT%"=="" set OUT=%REPO%\..\workspace\build\recomp
if not exist "%OUT%" mkdir "%OUT%" || exit /b 1
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VS=%%i
if not defined VS (echo MSVC with x86 tools not found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
python "%REPO%\tools\recomp.py" "%~1" "%OUT%\gen.c" 229010 || exit /b 1
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /I "%REPO%\src\runtime" "%REPO%\tests\recomp_test.c" "%OUT%\gen.c" /Fo"%OUT%\\" /Fe"%OUT%\recomp_test.exe" || exit /b 1
"%OUT%\recomp_test.exe" "%~1" || exit /b 1
cl /nologo /O1 /W3 /D_CRT_SECURE_NO_WARNINGS /I "%REPO%\src\runtime" "%REPO%\tests\x87_test.c" "%REPO%\src\runtime\runtime.c" /Fo"%OUT%\\" /Fe"%OUT%\x87_test.exe" || exit /b 1
"%OUT%\x87_test.exe" || exit /b 1
cl /nologo /O1 /W3 /D_CRT_SECURE_NO_WARNINGS /I "%REPO%\src\runtime" "%REPO%\tests\sound_test.c" "%REPO%\src\runtime\runtime.c" /Fo"%OUT%\\" /Fe"%OUT%\sound_test.exe" || exit /b 1
"%OUT%\sound_test.exe" || exit /b 1
cl /nologo /O1 /W3 /D_CRT_SECURE_NO_WARNINGS /I "%REPO%\src\runtime" "%REPO%\tests\kernel_test.c" /Fo"%OUT%\\" /Fe"%OUT%\kernel_test.exe" xinput.lib user32.lib || exit /b 1
"%OUT%\kernel_test.exe"
