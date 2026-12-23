#!/bin/sh
# Step 5.3, Prime 3 (PC test aid; opens a Dolphin window): one capture run. usage: [POKE=...] mp3cap.sh STATE SECONDS NAME
# POKE: a PHR_POKE setting (visor). Writes extract/shaders/mp3/NAME.txt (pipelines), NAME_cpu.txt (material set-up calls,
# 8034ced4) and NAME_gpu.txt (what each call drew).
O=C:/phr/extract/shaders/mp3; n=$3
rm -f $O/$n.txt $O/${n}_cpu.txt $O/${n}_gpu.txt
[ -z "$POKE" ] || export PHR_POKE="$POKE"
LOAD=C:/phr/dolphin/Binary/x64/UserAot/$1.sav SHOTS=${SHOTS:-12} PHR_LISTGEN_GAME=3 PHR_EXCLUDE=8034ced4-8034ced5 PHR_NO_STRIPS=1 \
PHR_CALLLOG="8034ced4,$O/${n}_cpu.txt" PHR_CALLLOG_GPU=$O/${n}_gpu.txt \
PHR_LISTGEN_CAPTURE=$O/$n.txt sh /c/phr/tools/aot/aotrun.sh "" $2 | cut -c1-160
mkdir -p /c/phr/extract/shaders/mp3/shots; for f in /c/phr/dolphin/Binary/x64/UserAot/ScreenShots/R3ME01/*; do cp "$f" /c/phr/extract/shaders/mp3/shots/${n}_$(basename "$f"); done 2>/dev/null
echo "$n: $(cut -c1 $O/$n.txt | sort | uniq -c | tr '\n' ' ') calls $(wc -l < $O/${n}_cpu.txt)"
