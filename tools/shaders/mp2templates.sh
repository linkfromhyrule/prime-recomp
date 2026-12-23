#!/bin/sh
# Step 5.3, Prime 2: a template file from mp2cap.sh captures (extract/shaders/mp2/NAME.txt). usage: mp2templates.sh OUT NAME...
cd /c/phr/extract/shaders/mp2 || exit 1
T=/c/phr/tools/shaders; out=$1; shift
caps=""; logs=""; for n in "$@"; do caps="$caps $n.txt"; logs="$logs ${n}_cpu.txt"; done
grep -hE "^[TV] " $caps | sort -u > base_full.txt
python -I $T/trimtemplates.py base_full.txt base_trim.txt
python -I $T/kindkeys.py raw.txt $logs >> base_trim.txt
python -I $T/mergecaptures.py base_trim.txt $out $caps
rm base_full.txt
