#!/bin/sh
# Builds the CEF that CID uses (CMakeLists.txt CEF_VERSION) with H.264/AAC, which the
# official builds at cef-builds.spotifycdn.com leave out (patent-encumbered codecs).
# Needs ~250 GB free and hours (4-8 h on 16 cores). Run inside the cid-build toolbox:
#   toolbox run -c cid-build sh tools/cef-codecs/build.sh [automate-git.py options]
# Work dir: ~/cef-build. Extra options go to automate-git.py, e.g. --force-build to rebuild.
# After an interrupted sync, run `gclient sync --nohooks --no-history -j 4` and
# `gclient runhooks` in <work dir>/chromium: automate-git.py won't resume a
# --no-history checkout.
# Linux needs gperf; without root, put one on the PATH (dnf download gperf + rpm2cpio)
# in <work dir>/tools/usr/bin. Result:
#   <work dir>/chromium/src/cef/binary_distrib/cef_binary_*_linux64_minimal.tar.bz2
# Then: cmake -DCEF_ARCHIVE=<that file> ...  or  CEF_ARCHIVE=<file> packaging/flatpak/build-flatpak.sh
set -e
work=$HOME/cef-build
branch=8078      # CEF branch of Chromium 156
commit=69a489b   # CEF 156.0.34+g69a489b+chromium-156.0.8078.129
mkdir -p "$work"
cd "$work"
[ -f automate-git.py ] || curl -sSfo automate-git.py \
    "https://raw.githubusercontent.com/chromiumembedded/cef/$branch/tools/automate/automate-git.py"
# googlesource.com answers HTTP 429 to gclient's default parallel fetches.
sed -i 's/"gclient sync %s" %/"gclient sync -j 4 %s" %/' automate-git.py
rm -rf "$work/chromium/_bad_scm"   # leftovers of an interrupted sync
export PATH="$work/tools/usr/bin:$PATH"
export GN_DEFINES="is_official_build=true use_sysroot=true symbol_level=0 proprietary_codecs=true ffmpeg_branding=Chrome chrome_pgo_phase=0"
export CEF_ARCHIVE_FORMAT=tar.bz2
exec python3 automate-git.py \
  --download-dir="$work" --depot-tools-dir="$work/depot_tools" \
  --branch=$branch --checkout=$commit \
  --x64-build --minimal-distrib --minimal-distrib-only \
  --no-debug-build --no-chromium-history --no-distrib-docs \
  --build-target=cefsimple "$@"
