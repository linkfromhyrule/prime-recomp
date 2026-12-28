#!/bin/bash
# Tests the wording of the beam and visor hints on the PC: tools/prompt_text/run.sh [file with the games' texts, see test.cpp]
R=$(cd "$(dirname "$0")/../.." && pwd -W); O=$(mktemp -d); trap 'rm -r "$O"' EXIT; W=$(cd "$O" && pwd -W)
VC=$(ls -d "/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Auxiliary/Build/vcvars64.bat")
printf '@call "%s" >nul\r\n@cl /nologo /std:c++20 /EHsc /W4 /WX /I "%s/dolphin/Source/Core" "%s/tools/prompt_text/test.cpp" "%s/dolphin/Source/Core/Core/PrimeHack/PromptText.cpp" /Fo"%s/" /Fe"%s/test.exe"\r\n' "$(cygpath -w "$VC")" "$R" "$R" "$R" "$W" "$W" > "$O/b.bat"
cmd //c "$(cygpath -w "$O/b.bat")" && "$O/test.exe" "$@"
