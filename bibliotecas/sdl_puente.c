// Ventana, teclado, ratón y sonido de SDL3 para bibliotecas/sdl.pacto. Las estructuras y las uniones de SDL no cruzan a
// Pacto: aquí se aplanan. Una ventana lleva dentro lo que depende de ella, así que se cierra todo en su orden.
#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct PactoVentana {
    SDL_Window *w;
    SDL_Renderer *r;
    SDL_Texture *lienzo;
    int an, al;
    char *soltado;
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
// 4 ratón (x, y), 5 rueda (x, y, pasos), 6 tamaño, 7 fichero soltado (ver pacto_sdl_soltado), 8 otro.
// Espera como mucho `ms`.
int32_t pacto_sdl_evento(PactoVentana *v, int32_t ms, int32_t *d) {
    SDL_Event e;
    if (!(ms > 0 ? SDL_WaitEventTimeout(&e, ms) : SDL_PollEvent(&e))) return 0;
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
