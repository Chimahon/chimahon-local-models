#!/usr/bin/env bash
# Build AuroraWright/screenai_ocr (C++ reimplementation of Chrome ScreenAI OCR)
# on Linux (GitHub Actions or Google Colab):
#   out/linux/libchromescreenai.so                 (native Linux x86_64)
#   out/windows/chromescreenai.dll                 (Windows x86_64, MinGW cross)
#   out/android/arm64-v8a/libchromescreenai.so     (Android ARM64, optional)
#   out/android/armeabi-v7a/libchromescreenai.so   (Android ARMv7, optional)
#
# Environment knobs:
#   TARGETS="linux windows"   (default: "linux windows arm64 armv7")
#   SKIP_APT=1                (skip apt-get when dependencies are preinstalled)
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive

WORK="${WORK:-${RUNNER_TEMP:-$HOME}/screenai-build}"
TARGETS="${TARGETS:-linux windows arm64 armv7}"
SKIP_APT="${SKIP_APT:-0}"
mkdir -p "$WORK" && cd "$WORK"

has_target() {
  case " $TARGETS " in
    *" $1 "*) return 0 ;;
    *) return 1 ;;
  esac
}

if [ "$SKIP_APT" != "1" ]; then
  echo "=== apt deps (clang, ninja, cmake, mingw) ==="
  sudo apt-get update -qq || true
  sudo apt-get install -y -qq clang ninja-build cmake g++-mingw-w64-x86-64 git curl unzip > /dev/null
fi

TF_VER=2.21.0
TF_DIR="$WORK/tensorflow-$TF_VER"
mkdir -p "$WORK/deps" "$WORK/out"

fetch_zip() { # fetch_zip <url> <dest-zip> <extract-dir>
  local url="$1" zipfile="$2" dest="$3"
  echo "downloading $url"
  curl -fSL --retry 3 --retry-delay 5 -A "chimahon-screenai-build" -o "$zipfile" "$url" || {
    echo "ERROR: download failed for $url" >&2; exit 1; }
  if ! unzip -tq "$zipfile" > /dev/null 2>&1; then
    echo "ERROR: downloaded file is not a valid zip: $url" >&2
    head -c 300 "$zipfile" >&2 || true; echo >&2
    exit 1
  fi
  unzip -q -o "$zipfile" -d "$dest"
  rm -f "$zipfile"
}

echo "=== fetch pinned sources ==="
if [ ! -f "$TF_DIR/tensorflow/lite/delegates/xnnpack/macros.h" ]; then
  rm -rf "$TF_DIR"
  fetch_zip "https://codeload.github.com/tensorflow/tensorflow/zip/refs/tags/v$TF_VER" "$WORK/tf.zip" "$WORK"
fi
# TensorFlow 2.21.0 gates windows_util.{h,cc} behind _MSC_VER while mmap_handle.cc calls GetLastErrorString() under _WIN32.
python3 - <<'PY' "$TF_DIR/tensorflow/lite/delegates/xnnpack"
from pathlib import Path
import sys

d = Path(sys.argv[1])
for name in ("windows_util.h", "windows_util.cc"):
    p = d / name
    txt = p.read_text(encoding="utf-8")
    if "#if defined(_MSC_VER)" in txt:
        p.write_text(txt.replace("#if defined(_MSC_VER)", "#if defined(_WIN32)", 1), encoding="utf-8")
PY

XNNPACK_REV=28d1fc6d908bc4d80920be989177b7eb1a4aebc8
CPUINFO_REV=66ee79c038d70dad9f08705b2c9b3e58f6d8f512
PTHREADPOOL_REV=15a6644ba1c45f1acc16ac1e883efc3e56c6bed2
KLEIDIAI_REV=5147983e14600ce7f8a6583dc04ba07753ac54c4
GEMMLOWP_REV=16e8662c34917be0065110bfcd9cc27d30f52fdf

XNNPACK="$WORK/deps/XNNPACK-$XNNPACK_REV"
CPUINFO="$WORK/deps/cpuinfo-$CPUINFO_REV"
PTHREADPOOL="$WORK/deps/pthreadpool-$PTHREADPOOL_REV"
KLEIDIAI="$WORK/deps/kleidiai-$KLEIDIAI_REV"
GEMMLOWP="$WORK/deps/gemmlowp-$GEMMLOWP_REV"

