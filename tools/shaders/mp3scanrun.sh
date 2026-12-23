#!/bin/bash
# Prime 3's scan probe under one setting (PC test aid; opens a Dolphin window): loads STATE, saves N states 1.5 s apart, prints the
# probe's target numbers. usage: OPTS="-v Vulkan -C Graphics.Settings.InternalResolution=3" tools/shaders/mp3scanrun.sh STATE NAME [N]
U=/c/phr/dolphin/Binary/x64/UserAot; X=/c/phr/extract/ram/scan_$2; G=$U/scan_tmp.sav
export PHR_STATUS="C:/phr/dolphin/Binary/x64/UserAot/aot_status.txt" PHR_SAVE="$(cygpath -am $G)"
rm -f $G $G.go; cd /c/phr/dolphin/Binary/x64
./PrimeHack.exe -u "C:\phr\dolphin\Binary\x64\UserAot" -b -C Dolphin.Core.EnablePrimeHack=${PH:-False} $OPTS -s "C:\\phr\\dolphin\\Binary\\x64\\UserAot\\$1.sav" -e "C:\phb\mapdata\R3ME01.wbfs" & P=$!
sleep ${WAIT:-14}
for i in $(seq ${3:-1}); do
  rm -f $G; touch $G.go; for k in $(seq 40); do sleep .25; [ -s $G ] && [ ! -e $G.go ] && break; done; sleep 1
  (cd /c/phr; python -I tools/aot/savram.py $G ${X}_$i && python -I tools/shaders/mp3scan.py C:/phr/extract/ram/scan_$2_$i > ${X}_$i.txt 2>&1)
  grep -E "raw values|current" ${X}_$i.txt
done
kill $P; sleep 2; rm -f $G $G.go
