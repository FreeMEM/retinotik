// Ventana, teclado, ratón y sonido de SDL3 para bibliotecas/sdl.pacto. Las estructuras y las uniones de SDL no cruzan a
// Pacto: aquí se aplanan. Una ventana lleva dentro lo que depende de ella, así que se cierra todo en su orden.
#include <SDL3/SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct PactoVentana {
    SDL_Window *w;
    SDL_Renderer *r;
    SDL_Texture *lienzo;
    int an, al;
    char *soltado;
    bool eligiendo;
} PactoVentana;

void pacto_sdl_cierra(PactoVentana *v) {
    if (!v) return;
    if (v->lienzo) SDL_DestroyTexture(v->lienzo);
    if (v->r) SDL_DestroyRenderer(v->r);
    if (v->w) SDL_DestroyWindow(v->w);
    SDL_free(v->soltado);
    free(v);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

PactoVentana *pacto_sdl_abre(const uint8_t *titulo, int32_t an, int32_t al) {
    // El salvapantallas no se para solo por tener una ventana: quien lo necesite, que llame a pacto_sdl_en_vela.
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return NULL;
    PactoVentana *v = calloc(1, sizeof *v);
    if (!v) { SDL_QuitSubSystem(SDL_INIT_VIDEO); return NULL; }
    v->w = SDL_CreateWindow((const char *)titulo, an, al, SDL_WINDOW_RESIZABLE);
    // En X11 nadie avisa de que la ventana está en otro escritorio, y enseñar un cuadro esperando a la pantalla puede tardar
    // entonces un segundo entero: el sonido se quedaría sin nada. Allí se copian los píxeles y no se espera.
    const char *sistema = SDL_GetCurrentVideoDriver();
    if (v->w && sistema && !strcmp(sistema, "x11")) {
        SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
        v->r = SDL_CreateRenderer(v->w, SDL_SOFTWARE_RENDERER);
    }
    if (v->w && !v->r) {
        v->r = SDL_CreateRenderer(v->w, NULL);
        if (v->r) SDL_SetRenderVSync(v->r, 1);
    }
    if (!v->r) { pacto_sdl_cierra(v); return NULL; }
    return v;
}

void pacto_sdl_tamano(PactoVentana *v, int32_t *t) {
    int a = 0, b = 0;
    SDL_GetRenderOutputSize(v->r, &a, &b);
    t[0] = a; t[1] = b;
}

bool pacto_sdl_titulo(PactoVentana *v, const uint8_t *t) { return SDL_SetWindowTitle(v->w, (const char *)t); }

bool pacto_sdl_completa(PactoVentana *v, bool si) { return SDL_SetWindowFullscreen(v->w, si); }

// ¿Hay algo de la ventana a la vista? Minimizada, tapada entera o en otro escritorio, no.
bool pacto_sdl_se_ve(PactoVentana *v) {
    return !(SDL_GetWindowFlags(v->w) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED));
}

// Con `si`, ni salvapantallas ni apagar la pantalla.
bool pacto_sdl_en_vela(PactoVentana *v, bool si) {
    (void)v;
    return si ? SDL_DisableScreenSaver() : SDL_EnableScreenSaver();
}