[ -f "$XNNPACK/CMakeLists.txt" ] || fetch_zip "https://codeload.github.com/google/XNNPACK/zip/$XNNPACK_REV" "$WORK/xnnpack.zip" "$WORK/deps"
# MinGW GCC caps -mpreferred-stack-boundary at 4 on x86_64 Windows ABI (XNNPACK sets =6 under GNU).
python3 - <<'PY' "$XNNPACK/CMakeLists.txt"
from pathlib import Path
import re
import sys

p = Path(sys.argv[1])
txt = p.read_text(encoding="utf-8")
if "AND MINGW" not in txt:
    pat = r'([ \t]*)IF\(CMAKE_C_COMPILER_ID STREQUAL "GNU"\)\r?\n[ \t]*SET_PROPERTY\(SOURCE \$\{ALL_MICROKERNEL_SRCS\} APPEND_STRING PROPERTY COMPILE_FLAGS " -mpreferred-stack-boundary=6 -fomit-frame-pointer -mstackrealign -mincoming-stack-boundary=4"\)'
    rep = (
        r'\1IF(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND MINGW)\n'
        r'\1  SET_PROPERTY(SOURCE ${ALL_MICROKERNEL_SRCS} APPEND_STRING PROPERTY COMPILE_FLAGS " -fomit-frame-pointer -mstackrealign")\n'
        r'\1ELSEIF(CMAKE_C_COMPILER_ID STREQUAL "GNU")\n'
        r'\1  SET_PROPERTY(SOURCE ${ALL_MICROKERNEL_SRCS} APPEND_STRING PROPERTY COMPILE_FLAGS " -mpreferred-stack-boundary=6 -fomit-frame-pointer -mstackrealign -mincoming-stack-boundary=4")'
    )
    txt2, count = re.subn(pat, rep, txt, count=1)
    assert count == 1, f"failed to patch XNNPACK stack boundary (count={count})"
    p.write_text(txt2, encoding="utf-8")
PY
[ -f "$CPUINFO/CMakeLists.txt" ] || fetch_zip "https://codeload.github.com/pytorch/cpuinfo/zip/$CPUINFO_REV" "$WORK/cpuinfo.zip" "$WORK/deps"
# TFLite sets -DNOMINMAX=1, suppressing <windows.h>'s max() macro used by cpuinfo/src/x86/windows/init.c.
python3 - <<'PY' "$CPUINFO/src/x86/windows/init.c"
from pathlib import Path
import sys

p = Path(sys.argv[1])
txt = p.read_text(encoding="utf-8")
if "#ifndef max" not in txt:
    target = "#include <windows.h>"
    assert target in txt, "missing #include <windows.h> in cpuinfo windows init.c"
    p.write_text(txt.replace(target, target + "\n#ifndef max\n#define max(a, b) (((a) > (b)) ? (a) : (b))\n#endif", 1), encoding="utf-8")
PY
[ -f "$PTHREADPOOL/CMakeLists.txt" ] || fetch_zip "https://codeload.github.com/google/pthreadpool/zip/$PTHREADPOOL_REV" "$WORK/pthreadpool.zip" "$WORK/deps"
[ -f "$GEMMLOWP/contrib/CMakeLists.txt" ] || fetch_zip "https://codeload.github.com/google/gemmlowp/zip/$GEMMLOWP_REV" "$WORK/gemmlowp.zip" "$WORK/deps"
# gemmlowp adds MSVC-only slash flags under if(WIN32); guard them with if(MSVC) so MinGW GCC works.
python3 - <<'PY' "$GEMMLOWP/contrib/CMakeLists.txt"
from pathlib import Path
import sys

p = Path(sys.argv[1])
txt = p.read_text(encoding="utf-8")
old = "  add_definitions(/bigobj /nologo /EHsc /GF /MP /Gm- /wd4800 /wd4805 /wd4244)"
new = "  if(MSVC)\n    add_definitions(/bigobj /nologo /EHsc /GF /MP /Gm- /wd4800 /wd4805 /wd4244)\n  endif()"
if old in txt and "if(MSVC)" not in txt:
    p.write_text(txt.replace(old, new, 1), encoding="utf-8")
PY
# MinGW's stdlib/malloc defines alloca(), causing pthreadpool's "#elif !defined(alloca)" to fall back to missing <alloca.h>.
python3 - <<'PY' "$PTHREADPOOL/src/pthreads.c"
from pathlib import Path
import sys

