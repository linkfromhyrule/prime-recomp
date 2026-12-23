@echo off
rem Builds the C++ translator's command line: runner\translator\build.cmd -> runner\build\ppc2ll.exe
rem Plain C++17 (the library, ppc2ll.cpp, also has to build with the Android NDK); MSVC Build Tools 2022.
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist ..\build\xlat mkdir ..\build\xlat
cl /nologo /std:c++17 /O2 /MD /EHsc /W4 /permissive- /Fo:..\build\xlat\ /Fe:..\build\ppc2ll.exe main.cpp ppc2ll.cpp funcs.cpp rso.cpp || exit /b 1
echo built runner\build\ppc2ll.exe
exit /b 0