// Sube los píxeles (0xAARRGGBB) y los enseña. Falso si no hay an * al.
bool pacto_sdl_ensena(PactoVentana *v, const uint32_t *px, uint64_t n, int32_t an, int32_t al) {
    if (an <= 0 || al <= 0 || n < (uint64_t)an * (uint64_t)al) return false;
    if (!v->lienzo || v->an != an || v->al != al) {
        if (v->lienzo) SDL_DestroyTexture(v->lienzo);
        v->lienzo = SDL_CreateTexture(v->r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, an, al);
        if (!v->lienzo) return false;
        SDL_SetTextureBlendMode(v->lienzo, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(v->lienzo, SDL_SCALEMODE_NEAREST);
        v->an = an; v->al = al;
    }
    return SDL_UpdateTexture(v->lienzo, NULL, px, an * 4) && SDL_RenderClear(v->r) &&
           SDL_RenderTexture(v->r, v->lienzo, NULL, NULL) && SDL_RenderPresent(v->r);
}

// El siguiente evento: 0 ninguno, 1 cerrar, 2 tecla (código, mods, repetida), 3 botón (x, y, cuál, 1 si baja, veces),
// 4 ratón (x, y), 5 rueda (x, y, pasos), 6 tamaño, 7 fichero soltado (ver pacto_sdl_soltado), 8 otro, 9 carpeta elegida
// (también en pacto_sdl_soltado), 10 no hay con qué elegirla.
// Espera como mucho `ms`.
static Uint32 de_carpeta(void) {
    static Uint32 n;
    if (!n) n = SDL_RegisterEvents(1);
    return n;
}

int32_t pacto_sdl_evento(PactoVentana *v, int32_t ms, int32_t *d) {
    SDL_Event e;
    if (!(ms > 0 ? SDL_WaitEventTimeout(&e, ms) : SDL_PollEvent(&e))) return 0;
    if (e.type >= SDL_EVENT_USER && e.type == de_carpeta()) {
        SDL_free(v->soltado);
        v->soltado = e.user.data1;
        v->eligiendo = false;
        return e.user.code;
    }
    SDL_ConvertEventToRenderCoordinates(v->r, &e);
    switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        return 1;
    case SDL_EVENT_KEY_DOWN:
        d[0] = (int32_t)e.key.key; d[1] = e.key.mod; d[2] = e.key.repeat;
        return 2;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        d[0] = (int32_t)e.button.x; d[1] = (int32_t)e.button.y; d[2] = e.button.button; d[3] = e.button.down; d[4] = e.button.clicks;
        return 3;
    case SDL_EVENT_MOUSE_MOTION:
        d[0] = (int32_t)e.motion.x; d[1] = (int32_t)e.motion.y;
        return 4;
    case SDL_EVENT_MOUSE_WHEEL:
        d[0] = (int32_t)e.wheel.mouse_x; d[1] = (int32_t)e.wheel.mouse_y;
#if SDL_VERSION_ATLEAST(3, 2, 12)
        d[2] = e.wheel.integer_y;
#else
        {
            // Los paneles táctiles mandan trozos de vuelta: se juntan hasta tener una entera.
            static float resto;
            resto += e.wheel.y;
            d[2] = (int32_t)resto;
            resto -= (float)d[2];
        }
#endif
        return 5;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        return 6;
    case SDL_EVENT_DROP_FILE:
        SDL_free(v->soltado);
        v->soltado = SDL_strdup(e.drop.data ? e.drop.data : "");
        return 7;
    default:
        return 8;
    }
}

const char *pacto_sdl_soltado(PactoVentana *v) { return v->soltado; }

// SDL llama aquí cuando la persona acaba, quizá desde otro hilo: se deja como un evento más.
static void SDLCALL elegida(void *nada, const char *const *l, int filtro) {
    (void)nada; (void)filtro;
    SDL_Event e = { 0 };
    e.type = de_carpeta();
    e.user.code = !l ? 10 : l[0] ? 9 : 8;
    e.user.data1 = SDL_strdup(l && l[0] ? l[0] : "");
    if (!SDL_PushEvent(&e)) SDL_free(e.user.data1);
}

// Abre el diálogo de elegir una carpeta. No espera: lo elegido llega como un evento.
void pacto_sdl_pide_carpeta(PactoVentana *v) {
    if (v->eligiendo) return;
    v->eligiendo = true;
    de_carpeta();
    SDL_ShowOpenFolderDialog(elegida, NULL, v->w, NULL, false);
}

