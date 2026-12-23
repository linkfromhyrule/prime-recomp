@echo off
rem Builds the replay runner with translated code: runner\build_aot.cmd <dir with ppc2c output>
rem Output: runner\build\replay_aot.exe (game code inside: never publish it). Same FP model as build.cmd.
setlocal
if "%~1"=="" (echo usage: build_aot.cmd ^<ppc2c output dir^> & exit /b 2)
set GEN=%~f1
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build\aot mkdir build\aot
cl /nologo /std:c++latest /O2 /EHsc /W4 /wd4102 /fp:precise /permissive- /MP /bigobj /DPRV_AOT /I. /I"%GEN%" ^
   /Fo:build\aot\ /Fe:build\replay_aot.exe replay.cpp interp.cpp rt.cpp "%GEN%\table.cpp" "%GEN%\part_*.cpp" || exit /b 1
echo built build\replay_aot.exe
