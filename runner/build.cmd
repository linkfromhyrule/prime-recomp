@echo off
rem Builds the Prime Recomp replay runner with MSVC (VS 2022 Build Tools). Output: runner\build\replay.exe
rem Same FP model as Dolphin's MSVC build (/fp:precise, SSE2, no FMA contraction).
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
cl /nologo /std:c++latest /O2 /EHsc /W4 /fp:precise /permissive- /Fo:build\ /Fe:build\replay.exe replay.cpp interp.cpp rt.cpp || exit /b 1
echo built build\replay.exe
