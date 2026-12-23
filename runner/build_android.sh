#!/bin/bash
# Builds runner/ for ARM64 Android with the NDK (Git Bash). Output in runner/build/android/:
#   ir/ir_ops.bc   the instruction semantics the app ships (NDK clang and headers: same layout of Rt as the app)
#   ppc2ll         the translator's command line          } no LLVM needed
#   replay         the replay runner, interpreter only    }
#   test_ops       ir_ops.cpp helpers vs the interpreter  }
#   replay_ir, rso_test   with LLVM-compiled code: only if dl/llvm-android exists (runner/build_llvm_android.sh)
# NDK: $PHR_NDK, default dl/android-sdk's.
set -e
cd "$(dirname "$0")"
NDK=${PHR_NDK:-$(cd .. && pwd -W)/dl/android-sdk/ndk/29.0.14206865}
BIN=$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin
API=${PHR_API:-29}
LLVM=../dl/llvm-android
OUT=build/android
mkdir -p $OUT/ir $OUT/obj $OUT/obj_ir
CXX="$BIN/clang++.exe --target=aarch64-linux-android$API"
# Same FP model as build.cmd (no FMA contraction)
FLAGS="-std=c++23 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -ffp-contract=off -ffunction-sections -fdata-sections"
LINK="-static-libstdc++ -Wl,--gc-sections -Wl,-z,max-page-size=16384 -s"

$CXX $FLAGS -DPRV_IR -fomit-frame-pointer -fno-exceptions -fno-rtti -fno-asynchronous-unwind-tables \
  -fno-function-sections -fno-data-sections -emit-llvm -c ir_ops.cpp -o $OUT/ir/ir_ops.bc

objs() { # dir, flags, files: compiles in parallel, stops on the first failure
  local dir=$1 fl=$2 pids=() p; shift 2
  for f in "$@"; do $CXX $FLAGS $fl -c $f.cpp -o $dir/$(basename $f).o & pids+=($!); done
  for p in "${pids[@]}"; do wait $p; done
}
objs $OUT/obj "" replay interp rt translator/main translator/ppc2ll translator/funcs translator/rso test_ops
o() { local dir=$1; shift; for f in "$@"; do echo $dir/$f.o; done; }
$CXX $LINK $(o $OUT/obj main ppc2ll funcs rso) -o $OUT/ppc2ll
$CXX $LINK $(o $OUT/obj replay interp rt) -o $OUT/replay
$CXX $LINK $(o $OUT/obj test_ops interp rt) -o $OUT/test_ops
echo "built $OUT: ir/ir_ops.bc, ppc2ll, replay, test_ops"

# ir_jit.cpp compiles against LLVM's C headers, the same in the Windows package (dl/llvm) of the same version
INC=$LLVM/include; [ -d $INC ] || INC=../dl/llvm/include
IR="interp rt ir_jit translator/source translator/ppc2ll translator/funcs translator/rso"
objs $OUT/obj_ir "-DPRV_AOT -DPRV_IR -isystem $INC" replay rso_test $IR
if [ ! -d $LLVM/lib ]; then
  echo "no $LLVM: replay_ir and rso_test compiled, not linked"
  exit 0
fi
LIBS=$(ls $LLVM/lib/libLLVM*.a)
for t in replay rso_test; do
  exe=$t; [ $t = replay ] && exe=replay_ir
  $CXX $LINK $(o $OUT/obj_ir $t $(basename -a $IR)) -Wl,--start-group $LIBS -Wl,--end-group -ldl -lm -o $OUT/$exe
done
echo "built $OUT: replay_ir, rso_test"
