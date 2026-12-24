#!/bin/sh
# Construye Retinotik en esta carpeta. Pide el compilador de Pacto (https://github.com/FreeMEM/pacto) y clang;
# PACTO dice dónde está el compilador si no está en el PATH.
set -e
cd "$(dirname "$0")"
"${PACTO:-pacto}" build retinotik.pacto -o retinotik
