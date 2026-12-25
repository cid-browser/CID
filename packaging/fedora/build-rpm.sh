#!/bin/bash
# Builds the Fedora RPM installer in dist/rpm/RPMS/x86_64/.
# Requires: rpm-build, cmake, ninja, qt6-qtbase-devel, glib2-devel, libX11-devel and wireproxy (for the WireGuard
# VPN: the binary in build/wireproxy, in $WIREPROXY or on the PATH). CMake downloads CEF, or uses
# $CEF_ARCHIVE (CEF with H.264/AAC, from tools/cef-codecs/build.sh).
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
out=$root/dist/rpm
version=$(sed -n 's/^project(CID VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")

cmake -S "$root" -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr ${CEF_ARCHIVE:+"-DCEF_ARCHIVE=$CEF_ARCHIVE"}
cmake --build "$out/build"
rm -rf "$out/stage"
DESTDIR="$out/stage" cmake --install "$out/build"

wireproxy=${WIREPROXY:-}
[ -z "$wireproxy" ] && [ -x "$root/build/wireproxy" ] && wireproxy=$root/build/wireproxy
[ -z "$wireproxy" ] && wireproxy=$(command -v wireproxy || true)
if [ -z "$wireproxy" ]; then
    echo "wireproxy is missing: go install github.com/whyvl/wireproxy/cmd/wireproxy@latest" >&2
    exit 1
fi
install -m 755 "$wireproxy" "$out/stage/usr/bin/wireproxy"

rpmbuild -bb "$root/packaging/fedora/cid.spec" \
    --define "_topdir $out" --define "_stagedir $out/stage" \
    --define "cid_version $version" --define "_build_id_links none"
ls "$out"/RPMS/x86_64/*.rpm
