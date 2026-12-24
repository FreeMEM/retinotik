# Retinotik

**A video player written in Pacto.**

*[Léelo en español](LEEME.md)*

![Retinotik playing Sintel](docs/ventana.png)

FFmpeg opens and decodes the files and libass draws the text subtitles. The rest is written in
[Pacto](https://github.com/FreeMEM/pacto), a language written by an AI and reviewed by a person: frame pacing, the clock, HDR on
a normal screen (with FFmpeg 8 or later), night mode, image subtitles and the whole window, which is a canvas painted pixel by pixel.

- Text and image subtitles, inside the video or beside it, and two at once.
- It remembers where you left each video, with its sound, its subtitles and its picture settings.
- Without a choice it starts in Spanish when the video has it.

## Install

Download the package from [Releases](https://github.com/FreeMEM/retinotik/releases):

- **Arch, CachyOS, Manjaro:** `sudo pacman -U ./retinotik-*.pkg.tar.zst`
- **Debian 13, Ubuntu 25.04 or later:** `sudo apt install ./retinotik_*.deb`

Only Linux on x86-64 for now.

## Use

`retinotik FOLDER` opens it with a folder of videos and remembers it. Without a folder it uses the last one or, the first time,
your videos folder. It writes one file there, `videos.db`, and the captures you take. The window is in Spanish.

| Key | What it does |
| --- | --- |
| Space | pause |
| Left, Right | 5 seconds; 60 with Shift |
| Up, Down | volume |
| Page Up, Page Down | chapters |
| `a`, `s`, `w` | sound track, subtitles, second subtitles on top |
| `j` `k`, `g` `h` | shift the subtitles; the picture against the sound |
| `+` `-` `0` | speed, without changing the pitch |
| `b` | repeat a section |
| `d` | night mode: louder voices, softer bangs |
| `1` to `7` | contrast, brightness, color |
| F1 | all the keys |

It also answers to the media keys of your desktop.

## Build it

You need the [Pacto](https://github.com/FreeMEM/pacto) compiler, `clang` and these libraries:

```
sudo apt install clang pkg-config libsdl3-dev libavformat-dev libavcodec-dev libavfilter-dev libswscale-dev libswresample-dev libass-dev libsqlite3-dev libfreetype-dev libfontconfig-dev libsystemd-dev   # Debian 13
sudo pacman -S clang pkgconf sdl3 ffmpeg libass sqlite freetype2 fontconfig   # Arch
PACTO=/path/to/pacto ./construir.sh
```

The exact Pacto commit it is built with is in `.github/workflows/release.yml`. `./comprobar.sh` runs the Pacto checker over
every file.

## License

[MIT](LICENSE-MIT) or [Apache 2.0](LICENSE-APACHE), at your option.

The picture above is from [Sintel](https://durian.blender.org), © Blender Foundation, CC BY 3.0.
