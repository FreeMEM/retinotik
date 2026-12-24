# Retinotik

**Un reproductor de vídeo escrito en Pacto.**

*[Read it in English](README.md)*

![Retinotik con el corto Sintel](docs/ventana.png)

FFmpeg abre y descifra los ficheros y libass dibuja los subtítulos de texto. Lo demás está escrito en
[Pacto](https://github.com/FreeMEM/pacto), un lenguaje que escribe una IA y revisa una persona: el paso de los cuadros, el reloj,
el HDR en una pantalla normal (con FFmpeg 8 o posterior), el modo noche, los subtítulos de imagen y toda la ventana, que es un lienzo pintado píxel a píxel.

- Subtítulos de texto y de imagen, dentro del vídeo o al lado, y dos a la vez.
- Recuerda por dónde ibas en cada vídeo, con su sonido, sus subtítulos y sus ajustes de imagen.
- Si no eliges, empieza en español cuando el vídeo lo trae.

## Instalar

Baja el paquete de [Releases](https://github.com/FreeMEM/retinotik/releases):

- **Arch, CachyOS, Manjaro:** `sudo pacman -U ./retinotik-*.pkg.tar.zst`
- **Debian 13, Ubuntu 25.04 o posteriores:** `sudo apt install ./retinotik_*.deb`

De momento, solo Linux en x86-64.

## Usarlo

`retinotik CARPETA` lo abre con una carpeta de vídeos y se acuerda de ella. Sin carpeta usa la última o, la primera vez, tu
carpeta de vídeos. Allí escribe un fichero, `videos.db`, y las fotos que hagas.

| Tecla | Qué hace |
| --- | --- |
| Espacio | para y sigue |
| Izquierda, Derecha | 5 segundos; 60 con Mayús |
| Arriba, Abajo | volumen |
| RePág, AvPág | capítulos |
| `a`, `s`, `w` | sonido, subtítulos, otros subtítulos arriba |
| `j` `k`, `g` `h` | ajustan los subtítulos; la imagen con el sonido |
| `+` `-` `0` | velocidad, sin cambiar el tono |
| `b` | repite un trozo |
| `d` | modo noche: voces altas, golpes bajos |
| del `1` al `7` | contraste, brillo y color |
| F1 | todas las teclas |

También obedece a las teclas multimedia del escritorio.

## Construirlo

Hacen falta el compilador de [Pacto](https://github.com/FreeMEM/pacto), `clang` y estas bibliotecas:

```
sudo apt install clang pkg-config libsdl3-dev libavformat-dev libavcodec-dev libavfilter-dev libswscale-dev libswresample-dev libass-dev libsqlite3-dev libfreetype-dev libfontconfig-dev libsystemd-dev   # Debian 13
sudo pacman -S clang pkgconf sdl3 ffmpeg libass sqlite freetype2 fontconfig   # Arch
PACTO=/ruta/de/pacto ./construir.sh
```

El commit exacto de Pacto con el que se construye está en `.github/workflows/release.yml`. `./comprobar.sh` pasa el
comprobador de Pacto por todos los ficheros.

## Licencia

[MIT](LICENSE-MIT) o [Apache 2.0](LICENSE-APACHE), a elegir.

La imagen de arriba es de [Sintel](https://durian.blender.org), © Blender Foundation, CC BY 3.0.
