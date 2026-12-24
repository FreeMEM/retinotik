// El mando a distancia del escritorio para bibliotecas/mando.pacto: MPRIS por D-Bus, con sd-bus. Las órdenes que llegan se
// guardan en una cola, y el programa las recoge cuando quiere: nadie llama a Pacto desde aquí.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

enum { COLA = 32 };
enum { CAMBIA = 1, SIGUE, PARA, ACABA, SIGUIENTE, ANTERIOR, MUEVE, VE, VOLUMEN, SAL };
#define SITIO "/org/mpris/MediaPlayer2"
#define RAIZ "org.mpris.MediaPlayer2"
#define TOCADOR "org.mpris.MediaPlayer2.Player"

typedef struct PactoMando {
    sd_bus *b;
    int32_t orden[COLA];
    double valor[COLA];
    int n;
    char *programa, *titulo, *autor;
    // 0 nada, 1 suena, 2 en pausa.
    int32_t estado;
    double dura, va, volumen, visto;
    unsigned numero;
} PactoMando;

static double ahora(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static double sitio(const PactoMando *m) { return m->va + (m->estado == 1 ? ahora() - m->visto : 0); }

static int64_t micros(double s) { return s > 0 && s < 1e9 ? (int64_t)(s * 1e6) : 0; }

static int guarda(PactoMando *m, sd_bus_message *q, int32_t orden, double valor) {
    if (m->n < COLA) { m->orden[m->n] = orden; m->valor[m->n++] = valor; }
    return sd_bus_reply_method_return(q, NULL);
}

static int sencilla(sd_bus_message *q, void *d, sd_bus_error *e) {
    (void)e;
    static const struct { const char *nombre; int32_t orden; } sabidas[] = {
        { "PlayPause", CAMBIA }, { "Play", SIGUE }, { "Pause", PARA }, { "Stop", ACABA }, { "Next", SIGUIENTE }, { "Previous", ANTERIOR }, { "Quit", SAL },
    };
    const char *n = sd_bus_message_get_member(q);
    for (size_t i = 0; n && i < sizeof sabidas / sizeof *sabidas; i++)
        if (!strcmp(n, sabidas[i].nombre)) return guarda(d, q, sabidas[i].orden, 0);
    return sd_bus_reply_method_return(q, NULL);
}

static int mueve(sd_bus_message *q, void *d, sd_bus_error *e) {
    (void)e;
    int64_t x;
    int r = sd_bus_message_read(q, "x", &x);
    return r < 0 ? r : guarda(d, q, MUEVE, (double)x / 1e6);
}

static void ficha(const PactoMando *m, char *t, size_t n) {
    if (m->estado) snprintf(t, n, "/org/pacto/pieza/%u", m->numero);
    else snprintf(t, n, "/org/mpris/MediaPlayer2/TrackList/NoTrack");
}

static int ve(sd_bus_message *q, void *d, sd_bus_error *e) {
    (void)e;
    PactoMando *m = d;
    const char *cual;
    int64_t x;
    int r = sd_bus_message_read(q, "ox", &cual, &x);
    if (r < 0) return r;
    char t[64];
    ficha(m, t, sizeof t);
    // Si ya ha cambiado la canción, la orden era para la otra. Y fuera de ella no se salta.
    if (strcmp(t, cual) || x < 0 || (m->dura > 0 && (double)x / 1e6 > m->dura)) return sd_bus_reply_method_return(q, NULL);
    return guarda(m, q, VE, (double)x / 1e6);
}

#define DA(nombre) static int nombre(sd_bus *b, const char *p, const char *i, const char *c, sd_bus_message *r, void *d, sd_bus_error *e)
#define CALLA (void)b, (void)p, (void)i, (void)c, (void)d, (void)e

DA(da_si) { CALLA; return sd_bus_message_append(r, "b", 1); }
DA(da_no) { CALLA; return sd_bus_message_append(r, "b", 0); }
DA(da_uno) { CALLA; return sd_bus_message_append(r, "d", 1.0); }
DA(da_nada) { CALLA; return sd_bus_message_append(r, "as", 0); }
DA(da_programa) { CALLA; return sd_bus_message_append(r, "s", ((PactoMando *)d)->programa); }
DA(da_volumen) { CALLA; return sd_bus_message_append(r, "d", ((PactoMando *)d)->volumen); }
DA(da_sitio) { CALLA; return sd_bus_message_append(r, "x", micros(sitio(d))); }
DA(da_hay) { CALLA; return sd_bus_message_append(r, "b", ((PactoMando *)d)->estado && ((PactoMando *)d)->dura > 0); }
DA(da_estado) {
    CALLA;
    const int32_t s = ((PactoMando *)d)->estado;
    return sd_bus_message_append(r, "s", s == 1 ? "Playing" : s == 2 ? "Paused" : "Stopped");
}
DA(da_ficha) {
    CALLA;
    const PactoMando *m = d;
    char t[64];
    ficha(m, t, sizeof t);
    int x = sd_bus_message_open_container(r, 'a', "{sv}");
    if (x >= 0) x = sd_bus_message_append(r, "{sv}", "mpris:trackid", "o", t);
    if (x >= 0 && m->estado) x = sd_bus_message_append(r, "{sv}", "xesam:title", "s", m->titulo);
    if (x >= 0 && m->estado && *m->autor) x = sd_bus_message_append(r, "{sv}", "xesam:artist", "as", 1, m->autor);
    if (x >= 0 && m->estado && m->dura > 0) x = sd_bus_message_append(r, "{sv}", "mpris:length", "x", micros(m->dura));
    return x < 0 ? x : sd_bus_message_close_container(r);
}
static int pon_volumen(sd_bus *b, const char *p, const char *i, const char *c, sd_bus_message *q, void *d, sd_bus_error *e) {
    CALLA;
    PactoMando *m = d;
    double v;
    int r = sd_bus_message_read(q, "d", &v);
    if (r < 0) return r;
    if (m->n < COLA) { m->orden[m->n] = VOLUMEN; m->valor[m->n++] = v > 1 ? 1 : v > 0 ? v : 0; }
    return 0;
}

static const sd_bus_vtable raiz[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Raise", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Quit", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("CanQuit", "b", da_si, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanRaise", "b", da_no, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("HasTrackList", "b", da_no, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Identity", "s", da_programa, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedUriSchemes", "as", da_nada, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedMimeTypes", "as", da_nada, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

static const sd_bus_vtable tocador[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("PlayPause", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Play", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Pause", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Stop", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Next", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Previous", "", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Seek", "x", "", mueve, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPosition", "ox", "", ve, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenUri", "s", "", sencilla, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Seeked", "x", 0),
    SD_BUS_PROPERTY("PlaybackStatus", "s", da_estado, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Metadata", "a{sv}", da_ficha, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("Volume", "d", da_volumen, pon_volumen, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("Position", "x", da_sitio, 0, 0),
    SD_BUS_PROPERTY("Rate", "d", da_uno, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("MinimumRate", "d", da_uno, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("MaximumRate", "d", da_uno, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoNext", "b", da_si, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoPrevious", "b", da_si, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanPlay", "b", da_si, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanPause", "b", da_si, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanSeek", "b", da_hay, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanControl", "b", da_si, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

void pacto_mando_cierra(PactoMando *m) {
    if (!m) return;
    if (m->b) sd_bus_flush_close_unref(m->b);
    free(m->programa);
    free(m->titulo);
    free(m->autor);
    free(m);
}

// Sin esto, si el nombre está cogido, sd-bus corta la conexión.
static int con_nombre(sd_bus_message *q, void *d, sd_bus_error *e) { (void)q; (void)d; (void)e; return 0; }

PactoMando *pacto_mando_abre(const uint8_t *corto, const uint8_t *programa) {
    PactoMando *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->programa = strdup((const char *)programa);
    m->titulo = strdup("");
    m->autor = strdup("");
    char n[160];
    snprintf(n, sizeof n, RAIZ ".%.80s.instance%d", (const char *)corto, (int)getpid());
    if (!m->programa || !m->titulo || !m->autor || sd_bus_open_user(&m->b) < 0
        || sd_bus_add_object_vtable(m->b, NULL, SITIO, RAIZ, raiz, m) < 0
        || sd_bus_add_object_vtable(m->b, NULL, SITIO, TOCADOR, tocador, m) < 0
        || sd_bus_request_name_async(m->b, NULL, n, 0, con_nombre, m) < 0) {
        pacto_mando_cierra(m);
        return NULL;
    }
    return m;
}

// Si el escritorio se va, el programa sigue sin mando.
static bool vivo(PactoMando *m, int r) {
    if (r >= 0) return true;
    m->b = sd_bus_close_unref(m->b);
    return false;
}

// La siguiente orden, o 0 si no hay. `v` lleva los segundos o el volumen.
int32_t pacto_mando_orden(PactoMando *m, double *v) {
    *v = 0;
    for (int i = 0; m->b && i < COLA && m->n < COLA; i++) {
        int r = sd_bus_process(m->b, NULL);
        if (!vivo(m, r) || r == 0) break;
    }
    if (m->n == 0) return 0;
    int32_t o = m->orden[0];
    *v = m->valor[0];
    m->n--;
    memmove(m->orden, m->orden + 1, (size_t)m->n * sizeof *m->orden);
    memmove(m->valor, m->valor + 1, (size_t)m->n * sizeof *m->valor);
    return o;
}

static bool cambia_texto(char **a, const uint8_t *b) {
    if (!strcmp(*a, (const char *)b)) return false;
    char *n = strdup((const char *)b);
    if (!n) return false;
    free(*a);
    *a = n;
    return true;
}

// Cuenta al escritorio lo que suena. Solo avisa de lo que ha cambiado.
void pacto_mando_pon(PactoMando *m, int32_t estado, const uint8_t *titulo, const uint8_t *autor, double dura, double va, double volumen) {
    if (!m->b) return;
    const double toca = sitio(m);
    const bool otro_titulo = cambia_texto(&m->titulo, titulo), otro_autor = cambia_texto(&m->autor, autor);
    const bool otra = otro_titulo || otro_autor || !estado != !m->estado;
    const bool largo = dura - m->dura > 0.5 || m->dura - dura > 0.5;
    const bool estados = estado != m->estado, volumenes = volumen != m->volumen, podia = m->estado && m->dura > 0;
    m->numero += otra;
    m->estado = estado;
    m->dura = dura;
    m->va = va;
    m->volumen = volumen;
    m->visto = ahora();
    int r = 0;
    if (estados) r = sd_bus_emit_properties_changed(m->b, SITIO, TOCADOR, "PlaybackStatus", NULL);
    if (r >= 0 && (otra || largo)) r = sd_bus_emit_properties_changed(m->b, SITIO, TOCADOR, "Metadata", NULL);
    if (r >= 0 && volumenes) r = sd_bus_emit_properties_changed(m->b, SITIO, TOCADOR, "Volume", NULL);
    if (r >= 0 && podia != (estado && dura > 0)) r = sd_bus_emit_properties_changed(m->b, SITIO, TOCADOR, "CanSeek", NULL);
    if (r >= 0 && estado && !otra && (va - toca > 1 || toca - va > 1)) r = sd_bus_emit_signal(m->b, SITIO, TOCADOR, "Seeked", "x", micros(va));
    vivo(m, r);
}
