#!/bin/bash
# Builds LLVM 23.1.7 as static ARM64 Android libraries (AArch64 target only) into dl/llvm-android (Git Bash).
# Needs dl/llvm-project-23.1.7.src.tar.xz (179,158,188 bytes; the official release, github.com/llvm/llvm-project,
# tag llvmorg-23.1.7) and dl/llvm, the Windows package of the same version, for its llvm-tblgen.exe.
# SDK (CMake, Ninja, NDK): $PHR_SDK, default dl/android-sdk.
set -e
cd "$(dirname "$0")/../dl"
DL=$(pwd -W)
VER=23.1.7
TAR=llvm-project-$VER.src.tar.xz
SHA=dad1251bcc0b96000c6dc68097b571b7de9794cb77c30c0adbd35d297de6923c
SDK=${PHR_SDK:-$DL/android-sdk}
NDK=$SDK/ndk/29.0.14206865
CM=$SDK/cmake/3.31.6/bin
SRC=llvm-src/llvm-project-$VER.src

if [ ! -f llvm-src/.unpacked ]; then
  [ -f $TAR ] || { echo "missing: $DL/$TAR"; exit 1; }
  echo "$SHA *$TAR" | sha256sum -c
  mkdir -p llvm-src
  # Windows' own tar (it reads .xz). Only what the libraries need: the tests hold symbolic links and long paths.
  /c/Windows/System32/tar.exe -xf $TAR -C llvm-src --exclude "*/llvm/test/*" --exclude "*/llvm/unittests/*" \
    --exclude "*/llvm/docs/*" --exclude "*/llvm/utils/mlgo-utils/*" "llvm-project-$VER.src/llvm" "llvm-project-$VER.src/cmake" \
    "llvm-project-$VER.src/third-party" "llvm-project-$VER.src/libc"
  touch llvm-src/.unpacked
fi

TBLGEN=$DL/llvm/bin/llvm-tblgen.exe
"$CM/cmake.exe" -G Ninja -S $SRC/llvm -B llvm-android-build -DCMAKE_MAKE_PROGRAM="$CM/ninja.exe" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$DL/llvm-android" \
  -DLLVM_TARGETS_TO_BUILD=AArch64 -DLLVM_TARGET_ARCH=AArch64 \
  -DLLVM_HOST_TRIPLE=aarch64-linux-android29 -DLLVM_DEFAULT_TARGET_TRIPLE=aarch64-linux-android29 \
  -DLLVM_TABLEGEN="$TBLGEN" -DLLVM_HEADERS_TABLEGEN="$TBLGEN" -DLLVM_NATIVE_TOOL_DIR="$DL/llvm/bin" \
  -DLLVM_ENABLE_PIC=ON -DLLVM_ENABLE_THREADS=ON -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_ENABLE_RTTI=OFF \
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_LIBEDIT=OFF \
  -DLLVM_ENABLE_CURL=OFF -DLLVM_ENABLE_HTTPLIB=OFF -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_PLUGINS=OFF \
  -DLLVM_BUILD_TOOLS=OFF -DLLVM_INCLUDE_TOOLS=OFF -DLLVM_INCLUDE_UTILS=OFF -DLLVM_INCLUDE_TESTS=OFF \
  -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_DOCS=OFF \
  -DCMAKE_CXX_FLAGS="-ffunction-sections -fdata-sections" -DCMAKE_C_FLAGS="-ffunction-sections -fdata-sections"
"$CM/ninja.exe" -C llvm-android-build install
ls llvm-android/lib/*.a | wc -l
du -sh llvm-android