p = Path(sys.argv[1])
txt = p.read_text(encoding="utf-8")
old = "#if defined(_MSC_VER)\n#include <malloc.h>\n#define alloca _alloca"
new = "#if defined(__MINGW32__)\n#include <malloc.h>\n#elif defined(_MSC_VER)\n#include <malloc.h>\n#define alloca _alloca"
if old in txt and "__MINGW32__" not in txt:
    p.write_text(txt.replace(old, new, 1), encoding="utf-8")
PY
if has_target arm64 || has_target armv7; then
  [ -f "$KLEIDIAI/CMakeLists.txt" ] || fetch_zip "https://gitlab.arm.com/kleidi/kleidiai/-/archive/$KLEIDIAI_REV/kleidiai-$KLEIDIAI_REV.zip" "$WORK/kleidiai.zip" "$WORK/deps"
fi

if [ ! -d "$WORK/screenai_ocr/.git" ]; then
  rm -rf "$WORK/screenai_ocr"
  git clone --depth 1 https://github.com/AuroraWright/screenai_ocr "$WORK/screenai_ocr"
fi

# Patch screenai_ocr CMakeLists for GNU ld archive group order and Windows MinGW DLL exports.
python3 - <<'PY' "$WORK/screenai_ocr/cpp"
from pathlib import Path
import sys

cpp = Path(sys.argv[1])
exports_txt = (cpp / "capi/exports.txt").read_text(encoding="utf-8").splitlines()
syms = [line.strip().lstrip("_") for line in exports_txt if line.strip()]
(cpp / "capi/exports.def").write_text("EXPORTS\n" + "".join(f"  {s}\n" for s in syms), encoding="utf-8")

cm_path = cpp / "CMakeLists.txt"
cm = cm_path.read_text(encoding="utf-8")

old_link = "target_link_libraries(tflite_prebuilt INTERFACE ${TFLITE_LIBS})"
new_link = (
    "if(APPLE)\n"
    "  target_link_libraries(tflite_prebuilt INTERFACE ${TFLITE_LIBS})\n"
    "else()\n"
    "  target_link_libraries(tflite_prebuilt INTERFACE \"-Wl,--start-group\" ${TFLITE_LIBS} \"-Wl,--end-group\")\n"
    "endif()"
)
if old_link in cm:
    cm = cm.replace(old_link, new_link, 1)

old_export = (
    "  if(APPLE)\n"
    "    target_link_options(chromescreenai PRIVATE \"-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/capi/exports.txt\")\n"
    "  else()\n"
    "    target_link_options(chromescreenai PRIVATE \"-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/capi/exports.map\")\n"
    "  endif()"
)
new_export = (
    "  if(APPLE)\n"
    "    target_link_options(chromescreenai PRIVATE \"-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/capi/exports.txt\")\n"
    "  elseif(WIN32)\n"
    "    target_sources(chromescreenai PRIVATE \"${CMAKE_CURRENT_SOURCE_DIR}/capi/exports.def\")\n"
    "  else()\n"
    "    target_link_options(chromescreenai PRIVATE \"-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/capi/exports.map\")\n"
    "  endif()"
)
if old_export in cm:
    cm = cm.replace(old_export, new_export, 1)

cm_path.write_text(cm, encoding="utf-8")

# MinGW x86-64 baseline lacks SSE4.1 roundss, so __builtin_roundevenf emits an external call to roundevenf absent from libm.
c_api_path = cpp / "capi/c_api.cc"
c_api = c_api_path.read_text(encoding="utf-8")
shim = (
    "\n#if defined(__MINGW32__)\n"
    "#include <cmath>\n"
    "extern \"C\" float roundevenf(float x) {\n"
    "  if (!(x == x) || std::fabs(x) >= 8388608.0f) return x;\n"
    "  const float magic = std::copysign(8388608.0f, x);\n"
    "  volatile float s = x + magic;\n"
    "  return std::copysign(s - magic, x);\n"
    "}\n"
    "#endif\n"
)
if "extern \"C\" float roundevenf" not in c_api:
    c_api_path.write_text(c_api + shim, encoding="utf-8")
PY

