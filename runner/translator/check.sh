#!/bin/bash
# Checks the C++ translator against tools/recomp/ppc2ll.py: both translate the front end (vector subset and all),
# MP1, MP2 and MP3, and the RSO modules of each, and every part_NNN.ll must be byte-identical. Run from Git Bash in C:\phr after
# runner\translator\build.cmd:  bash runner/translator/check.sh [--no-python]
# --no-python reuses the Python output in extract/recomp/pyref from an earlier full run (only valid if
# ppc2ll.py / ppc2c.py did not change since).
# Output (game code) goes to extract/recomp/pyref and extract/recomp/cppref: never commit or publish it.
cd "$(dirname "$0")/../.." || exit 1
S=extract/symbols; F=extract/files; P=extract/recomp/pyref; C=extract/recomp/cppref
EXE=./runner/build/ppc2ll.exe
[ "$1" = --no-python ] && NOPY=1
[ -x $EXE ] || { echo "no $EXE: run runner\\translator\\build.cmd first"; exit 1; }
mkdir -p $P $C
SETS="fe fe_all mp1 mp2 mp3 fe_rso mp1_rso mp2_rso mp3_rso"
run() {  # name dol funcs [only]
  only=""; [ -n "$4" ] && only="--only $S/$4"
  if [ "$NOPY" != 1 ]; then
    { python -I tools/recomp/ppc2ll.py --dol $F/$2 --funcs $S/$3 --out $P/$1 $only > $P/$1.log 2> $P/$1.err;
      echo $? > $P/$1.status; } &
  fi
  $EXE --dol $F/$2 --funcs $S/$3 --out $C/$1 $only > $C/$1.log 2> $C/$1.err
  echo $? > $C/$1.status
}
run fe rs5fe_p.dol fe_ghidra_functions.txt vecfuncs_fe.txt
run fe_all rs5fe_p.dol fe_ghidra_functions.txt
run mp1 rs5mp1_p.dol MP1_ghidra_functions.txt
run mp2 rs5mp2_p.dol MP2_ghidra_functions.txt
run mp3 rs5mp3_p.dol MP3_ghidra_functions.txt
# RSO modules (rso.h): their functions only, with ppcscan's starts on both sides (rsolink.py's output must exist)
for g in fe MP1 MP2 MP3; do
  l=$(echo $g | tr A-Z a-z); n=${l}_rso; R=extract/rsolink
  [ -f $R/${g}_rso_layout.txt ] || { echo "no $R/${g}_rso_layout.txt: python -I tools/rsolink.py $F $R"; exit 1; }
  grep '^FUNC' $R/${g}_rso_layout.txt | cut -d' ' -f2 > $C/$n.only
  if [ "$NOPY" != 1 ]; then
    { python -I tools/recomp/ppc2ll.py --dol $F/rs5${l}_p.dol --funcs $S/${g}_functions.txt --rso $F $g $R \
        --only $C/$n.only --out $P/$n > $P/$n.log 2> $P/$n.err; echo $? > $P/$n.status; } &
  fi
  $EXE --dol $F/rs5${l}_p.dol --sel $F/$g/RSO/Production/selfile.sel --no-tail --rso $F/$g/RSO/Production \
    --only $C/$n.only --out $C/$n > $C/$n.log 2> $C/$n.err
  echo $? > $C/$n.status
done
wait
bad=0
for g in $SETS; do
  for side in "python:$P" "c++:$C"; do
    d=${side#*:}
    if [ ! -f $d/$g.status ] || [ ! -s $d/$g.log ]; then
      echo "$g: no ${side%%:*} output (with --no-python, run once without it first)"; bad=1; continue 2
    fi
    if [ "$(cat $d/$g.status)" != 0 ]; then
      echo "$g: ${side%%:*} translator FAILED (exit $(cat $d/$g.status)):"; tail -5 $d/$g.err; bad=1; continue 2
    fi
  done
  if diff -rq $P/$g $C/$g > /dev/null && cmp -s $P/$g.log $C/$g.log; then
    echo "$g: identical ($(ls $C/$g | wc -l) modules; $(tail -1 $C/$g.err))"
  else
    echo "$g: DIFFERENT"; diff -rq $P/$g $C/$g | head -5; diff $P/$g.log $C/$g.log; bad=1
  fi
done
# function discovery (funcs.h): with --no-tail the C++ finder's list must equal ppcscan's <game>_functions.txt
# (address, size, source; ppcscan's names left out). The default mode (with the b-tail pass, what the device uses)
# must give the start counts recorded in notes/2026-12-05-cpp-funcs.md (update them there and here on purpose).
declare -A TAIL=([fe]=22417 [MP1]=17622 [MP2]=19306 [MP3]=23818)
for g in fe MP1 MP2 MP3; do
  l=$(echo $g | tr A-Z a-z); ref=$S/${g}_functions.txt; sel=$F/$g/RSO/Production/selfile.sel
  if [ ! -f $ref ]; then
    echo "$g functions: no $ref (ppcscan's list)"; bad=1
  elif ! $EXE --dol $F/rs5${l}_p.dol --sel $sel --no-tail --list $C/${g}_funcs.txt 2> $C/${g}_funcs.err; then
    echo "$g functions: finder FAILED:"; tail -5 $C/${g}_funcs.err; bad=1
  elif awk '{print $1, $2, $3}' $ref | cmp -s - <(awk '{print $1, $2, $3}' $C/${g}_funcs.txt); then
    echo "$g functions: identical to ppcscan ($(wc -l < $C/${g}_funcs.txt))"
  else
    echo "$g functions: DIFFERENT from ppcscan"; bad=1
  fi
  if ! $EXE --dol $F/rs5${l}_p.dol --sel $sel --list $C/${g}_tail.txt 2> $C/${g}_tail.err; then
    echo "$g functions with b-tail: finder FAILED:"; tail -5 $C/${g}_tail.err; bad=1
  else
    n=$(wc -l < $C/${g}_tail.txt); bt=$(grep -c ' b-tail$' $C/${g}_tail.txt)
    if [ "$n" = "${TAIL[$g]}" ]; then
      echo "$g functions with b-tail: $n as expected ($bt b-tail)"
    else
      echo "$g functions with b-tail: $n, expected ${TAIL[$g]} ($bt b-tail)"; bad=1
    fi
  fi
done
exit $bad
