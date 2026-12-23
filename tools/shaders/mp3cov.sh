#!/bin/sh
# Step 5.3, Prime 3 (PC test aid; opens a Dolphin window per state): how many of the pipelines each save state draws in 25 s are in
# the list. usage: mp3cov.sh STATE... (from C:/phr). Keeps each capture as extract/shaders/mp3/t_STATE.txt.
X=C:/phr/extract/shaders/mp3; L=${LIST:-C:/phr/dolphin/Data/Sys/PrimeRecomp/mp3_listgen.txt}
for s in "$@"; do
  PHR_LISTGEN_DUMP=$X/keys.txt PHR_LISTGEN_GEN=",$L,$X/cov_$s.txt" PHR_LISTGEN_CAPTURE=$X/t_$s.txt \
  LOAD=C:/phr/dolphin/Binary/x64/UserAot/$s.sav sh tools/aot/aotrun.sh "" 25 >/dev/null 2>&1
  echo "$s $(tail -1 $X/cov_$s.txt)"
done
