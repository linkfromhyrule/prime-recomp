#!/bin/bash
# Tests the app's save import and user data backups on the PC: tools/save_import/run.sh [real save.bin, data.bin or .zip files: prints the save's MD5]
R=$(cd "$(dirname "$0")/../.." && pwd -W); J="${JAVA_HOME:-/c/Program Files/Microsoft/jdk-17.0.21.102-hotspot}/bin"
O=$(mktemp -d); trap 'rm -r "$O"' EXIT
"$J/javac" -encoding UTF-8 -d "$(cd "$O" && pwd -W)" "$R/dolphin/Source/Android/app/src/main/java/org/dolphinemu/dolphinemu/utils/"{PrimeSave,UserDataBackup}.java "$R/tools/save_import/"*.java &&
  "$J/java" -cp "$(cd "$O" && pwd -W)" PrimeSaveTest "$@"
