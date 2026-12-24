# Retinotik — contexto del proyecto

Reproductor de vídeo escrito en Pacto (github.com/FreeMEM/pacto) sobre SDL3, FFmpeg y libass. Nació dentro del repositorio de Pacto.

## Reglas

- En español: código, comentarios, mensajes y commits. Lo que hace un fichero se cuenta en su cabecera, y cada función pública lleva `///`.
- Los ficheros que se abren no son de fiar: todo índice se comprueba, y un formato nuevo se prueba con copias estropeadas y `PACTO_CLANG=-fsanitize=address`.
- `./comprobar.sh` y `./construir.sh` tienen que pasar sin un aviso. `PACTO` dice dónde está el compilador; el commit de Pacto que se usa está en los dos ficheros de `.github/workflows/`.
- Para probar sin ventana ni sonido: `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy`.
- Un paquete nuevo: cambiar `VERSION` y subir la etiqueta `vX.Y.Z`; lo hace `release.yml`. Los guiones de los paquetes están en `empaquetar/`.
- `bibliotecas/`, `comun/`, `ventana/lienzo.pacto` y `ventana/estilo.pacto` están repetidos en Chipnotik y en Retinotik (github.com/FreeMEM): un arreglo en uno se lleva al otro.

## Qué hay

- `retinotik.pacto`: FFmpeg y libass (`bibliotecas/video.pacto`); el paso de los cuadros y el reloj, en `video/cine.pacto`; la ventana, en `ventana/sala.pacto`. Subtítulos de texto y de imagen (`letras.pacto`, `vobsub.pacto`), también a mitad de un salto; HDR a pantalla normal con una tabla y `par for`; recuerda por vídeo la forma, el sonido, los subtítulos y su retraso. Sin nada elegido, sonido y subtítulos en español si los hay. Con `w`, unos segundos subtítulos arriba, solo de texto. Modo noche con `d` (`video/noche.pacto`): sube lo flojo y baja lo fuerte. Contraste, brillo y color con las teclas del 1 al 6 (`video/tono.pacto`), recordados por vídeo. F1 enseña las teclas. La lista enseña arriba los tres últimos que se dejaron a medias; al acabar un vídeo sigue el siguiente de su carpeta.
- La lista busca sin mirar tildes ni mayúsculas y ordena los números por lo que valen: `comun/llano.pacto`.
- Se deja mandar desde el escritorio (teclas multimedia, auriculares, barra) por MPRIS: `bibliotecas/mando.pacto`, con sd-bus; `obedece` y `pieza` en `ventana/sala.pacto`. Se prueba con `playerctl` en un D-Bus aparte.
- `pruebas/`: `sala.pacto` maneja el reproductor sin persona delante, con una orden por línea, y guarda fotos. `compas.pacto` y `rotulos.pacto` prueban el paso de los cuadros y los subtítulos; `noche.pacto`, el modo noche.
