#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Pack ./fosfene as dist/fosfene_<version>_arm64.deb. Run by `make deb`.
set -e
VER="$1"
[ -n "$VER" ] && [ -x fosfene ] || { echo "usage: make deb" >&2; exit 2; }
T="$(mktemp -d)"; P="$T/fosfene"; A="$P/usr/share/APPLaunch"; D="$P/usr/share/doc/fosfene"
install -d "$P/DEBIAN" "$A/bin" "$A/applications" "$A/share/images" "$D"
install -m 755 fosfene "$A/bin/fosfene"
strip "$A/bin/fosfene"
install -m 644 packaging/fosfene_100.png "$A/share/images/fosfene_100.png"
install -m 644 README.md "$D/README.md"
cat > "$D/copyright" <<EOF
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: Fosfene
Source: https://github.com/Santein/fosfene

Files: *
Copyright: 2026 Santein
License: GPL-3.0-only
 On Debian systems the full text is in /usr/share/common-licenses/GPL-3.

Files: font.h
Copyright: 2020 Dimitar Toshkov Zhekov
License: OFL-1.1
$(sed 's/^$/./; s/^/ /' packaging/OFL.txt)
EOF
cat > "$A/applications/fosfene.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Fosfene
Comment=A pocket video synth that follows the music
Exec=/usr/share/APPLaunch/bin/fosfene
Icon=share/images/fosfene_100.png
Terminal=false
Categories=AudioVideo;
StartupNotify=false
EOF
cat > "$P/DEBIAN/control" <<EOF
Package: fosfene
Version: $VER
Architecture: arm64
Maintainer: Santein <57034621+Santein@users.noreply.github.com>
Depends: libc6, alsa-utils
Conflicts: visuals
Replaces: visuals
Provides: visuals
Section: graphics
Priority: optional
Homepage: https://github.com/Santein/fosfene
Description: pocket video synth for the M5Stack CardputerZero
 Ten scenes, ten effects to stack, five palettes and random
 colours, played from the keyboard.
 The picture follows the music heard by the built-in microphone, or a tempo
 tapped on the space bar. Works offline.
EOF
chmod 644 "$D/copyright" "$A/applications/fosfene.desktop"
mkdir -p dist
dpkg-deb --root-owner-group --build "$P" "dist/fosfene_${VER}_arm64.deb"
rm -rf "$T"