build_tflite() { # build_tflite <build-dir> <extra-cmake-args...>
  local dir="$1"; shift
  local expected_cc="" cxx_flags="-ffp-contract=off" c_flags="-ffp-contract=off" arg=""
  for arg in "$@"; do
    case "$arg" in
      -DCMAKE_C_COMPILER=*) expected_cc="${arg#*=}" ;;
      -DCMAKE_SYSTEM_NAME=Windows)
        c_flags="-ffp-contract=off -DPTHREADPOOL_USE_PTHREADS=1"
        cxx_flags="-ffp-contract=off -DEIGEN_DONT_VECTORIZE -DEIGEN_DONT_ALIGN -Wa,-mbig-obj -DPTHREADPOOL_USE_PTHREADS=1"
        ;;
    esac
  done
  if [ -d "$dir/tensorflow-src" ] || [ -d "$dir/_deps/tensorflow-subbuild" ] ||
     { [ -f "$dir/CMakeCache.txt" ] && {
         ! grep -q "TENSORFLOW_SOURCE_DIR:.*=$TF_DIR$" "$dir/CMakeCache.txt" ||
         { [ -n "$expected_cc" ] && ! grep -Eq "CMAKE_C_COMPILER:(FILEPATH|STRING)=.*${expected_cc##*/}$" "$dir/CMakeCache.txt"; };
       }; }; then
    echo "removing stale cache in $dir"
    rm -rf "$dir"
  fi
  cmake -S "$TF_DIR/tensorflow/lite" -B "$dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="$c_flags" \
    -DCMAKE_CXX_FLAGS="$cxx_flags" \
    -DTENSORFLOW_SOURCE_DIR="$TF_DIR" \
    -DTFLITE_ENABLE_XNNPACK=ON \
    -DFETCHCONTENT_SOURCE_DIR_XNNPACK="$XNNPACK" \
    -DFETCHCONTENT_SOURCE_DIR_CPUINFO="$CPUINFO" \
    -DFETCHCONTENT_SOURCE_DIR_PTHREADPOOL="$PTHREADPOOL" \
    -DFETCHCONTENT_SOURCE_DIR_GEMMLOWP="$GEMMLOWP" \
    -DCPUINFO_SOURCE_DIR="$CPUINFO" \
    -DPTHREADPOOL_SOURCE_DIR="$PTHREADPOOL" "$@"
  cmake --build "$dir" -j"$(nproc)" --target tensorflow-lite
}

FLATC_FLAG=()
if has_target linux || has_target windows || has_target arm64 || has_target armv7; then
  echo "=== build TFLite (Linux clang native + host flatc) ==="
  build_tflite "$WORK/tflite_linux" \
    -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ \
    -DTFLITE_ENABLE_NNAPI=OFF
  cmake --build "$WORK/tflite_linux" -j"$(nproc)" --target flatbuffers-flatc
  if [ -x "$WORK/tflite_linux/flatbuffers-flatc/bin/flatc" ]; then
    FLATC_FLAG=(
      "-DTFLITE_HOST_TOOLS_DIR=$WORK/tflite_linux"
      "-DFLATBUFFERS_FLATC_EXECUTABLE=$WORK/tflite_linux/flatbuffers-flatc/bin/flatc"
    )
  fi
fi

if has_target linux; then
  echo "=== build screenai_ocr: Linux .so ==="
  if [ -f "$WORK/screenai_ocr/build-linux/CMakeCache.txt" ] &&
     ! grep -Eq "CMAKE_CXX_COMPILER:(FILEPATH|STRING)=.*clang\+\+$" "$WORK/screenai_ocr/build-linux/CMakeCache.txt"; then
    rm -rf "$WORK/screenai_ocr/build-linux"
  fi
  cmake -S "$WORK/screenai_ocr/cpp" -B "$WORK/screenai_ocr/build-linux" -G Ninja \
    -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_CXX_FLAGS="-ffp-contract=off -DEIGEN_DONT_VECTORIZE" \
    -DTFLITE_SOURCE_DIR="$TF_DIR" \
    -DTFLITE_BUILD_DIR="$WORK/tflite_linux"
  cmake --build "$WORK/screenai_ocr/build-linux" -j"$(nproc)" --target chromescreenai run_ocr
  mkdir -p "$WORK/out/linux"
  cp "$WORK/screenai_ocr/build-linux/libchromescreenai.so" "$WORK/out/linux/"
  strip --strip-unneeded "$WORK/out/linux/libchromescreenai.so" || true
  cp "$WORK/screenai_ocr/build-linux/run_ocr" "$WORK/out/linux/" || true
fi

