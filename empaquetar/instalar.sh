#!/bin/sh
# instalar.sh [DESTINO]: pone Retinotik ya construido en DESTINO/usr. Sin destino, en /usr/local (pide permisos).
set -e
cd "$(dirname "$0")/.."
[ -x retinotik ] || { echo "falta construirlo: ./construir.sh" >&2; exit 1; }
u="${1:+$1/usr}"; u="${u:-/usr/local}"
install -Dm755 retinotik "$u/lib/retinotik/retinotik"
install -Dm755 empaquetar/retinotik "$u/bin/retinotik"
install -Dm644 empaquetar/retinotik.desktop "$u/share/applications/retinotik.desktop"
install -Dm644 empaquetar/retinotik.svg "$u/share/icons/hicolor/scalable/apps/retinotik.svg"
install -Dm644 README.md "$u/share/doc/retinotik/README.md"
install -Dm644 LICENSE-MIT "$u/share/licenses/retinotik/LICENSE-MIT"
install -Dm644 LICENSE-APACHE "$u/share/licenses/retinotik/LICENSE-APACHE"
