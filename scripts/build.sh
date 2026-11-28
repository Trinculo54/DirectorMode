#!/bin/sh
# Builds Director Mode: scripts/build.sh <build dir> [extra cmake args...], e.g.
#   scripts/build.sh build
#   scripts/build.sh build-test -DDIRECTOR_TESTS=ON
# llvm-mingw 20260922 first on PATH for this command only (LLVM_MINGW, or its folder in your home folder), VS's
# Ninja, the platform's toolchain file, TMP and TEMP
# in _scratch\director\tmp. It refuses to build while the real game runs (an azimuth.exe or
# forza_durango_release_final.exe outside J:\FH2_DEV\_scratch, where the harnesses run stand-in copies).
set -e
R=$(cd "$(dirname "$0")/.." && pwd)
if [ -z "$1" ]; then
    echo "usage: scripts/build.sh <build dir> [cmake args...]"
    exit 2
fi
running=$(powershell.exe -NoProfile -Command "Get-Process -Name azimuth,forza_durango_release_final -ErrorAction SilentlyContinue | Where-Object { \$_.Path -and -not \$_.Path.StartsWith('J:\\FH2_DEV\\_scratch', [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { \$_.Path }" | tr -d '\r')
if [ -n "$running" ]; then
    echo "The game is running ($running): not building while it plays."
    exit 3
fi
LLVM_MINGW=${LLVM_MINGW:-$HOME/llvm-mingw-20260922/llvm-mingw-20260922-ucrt-x86_64}
export PATH="$LLVM_MINGW/bin:/c/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja:$PATH"
mkdir -p /j/FH2_DEV/_scratch/director/tmp
export TMP='J:\FH2_DEV\_scratch\director\tmp' TEMP='J:\FH2_DEV\_scratch\director\tmp' TMPDIR=/j/FH2_DEV/_scratch/director/tmp
out=$1
shift
cd "$R"
cmake -G Ninja -S . -B "$out" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$R/cmake/mingw-w64-x86_64.cmake" "$@"
cmake --build "$out"
