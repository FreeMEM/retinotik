#!/bin/sh
# Hace el .deb en salida/ con lo ya construido.
set -e
cd "$(dirname "$0")/.."
v=$(cat VERSION); a=$(dpkg --print-architecture); t=$(mktemp -d); chmod 755 "$t"; mkdir -p salida
empaquetar/instalar.sh "$t"
strip "$t/usr/lib/retinotik/retinotik"
mkdir -p "$t/DEBIAN"
cat > "$t/DEBIAN/control" <<FIN
Package: retinotik
Version: $v
Architecture: $a
Maintainer: FreeMEM <devel@freemem.space>
Homepage: https://github.com/FreeMEM/retinotik
Section: video
Priority: optional
Depends: libc6 (>= 2.41), libsdl3-0, libavformat61, libavcodec61, libavfilter10, libswscale8, libswresample5, libavutil59, libass9, libsqlite3-0, libfreetype6, libfontconfig1, libsystemd0
Installed-Size: $(du -sk "$t/usr" | cut -f1)
Description: Reproductor de vídeo escrito en Pacto
FIN
dpkg-deb --build --root-owner-group "$t" "salida/retinotik_${v}_$a.deb"
