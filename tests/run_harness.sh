#!/bin/sh
# Director Mode: runs tests/exe_harness.cpp as azimuth.exe in J:\FH2_DEV\_scratch\director\hrun-<name>\, laid out like
# an install, against the real exe and the preview 3 platform DLL. Owner: spine (SPEC.txt sections 15 (d), 17).
#   tests/run_harness.sh <build dir with -DDIRECTOR_TESTS=ON> [name] [exe] [platform dll]
# The exe is copied, never used in place, and only read. Nothing is written outside J:\FH2_DEV\_scratch\director. It
# refuses to run while the real game runs (an azimuth.exe or forza_durango_release_final.exe outside
# J:\FH2_DEV\_scratch), as scripts/build.sh does.
# DM_HARNESS_ONLINE=1 (0.1.6): online play with the player's "Load when playing online" on for Director Mode (the
# build's FH2MP.dll stand-in in fh2-mods, FH2MP_TOKEN set, platform-online.txt saying so); DM_HARNESS_ONLINE=held: the
# same without the player's choice, so the platform holds Director Mode back. DM_HARNESS_HOOK=R10b: see the harness.
# DM_HARNESS_FOCUS=bad (SPEC 26): one of the depth of field's sites doesn't match (the copy of the exe is changed below).
set -eu
if [ -z "${1:-}" ]; then
    echo "usage: tests/run_harness.sh <build dir> [name] [exe] [platform dll]"
    exit 2
fi
b=$1
name=${2:-run}
exe=${3:-/d/Games/FORZA/FH2/Mount/forza_durango_release_final.exe}
platform=${4:-/j/FH2_DEV/_scratch/hudpreview/build-p3/d3dcompiler_47.dll}
dir=/j/FH2_DEV/_scratch/director/hrun-$name
running=$(powershell.exe -NoProfile -Command "Get-Process -Name azimuth,forza_durango_release_final -ErrorAction SilentlyContinue | Where-Object { \$_.Path -and -not \$_.Path.StartsWith('J:\\FH2_DEV\\_scratch', [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { \$_.Path }" | tr -d '\r')
if [ -n "$running" ]; then
    echo "The game is running ($running): not running the harness while it plays."
    exit 3
fi
for f in "$b/azimuth.exe" "$b/DirectorMode.dll" "$exe" "$platform"; do
    if [ ! -f "$f" ]; then
        echo "missing: $f"
        exit 2
    fi
done
rm -rf "$dir"
mkdir -p "$dir/fh2-mods" "$dir/FH2/Mount/media/Stripped/StringTables"
cp "$b/azimuth.exe" "$dir/azimuth.exe"
cp "$platform" "$dir/d3dcompiler_47.dll"
cp "$b/DirectorMode.dll" "$dir/fh2-mods/"
case "${DM_HARNESS_ONLINE:-}" in
1 | held)
    cp "$b/FH2MP.dll" "$dir/fh2-mods/FH2MP.dll"
    export FH2MP_TOKEN=harness
    if [ "$DM_HARNESS_ONLINE" = 1 ]; then printf 'DirectorMode.dll\t1\n' > "$dir/fh2-mods/platform-online.txt"; fi
    ;;
esac
# The dry run's ini: the trace on, everything else its default (a missing key takes its default).
printf '[DirectorMode]\r\n; 1 writes every change of the free-roam check'"'"'s reads to DirectorMode.log.\r\nTrace=1\r\n' > "$dir/fh2-mods/DirectorMode.ini"
# DM_HARNESS_NOTES=1 (1.0): the session notes on.
if [ "${DM_HARNESS_NOTES:-}" = 1 ]; then printf 'SessionNotes=1\r\n' >> "$dir/fh2-mods/DirectorMode.ini"; fi
cp "$exe" "$dir/FH2/Mount/forza_durango_release_final.exe"
# DM_HARNESS_FOCUS=bad (SPEC 26): one byte of the copy changed where the renderer tests its depth-of-field override flag
# (0x140FA5E55, the file's offset 0xFA5455: AE becomes AF), so row L2 fails in memory and on disk alike: focus and
# aperture are off, and everything else must start as ever.
if [ "${DM_HARNESS_FOCUS:-}" = bad ]; then
    chmod u+w "$dir/FH2/Mount/forza_durango_release_final.exe"
    printf '\257' | dd of="$dir/FH2/Mount/forza_durango_release_final.exe" bs=1 seek=$((0xFA5455)) conv=notrunc 2>/dev/null
fi
mkdir -p /j/FH2_DEV/_scratch/director/tmp
export TMP='J:\FH2_DEV\_scratch\director\tmp' TEMP='J:\FH2_DEV\_scratch\director\tmp'
winexe=$(cygpath -w "$dir/FH2/Mount/forza_durango_release_final.exe")
cd "$dir"
./azimuth.exe "$winexe"