// Qué es lo último soltado o elegido: 0 nada que se pueda leer, 1 un fichero, 2 una carpeta donde también se puede
// escribir, 3 una donde no, 4 la carpeta personal o la raíz del disco.
int32_t pacto_sdl_clase_soltado(PactoVentana *v) {
    struct stat s, c;
    if (!v->soltado || stat(v->soltado, &s)) return 0;
    if (S_ISREG(s.st_mode)) return access(v->soltado, R_OK) ? 0 : 1;
    if (!S_ISDIR(s.st_mode)) return 0;
    const char *casa = getenv("HOME");
    if (casa && !stat(casa, &c) && c.st_dev == s.st_dev && c.st_ino == s.st_ino) return 4;
    if (!stat("/", &c) && c.st_dev == s.st_dev && c.st_ino == s.st_ino) return 4;
    return access(v->soltado, R_OK | W_OK | X_OK) ? 3 : 2;
}

static ssize_t lee_todo(int f, char *b, size_t n) {
    size_t van = 0;
    while (van < n) {
        ssize_t k = read(f, b + van, n - van);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) return -1;
        if (k == 0) break;
        van += (size_t)k;
    }
    return (ssize_t)van;
}

static bool iguales(int a, int b) {
    static char x[65536], y[65536];
    for (;;) {
        ssize_t n = lee_todo(a, x, sizeof x), m = lee_todo(b, y, sizeof y);
        if (n < 0 || n != m || memcmp(x, y, (size_t)n)) return false;
        if (n == 0) return true;
    }
}

// Copia el último fichero soltado, y solo ese, a `destino`, dentro de `carpeta`, que se crea si falta. Da 0 si lo ha
// copiado, 1 si ya estaba igual, 2 si hay otro distinto con ese nombre, 3 si ocupa más de `tope` y 4 si algo falla.
int32_t pacto_sdl_guarda_soltado(PactoVentana *v, const uint8_t *carpeta, const uint8_t *destino, int64_t tope) {
    int de = v->soltado ? open(v->soltado, O_RDONLY | O_CLOEXEC | O_NONBLOCK) : -1;
    if (de < 0) return 4;
    struct stat s;
    int32_t r = 4;
    if (fstat(de, &s) || !S_ISREG(s.st_mode)) goto fin;
    if (s.st_size > tope) { r = 3; goto fin; }
    if (mkdir((const char *)carpeta, 0755) && errno != EEXIST) goto fin;
    int a = open((const char *)destino, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (a < 0) {
        if (errno != EEXIST) goto fin;
        a = open((const char *)destino, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (a < 0) goto fin;
        r = iguales(de, a) ? 1 : 2;
        close(a);
        goto fin;
    }
    static char b[65536];
    ssize_t n;
    bool bien = true;
    while (bien && (n = lee_todo(de, b, sizeof b)) != 0) {
        bien = n > 0;
        for (ssize_t van = 0; bien && van < n;) {
            ssize_t k = write(a, b + van, (size_t)(n - van));
            if (k > 0) van += k; else bien = k < 0 && errno == EINTR;
        }
    }
    if (close(a)) bien = false;
    if (bien) r = 0; else unlink((const char *)destino);
fin:
    close(de);
    return r;
}

// --- sonido ---

SDL_AudioStream *pacto_sdl_sonido(int32_t frecuencia, int32_t canales) {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return NULL;
    SDL_AudioSpec s = { SDL_AUDIO_S16, canales, frecuencia };
    SDL_AudioStream *a = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &s, NULL, NULL);
    if (!a) { SDL_QuitSubSystem(SDL_INIT_AUDIO); return NULL; }
    return a;
}

void pacto_sdl_calla(SDL_AudioStream *a) {
    SDL_DestroyAudioStream(a);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

bool pacto_sdl_pon(SDL_AudioStream *a, const int16_t *m, uint64_t n) {
    return n < (1u << 28) && SDL_PutAudioStreamData(a, m, (int)(n * 2));
}

// Muestras (de todos los canales juntos) que aún no han sonado.
int32_t pacto_sdl_pendientes(SDL_AudioStream *a) {
    int n = SDL_GetAudioStreamQueued(a);
    return n < 0 ? 0 : n / 2;
}

bool pacto_sdl_marcha(SDL_AudioStream *a, bool si) {
    return si ? SDL_ResumeAudioStreamDevice(a) : SDL_PauseAudioStreamDevice(a);
}