if has_target windows; then
  echo "=== build TFLite + screenai_ocr: Windows DLL (MinGW POSIX threads) ==="
  MINGW_CC="$(command -v x86_64-w64-mingw32-gcc-posix || command -v x86_64-w64-mingw32-gcc)"
  MINGW_CXX="$(command -v x86_64-w64-mingw32-g++-posix || command -v x86_64-w64-mingw32-g++)"
  build_tflite "$WORK/tflite_win" \
    -DCMAKE_SYSTEM_NAME=Windows \
    -DCMAKE_SYSTEM_PROCESSOR=AMD64 \
    -DXNNPACK_ENABLE_ASSEMBLY=OFF \
    -DCMAKE_C_COMPILER="$MINGW_CC" \
    -DCMAKE_CXX_COMPILER="$MINGW_CXX" \
    -DTFLITE_ENABLE_NNAPI=OFF \
    -DTFLITE_ENABLE_MMAP=OFF \
    "${FLATC_FLAG[@]}"
  cmake -S "$WORK/screenai_ocr/cpp" -B "$WORK/screenai_ocr/build-win" -G Ninja \
    -DCMAKE_SYSTEM_NAME=Windows \
    -DCMAKE_SYSTEM_PROCESSOR=AMD64 \
    -DCMAKE_C_COMPILER="$MINGW_CC" \
    -DCMAKE_CXX_COMPILER="$MINGW_CXX" \
    -DCMAKE_CXX_FLAGS="-ffp-contract=off -DEIGEN_DONT_VECTORIZE -DEIGEN_DONT_ALIGN -Wa,-mbig-obj -DPTHREADPOOL_USE_PTHREADS=1" \
    -DCMAKE_SHARED_LINKER_FLAGS="-static-libgcc -static-libstdc++ -Wl,-Bstatic -lpthread -Wl,-Bdynamic" \
    -DTFLITE_SOURCE_DIR="$TF_DIR" \
    -DTFLITE_BUILD_DIR="$WORK/tflite_win"
  cmake --build "$WORK/screenai_ocr/build-win" -j"$(nproc)" --target chromescreenai
  mkdir -p "$WORK/out/windows"
  cp "$WORK/screenai_ocr/build-win/libchromescreenai.so" "$WORK/out/windows/chromescreenai.dll"
  x86_64-w64-mingw32-strip --strip-unneeded "$WORK/out/windows/chromescreenai.dll" || true
  rm -rf "$WORK/tflite_win" "$WORK/screenai_ocr/build-win"
fi

if has_target arm64 || has_target armv7; then
  echo "=== Android NDK + TFLite/screenai ==="
  NDK_VER=r27
  [ -d "$WORK/android-ndk-$NDK_VER" ] || fetch_zip "https://dl.google.com/android/repository/android-ndk-$NDK_VER-linux.zip" "$WORK/ndk.zip" "$WORK"
  NDK="$WORK/android-ndk-$NDK_VER"
  TOOLCHAIN="$NDK/build/cmake/android.toolchain.cmake"
  for ABI in arm64-v8a armeabi-v7a; do
    if [ "$ABI" = "arm64-v8a" ] && ! has_target arm64; then continue; fi
    if [ "$ABI" = "armeabi-v7a" ] && ! has_target armv7; then continue; fi
    build_tflite "$WORK/tflite_android_$ABI" \
      -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
      -DANDROID_ABI="$ABI" \
      -DANDROID_PLATFORM=android-26 \
      -DANDROID_STL=c++_static \
      -DKLEIDIAI_SOURCE_DIR="$KLEIDIAI" \
      "${FLATC_FLAG[@]}"
    cmake -S "$WORK/screenai_ocr/cpp" -B "$WORK/screenai_ocr/build-android-$ABI" -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
      -DANDROID_ABI="$ABI" \
      -DANDROID_PLATFORM=android-26 \
      -DANDROID_STL=c++_static \
      -DCMAKE_CXX_FLAGS="-ffp-contract=off -DEIGEN_DONT_VECTORIZE" \
      -DTFLITE_SOURCE_DIR="$TF_DIR" \
      -DTFLITE_BUILD_DIR="$WORK/tflite_android_$ABI"
    cmake --build "$WORK/screenai_ocr/build-android-$ABI" -j"$(nproc)" --target chromescreenai
    mkdir -p "$WORK/out/android/$ABI"
    cp "$WORK/screenai_ocr/build-android-$ABI/libchromescreenai.so" "$WORK/out/android/$ABI/"
    rm -rf "$WORK/tflite_android_$ABI" "$WORK/screenai_ocr/build-android-$ABI"
  done
fi

echo "=== artifacts ==="
find "$WORK/out" -maxdepth 3 -type f -exec ls -lh {} +
