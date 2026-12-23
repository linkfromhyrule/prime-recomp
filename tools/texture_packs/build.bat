@echo off
rem Builds texpack.exe into %1 (needs Dolphin's PC build, for its liblzma, minizip-ng and zlib-ng)
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d %~dp0..\..\dolphin
set L=Build\x64\Release
cl /nologo /std:c++latest /EHsc /O2 /W3 /MD %ASAN% /DLZMA_API_STATIC /D_CRT_SECURE_NO_WARNINGS /ISource\Core /IExternals\liblzma\api /IExternals\minizip-ng\minizip-ng /Fo%1\ /Fe%1\texpack.exe %~dp0main.cpp Source\Core\Core\PrimeRecomp\TexturePacks.cpp %L%\liblzma\bin\liblzma.lib %L%\minizip-ng\bin\minizip-ng.lib %L%\zlib-ng\bin\zlib-ng.lib advapi32.lib psapi.lib
