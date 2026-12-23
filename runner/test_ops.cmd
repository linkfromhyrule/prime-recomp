@echo off
rem Builds and runs runner\test_ops.cpp (ir_ops.cpp helpers vs the reference interpreter). Needs LLVM in dl\llvm.
setlocal
set LLVM=%~dp0..\dl\llvm
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build\test mkdir build\test
"%LLVM%\bin\clang-cl.exe" /nologo /std:c++latest /O2 /EHsc /clang:-ffp-contract=off /Fo:build\test\ /Fe:build\test_ops.exe test_ops.cpp rt.cpp interp.cpp || exit /b 1
build\test_ops.exe
