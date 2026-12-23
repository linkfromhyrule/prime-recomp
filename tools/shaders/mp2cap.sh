#!/bin/sh
# Step 5.3, Prime 2 (PC test aid; opens a Dolphin window): one capture run. usage: [BEAM=n] mp2cap.sh STATE VISOR SECONDS NAME
# VISOR: 0 as saved, else 1-3 = the visor index written 5 s in. Writes extract/shaders/mp2/NAME.txt and NAME_{check,gpu,cpu}.txt
O=C:/phr/extract/shaders/mp2; n=$4
rm -f $O/$n.txt $O/${n}_*.txt
[ "$2" = 0 ] || export PHR_POKE="5@804e87dc*0*12ec+34=$2"
[ -z "$BEAM" ] || export PHR_POKE="5@804e87dc*0*12ec+0c=$BEAM"   # 0 power 1 dark 2 light 3 annihilator
LOAD=C:/phr/dolphin/Binary/x64/UserAot/$1.sav SHOTS=${SHOTS:-12} PHR_LISTGEN_GAME=2 PHR_EXCLUDE=802eb4d0-802eb4d1 PHR_NO_STRIPS=1 \
PHR_CALLLOG="802eb4d0,$O/${n}_cpu.txt" PHR_CALLLOG_GPU=$O/${n}_gpu.txt PHR_LISTGEN_CHECK=$O/${n}_check.txt \
PHR_LISTGEN_CAPTURE=$O/$n.txt sh /c/phr/tools/aot/aotrun.sh "" $3 | cut -c1-160
rm -rf /c/phr/extract/shaders/mp2/${n}_shots; cp -r /c/phr/dolphin/Binary/x64/UserAot/ScreenShots/R3ME01 /c/phr/extract/shaders/mp2/${n}_shots 2>/dev/null
echo "$n: $(cut -c1 $O/$n.txt | sort | uniq -c | tr '\n' ' ') calls $(wc -l < $O/${n}_cpu.txt)"
