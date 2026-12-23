#!/bin/sh
# Step 5.3, Prime 3: the list file from the captures in extract/shaders/mp3 (mp3list.py), the check of each scene against the
# others' list, and the copies for the PC build and the app. Run in Git Bash from C:/phr. Before it, if the materials or the
# logged calls changed: mp3mats.py, mp3gen.py (4 min).
X=extract/shaders/mp3
A="mp3:a mp3:a_v1 mp3:a_v2 mp3:a_v3 thor3:b thor3:b_v1 thor3:b_v2 thor3:b_v3 thor_s01:c thor_s01:c_v1 thor_s01:c_v2 thor_s01:c_v3 thor_mp3_commandvisor:d thor_mp3_hypermode:e thor_mp3_map:f"
P=""; for f in $X/p[0-9]_*.txt; do P="$P +$(basename $f .txt)"; done   # plain captures (mp3cov.sh, renamed pN_STATE)
python -I tools/shaders/mp3list.py $X/over.pkl $X/mp3_listgen.txt $A $P | tail -1
python -I tools/shaders/mp3list.py $X/over.pkl check $A | tail -6
for d in dolphin/Data/Sys dolphin/Binary/x64/Sys dolphin/Source/Android/app/src/main/assets/Sys; do cp $X/mp3_listgen.txt $d/PrimeRecomp/; done
