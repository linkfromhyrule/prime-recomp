@echo off
rem Builds the replay runner with LLVM-compiled translated code: runner\build_ir.cmd
rem   build\ir\ir_ops.bc   instruction semantics (ir_ops.cpp) as LLVM bitcode, compiled by clang
rem   build\replay_ir.exe  replay runner that JIT-compiles tools/recomp/ppc2ll.py output (--ir <dir>)
rem   build\rso_test.exe   translated RSO module code against the interpreter (rso_test.cpp)
rem Not used by the programs here:
rem   build\ir\ir_ops_a64.bc   ARM64, to look at the code the Thor gets (--compile-only --triple aarch64-linux-android)
rem Needs LLVM in dl\llvm (clang + LLVM-C). Same FP model as build.cmd: no FMA contraction.
setlocal
set LLVM=%~dp0..\dl\llvm
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build\ir mkdir build\ir
rem -flto: the object file is bitcode. /MT: plain (not dllimport) C runtime references, which the JIT resolves
rem from the DLLs of the /MD host. /GS-: no stack cookies in the inlined code. /Zl: no default-library directives.
set CLANG="%LLVM%\bin\clang-cl.exe" /nologo /std:c++latest /O2 /MT /GS- /EHsc /Zl /DPRV_IR /clang:-ffp-contract=off -flto /c ir_ops.cpp
%CLANG% /Fo:build\ir\ir_ops.bc || exit /b 1
call :a64 ir_ops_a64 || exit /b 1
cl /nologo /std:c++latest /O2 /MD /EHsc /W4 /wd4102 /fp:precise /permissive- /DPRV_AOT /DPRV_IR /I"%LLVM%\include" ^
   /Fo:build\ir\ /Fe:build\replay_ir.exe replay.cpp interp.cpp rt.cpp ir_jit.cpp translator\source.cpp translator\ppc2ll.cpp translator\funcs.cpp translator\rso.cpp /link "%LLVM%\lib\LLVM-C.lib" psapi.lib || exit /b 1
cl /nologo /std:c++latest /O2 /MD /EHsc /W4 /wd4102 /fp:precise /permissive- /DPRV_AOT /DPRV_IR /I"%LLVM%\include" ^
   /Fo:build\ir\ /Fe:build\rso_test.exe rso_test.cpp interp.cpp rt.cpp ir_jit.cpp translator\source.cpp translator\ppc2ll.cpp translator\funcs.cpp translator\rso.cpp /link "%LLVM%\lib\LLVM-C.lib" psapi.lib || exit /b 1
copy /y "%LLVM%\bin\LLVM-C.dll" build\ >nul
echo built build\replay_ir.exe, build\rso_test.exe
exit /b 0

rem ARM64 bitcode, compiled with MSVC's headers for Windows on ARM; the STL's #pragma detect_mismatch leaves
rem !llvm.linker.options, which an ELF (Android) target rejects, so that line is dropped
:a64
%CLANG% --target=aarch64-pc-windows-msvc %2 /Fo:build\ir\%1_raw.bc || exit /b 1
"%LLVM%\bin\llvm-dis.exe" build\ir\%1_raw.bc -o build\ir\%1.ll || exit /b 1
findstr /v /b /c:"!llvm.linker.options" build\ir\%1.ll > build\ir\%1_clean.ll
"%LLVM%\bin\llvm-as.exe" build\ir\%1_clean.ll -o build\ir\%1.bc || exit /b 1
del build\ir\%1_raw.bc build\ir\%1.ll build\ir\%1_clean.ll
exit /b 0
