#!/bin/sh
# Pasa el comprobador de Pacto por todos los ficheros: ni un error ni un aviso.
cd "$(dirname "$0")" || exit 1
mal=0
for f in $(find . -name '*.pacto' -not -path './pacto-lenguaje/*' | sed 's|^\./||' | sort); do
    sale=$("${PACTO:-pacto}" check "$f" 2>&1) || mal=1
    case $sale in *'aviso['*|*'error['*) echo "$sale"; mal=1 ;; esac
done
[ $mal = 0 ] && echo "todo correcto"
exit $mal
