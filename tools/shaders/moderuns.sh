#!/bin/sh
# Step 5.3 (PC test aid): material hub calls -> drawn shaders, one run per (save state, visor).
# usage: sh tools/shaders/moderuns.sh SECONDS NAME:STATE:VISOR ...   (VISOR: - none, 0 combat 1 x-ray 2 scan 3 thermal)
# Writes extract/shaders/modes/NAME_{cpu,gpu}.txt and keeps the screenshots in extract/shaders/modes/NAME_shots/.
S=$1; shift
O=/c/phr/extract/shaders/modes; mkdir -p $O
for r in "$@"; do
  name=${r%%:*}; rest=${r#*:}; state=${rest%:*}; visor=${rest##*:}
  rm -rf $O/${name}_*
  poke=""; [ "$visor" != "-" ] && poke="5@804bfcd4*0+1c=$visor"
  PHR_CLEAN_TEV=0 LOAD="C:\\phr\\dolphin\\Binary\\x64\\UserAot\\$state.sav" SHOTS=8 PHR_POKE="$poke" PHR_EXCLUDE=802e6978-802e6979 \
    PHR_CALLLOG="802e6978,C:/phr/extract/shaders/modes/${name}_cpu.txt" PHR_CALLLOG_GPU="C:/phr/extract/shaders/modes/${name}_gpu.txt" \
    sh /c/phr/tools/aot/aotrun.sh "" $S > /dev/null
  cp -r /c/phr/dolphin/Binary/x64/UserAot/ScreenShots/R3ME01 $O/${name}_shots 2>/dev/null
  echo "$name: $(wc -l < $O/${name}_cpu.txt 2>/dev/null) calls, $(wc -l < $O/${name}_gpu.txt 2>/dev/null) pairs"
done
