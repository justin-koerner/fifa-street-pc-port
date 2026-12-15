@echo off
rem One step from your own disc image to a standalone game folder: extract the ISO, translate and build
rem the game code from its default.xbe (embedded into fifastreet.exe), then delete the XBE and the build
rem files. Left: fifastreet.exe (+ .pdb for crash stacks) and the disc's game files. The ISO can go too.
rem Needs Python 3 with capstone and MSVC x86 tools.
rem Usage: scripts\setup.cmd <FIFA Street Xbox ISO> [target dir, default .\fifastreet]
setlocal
if "%~1"=="" (echo usage: setup.cmd game.iso [target dir] & exit /b 2)
set REPO=%~dp0..
set DIR=%~f2
if "%DIR%"=="" set DIR=%CD%\fifastreet
python "%REPO%\tools\xiso.py" extract "%~f1" "%DIR%" || exit /b 1
if not exist "%DIR%\default.xbe" (echo no default.xbe on the disc image & exit /b 1)
rem PC wording for the texts that name the console (ADR 0005)
python "%REPO%\tools\loc.py" pc "%DIR%\data" || exit /b 1
python "%REPO%\tools\pc_assets.py" "%DIR%\data" || exit /b 1
call "%REPO%\scripts\recomp-build.cmd" "%DIR%\default.xbe" "%DIR%\build" || exit /b 1
copy /y "%DIR%\build\fifastreet.exe" "%DIR%" >nul || exit /b 1
copy /y "%DIR%\build\fifastreet.pdb" "%DIR%" >nul || exit /b 1
rmdir /s /q "%DIR%\build" || exit /b 1
del "%DIR%\default.xbe" || exit /b 1
if exist "%DIR%\build" (echo could not remove the build files & exit /b 1)
echo Done: run "%DIR%\fifastreet.exe"
