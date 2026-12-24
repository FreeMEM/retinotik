// FFmpeg y libass para bibliotecas/video.pacto: abre un vídeo, da sus cuadros y su sonido en orden, y pinta un cuadro con
// sus subtítulos sobre un lienzo de píxeles. Todo va en el hilo que llama, salvo los hilos propios de FFmpeg.
#include <ass/ass.h>
#include <errno.h>
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/cpu.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { COLA = 8, SALIDA = 48000, SITIO = SALIDA * 4 };

// Todo enteros, sin huecos: se compara byte a byte.
typedef struct { int trc, primarios, espacio, rango, min_n, min_d, max_n, max_d; } Tono;

// Un subtítulo que es un dibujo: cuándo se ve y para qué tamaño de imagen está hecho.
typedef struct {
    AVSubtitle s;
    double ini, fin;
    int an, al;
} Dibujo;

enum { DIBUJOS = 64 };

// Paquetes ya leídos que esperan a que haya sitio para descifrarlos.
typedef struct {
    AVPacket **p;
    int n, va, cabe;
    int64_t pesa;
} Fila;

enum { FILA_PAQUETES = 2000, FILA_PESO = 48 << 20 };

typedef struct PactoVideo {
    AVFormatContext *f;
    AVCodecContext *cv, *ca, *cs;
    int iv, ia, is;
    AVPacket *p;
    AVFrame *cuadro;
    // Los cuadros ya descifrados, en orden, y el que se está viendo.
    AVFrame *cola[COLA];
    int hay;
    AVFrame *visto;
    double ver_an, ver_al;  // la parte del cuadro que se enseña, desde su centro; 0 es entero
    // Para qué HDR está hecha la última tabla de colores.
    Tono tono;
    // El sonido a 48000 Hz y estéreo, a la espera de que lo recojan.
    SwrContext *swr;
    AVChannelLayout canales;
    int swr_f, swr_hz;
    int16_t *son;
    int64_t son_n;
    double son_t;       // el segundo del primero de `son`; NAN si no hay
    double desde;       // tras un salto, lo de antes de este segundo se tira
    bool fin_leer, fin_v, fin_a;
    // Para lo entrelazado (DVD, TDT). `fin_des`: el descifrador ha acabado y solo queda lo que tenga el filtro.
    AVFilterGraph *filtro;
    AVFilterContext *filtro_entra, *filtro_sale;
    int filtro_an, filtro_al, filtro_f;
    bool fin_des;
    // En muchos ficheros el sonido va guardado lejos de su imagen: lo que aún no hace falta se aparta aquí.
    Fila fila_v, fila_a;
    bool nulo_v, nulo_a;    // ya se le ha dicho al descifrador que no hay más
    AVFrame *aparte;        // el sonido que viene tras un hueco: espera a que salga el de antes
    struct SwsContext *sws;
    // Cuartos de vuelta a la derecha que hay que darle, y dónde se hace.
    int giro;
    uint32_t *papel;
    int64_t papel_n;
    // Subtítulos de texto.
    ASS_Library *lib;
    ASS_Renderer *pinta;
    ASS_Track *pista;
    ASS_Track *fuera;    // los de un fichero aparte
    bool ver_fuera;
    // Subtítulos que son dibujos (DVD, Blu-ray).
    // Se lee por delante de lo que se ve, así que cada uno espera aquí su momento.
    Dibujo dibujos[DIBUJOS];
    int hay_dibujos;
    // Hasta dónde llegó el repaso de subtítulos del último salto: lo que venga hasta ahí ya está leído.
    int64_t repasado;
    // Los segundos subtítulos, solo de texto. Llevan su propio pintor: libass guarda lo que ha preparado para el otro.
    AVCodecContext *cs2;
    int is2;
    ASS_Track *arriba;
    ASS_Renderer *pinta2;
    int64_t repasado2;
    char texto[512];
} PactoVideo;

static void callado(void *d, int nivel, const char *f, va_list a) { (void)nivel; (void)f; (void)a; (void)d; }

static double segundos(int64_t t, AVRational b) { return t == AV_NOPTS_VALUE ? NAN : (double)t * av_q2d(b); }

static double inicio(PactoVideo *v) { return v->f->start_time == AV_NOPTS_VALUE ? 0 : (double)v->f->start_time / AV_TIME_BASE; }

static bool mete(Fila *f, AVPacket *p) {
    if (f->va == f->n || (f->n == f->cabe && f->va > f->cabe / 2)) {
        memmove(f->p, f->p + f->va, (size_t)(f->n - f->va) * sizeof *f->p);
        f->n -= f->va;
        f->va = 0;
    }
    if (f->n == f->cabe) {
        int cabe = f->cabe ? f->cabe * 2 : 64;
        AVPacket **q = realloc(f->p, (size_t)cabe * sizeof *q);
        if (!q) return false;
        f->p = q;
        f->cabe = cabe;
    }
    AVPacket *c = av_packet_alloc();
    if (!c) return false;
    av_packet_move_ref(c, p);
    f->pesa += c->size;
    f->p[f->n++] = c;
    return true;
}

static int esperan(const Fila *f) { return f->n - f->va; }

// Da al descifrador el primero de la fila.
static void saca(Fila *f, AVCodecContext *c) {
    AVPacket *p = f->p[f->va++];
    f->pesa -= p->size;
    avcodec_send_packet(c, p);
    av_packet_free(&p);
}

static void vacia_fila(Fila *f) {
    while (f->va < f->n) av_packet_free(&f->p[f->va++]);
    f->va = f->n = 0;
    f->pesa = 0;
}

static void vacia_cola(PactoVideo *v) {
    for (int i = 0; i < v->hay; i++) av_frame_free(&v->cola[i]);
    v->hay = 0;
}

static void quita_dibujo(PactoVideo *v, int i) {
    avsubtitle_free(&v->dibujos[i].s);
    v->hay_dibujos--;
    memmove(v->dibujos + i, v->dibujos + i + 1, (size_t)(v->hay_dibujos - i) * sizeof *v->dibujos);
}

static void quita_dibujos(PactoVideo *v) {
    while (v->hay_dibujos) quita_dibujo(v, v->hay_dibujos - 1);
}

void pacto_video_cierra(PactoVideo *v) {
    if (!v) return;
    vacia_cola(v);
    quita_dibujos(v);
    av_frame_free(&v->visto);
    av_frame_free(&v->cuadro);
    av_packet_free(&v->p);
    avfilter_graph_free(&v->filtro);
    vacia_fila(&v->fila_v);
    vacia_fila(&v->fila_a);
    free(v->fila_v.p);
    free(v->fila_a.p);
    av_frame_free(&v->aparte);
    avcodec_free_context(&v->cv);
    avcodec_free_context(&v->ca);
    avcodec_free_context(&v->cs);
    swr_free(&v->swr);
    av_channel_layout_uninit(&v->canales);
    sws_freeContext(v->sws);
    if (v->pista) ass_free_track(v->pista);
    if (v->fuera) ass_free_track(v->fuera);
    if (v->arriba) ass_free_track(v->arriba);
    avcodec_free_context(&v->cs2);
    if (v->pinta2) ass_renderer_done(v->pinta2);
    if (v->pinta) ass_renderer_done(v->pinta);
    if (v->lib) ass_library_done(v->lib);
    avformat_close_input(&v->f);
    av_free(v->son);
    av_free(v->papel);
    free(v);
}

static AVCodecContext *descifra(PactoVideo *v, int i, int hilos) {
    AVStream *s = v->f->streams[i];
    const AVCodec *c = avcodec_find_decoder(s->codecpar->codec_id);
    AVCodecContext *x = c ? avcodec_alloc_context3(c) : NULL;
    if (!x) return NULL;
    x->pkt_timebase = s->time_base;
    x->thread_count = hilos;
    if (avcodec_parameters_to_context(x, s->codecpar) < 0 || avcodec_open2(x, c, NULL) < 0) avcodec_free_context(&x);
    return x;
}

static void sin_ass(int nivel, const char *f, va_list a, void *d) { (void)nivel; (void)f; (void)a; (void)d; }

static bool letras(PactoVideo *v) {
    if (v->pinta) return true;
    v->lib = ass_library_init();
    if (!v->lib) return false;
    ass_set_message_cb(v->lib, sin_ass, NULL);
    // Los tipos de letra que lleve el propio fichero.
    for (unsigned i = 0; i < v->f->nb_streams; i++) {
        AVCodecParameters *c = v->f->streams[i]->codecpar;
        if (c->codec_type != AVMEDIA_TYPE_ATTACHMENT || c->extradata_size <= 0) continue;
        if (c->codec_id != AV_CODEC_ID_TTF && c->codec_id != AV_CODEC_ID_OTF) continue;
        AVDictionaryEntry *n = av_dict_get(v->f->streams[i]->metadata, "filename", NULL, 0);
        ass_add_font(v->lib, n ? n->value : "letra", (const char *)c->extradata, c->extradata_size);
    }
    v->pinta = ass_renderer_init(v->lib);
    if (!v->pinta) return false;
    ass_set_fonts(v->pinta, NULL, "sans-serif", ASS_FONTPROVIDER_AUTODETECT, NULL, 1);
    v->pinta2 = ass_renderer_init(v->lib);
    if (v->pinta2) ass_set_fonts(v->pinta2, NULL, "sans-serif", ASS_FONTPROVIDER_AUTODETECT, NULL, 1);
    return true;
}

static ASS_Track *pista_de(PactoVideo *v, AVCodecContext *c) {
    ASS_Track *t = ass_new_track(v->lib);
    if (t && c->subtitle_header) ass_process_codec_private(t, (const char *)c->subtitle_header, c->subtitle_header_size);
    return t;
}

// Elige la pista de sonido o de subtítulos. -1 la quita.
static bool pon_sonido(PactoVideo *v, int i) {
    avcodec_free_context(&v->ca);
    vacia_fila(&v->fila_a);
    av_frame_free(&v->aparte);
    v->nulo_a = false;
    v->ia = -1;
    v->son_n = 0;
    v->son_t = NAN;
    if (i < 0) return true;
    v->ca = descifra(v, i, 1);
    if (v->ca) v->ia = i;
    return v->ca != NULL;
}

static bool pon_subtitulos(PactoVideo *v, int i) {
    avcodec_free_context(&v->cs);
    quita_dibujos(v);
    v->repasado = AV_NOPTS_VALUE;
    if (v->pista) ass_free_track(v->pista);
    v->pista = NULL;
    v->is = -1;
    if (i < 0) return true;
    v->cs = descifra(v, i, 1);
    if (!v->cs || !letras(v)) return false;
    v->is = i;
    v->pista = pista_de(v, v->cs);
    return true;
}

static int giro_de(AVStream *s);

PactoVideo *pacto_video_abre(const uint8_t *ruta) {
    av_log_set_callback(callado);
    PactoVideo *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->iv = v->ia = v->is = v->is2 = -1;
    v->repasado2 = AV_NOPTS_VALUE;
    v->son_t = v->desde = NAN;
    v->p = av_packet_alloc();
    v->cuadro = av_frame_alloc();
    v->son = av_malloc((size_t)SITIO * 4);
    AVDictionary *o = NULL;
    // Un vídeo no abre ni la red ni otros ficheros: una lista que apunte fuera no funciona.
    av_dict_set(&o, "protocol_whitelist", "file", 0);
    av_dict_set(&o, "format_whitelist", "matroska,webm,mov,mp4,m4a,3gp,3g2,mj2,avi,mpeg,mpegts,mpegvideo,flv,live_flv,asf,ogg,rm,nut,h264,hevc,av1,obu,ivf,m4v,vob,dv,gif,wav,mp3,flac,aac,ac3,eac3,dts,aiff,ape,tta,wv,mxf,swf,vc1,rawvideo,amr,caf,bink,smk,flic,roq,ea,film_cpk,idcin,wsvqa,interplaymm,ipmovie,4xm,yuv4mpegpipe,w64,mpc,mpc8,tak", 0);
    // FFmpeg espera la ruta como una dirección: con 'file:' delante, un nombre con dos puntos no se confunde.
    size_t n = strlen((const char *)ruta);
    char *r = malloc(n + 6);
    int bien = v->p && v->cuadro && v->son && r;
    if (bien) {
        memcpy(r, "file:", 5);
        memcpy(r + 5, ruta, n + 1);
        bien = avformat_open_input(&v->f, r, NULL, &o) >= 0 && avformat_find_stream_info(v->f, NULL) >= 0;
    }
    free(r);
    av_dict_free(&o);
    if (!bien) { pacto_video_cierra(v); return NULL; }
    for (unsigned i = 0; i < v->f->nb_streams; i++)
        if (v->f->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC) v->f->streams[i]->discard = AVDISCARD_ALL;
    v->iv = av_find_best_stream(v->f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (v->iv >= 0 && v->f->streams[v->iv]->disposition & AV_DISPOSITION_ATTACHED_PIC) v->iv = -1;
    if (v->iv >= 0) {
        v->cv = descifra(v, v->iv, 0);
        if (!v->cv) v->iv = -1;
        else v->giro = giro_de(v->f->streams[v->iv]);
    }
    int a = av_find_best_stream(v->f, AVMEDIA_TYPE_AUDIO, -1, v->iv, NULL, 0);
    if (a >= 0) pon_sonido(v, a);
    if (v->iv < 0 && v->ia < 0) { pacto_video_cierra(v); return NULL; }
    // Los subtítulos marcados como forzados o por defecto salen solos.
    for (unsigned i = 0; i < v->f->nb_streams && v->is < 0; i++) {
        AVStream *s = v->f->streams[i];
        if (s->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE && s->disposition & (AV_DISPOSITION_FORCED | AV_DISPOSITION_DEFAULT)) pon_subtitulos(v, (int)i);
    }
    v->fin_v = v->iv < 0;
    v->fin_des = false;
    v->fin_a = v->ia < 0;
    return v;
}

// d: ancho y alto tal como se ven (con el giro y la forma de los píxeles), cuadros por mil segundos y número de pistas y
// de capítulos.
void pacto_video_datos(PactoVideo *v, double *dura, int32_t *d) {
    *dura = v->f->duration > 0 ? (double)v->f->duration / AV_TIME_BASE : 0;
    memset(d, 0, 5 * sizeof *d);
    if (v->iv >= 0) {
        AVStream *s = v->f->streams[v->iv];
        AVRational q = av_guess_sample_aspect_ratio(v->f, s, NULL);
        double an = s->codecpar->width, al = s->codecpar->height;
        if (q.num > 0 && q.den > 0) an = an * q.num / q.den;
        AVRational c = av_guess_frame_rate(v->f, s, NULL);
        d[0] = (int32_t)((v->giro & 1 ? al : an) + 0.5);
        d[1] = (int32_t)((v->giro & 1 ? an : al) + 0.5);
        d[2] = c.num > 0 && c.den > 0 ? (int32_t)(1000.0 * c.num / c.den + 0.5) : 0;
    }
    d[3] = (int32_t)v->f->nb_streams;
    d[4] = (int32_t)v->f->nb_chapters;
}

// La clase de una pista: 0 otra cosa, 1 vídeo, 2 sonido, 3 subtítulos. `puesta` lleva un 1 si es la elegida y un 2 si solo traduce carteles.
int32_t pacto_video_pista(PactoVideo *v, int32_t i, int32_t *puesta) {
    *puesta = 0;
    if (i < 0 || i >= (int32_t)v->f->nb_streams) return 0;
    AVStream *s = v->f->streams[i];
    *puesta = (i == v->iv || i == v->ia || (i == v->is && !v->ver_fuera)) | (s->disposition & AV_DISPOSITION_FORCED ? 2 : 0);
    if (s->disposition & AV_DISPOSITION_ATTACHED_PIC) return 0;
    switch (s->codecpar->codec_type) {
    case AVMEDIA_TYPE_VIDEO: return 1;
    case AVMEDIA_TYPE_AUDIO: return 2;
    case AVMEDIA_TYPE_SUBTITLE: return 3;
    default: return 0;
    }
}

static const char *dato(AVDictionary *d, const char *k) {
    AVDictionaryEntry *e = av_dict_get(d, k, NULL, 0);
    return e ? e->value : "";
}

// que: 0 el idioma de una pista, 1 su título, 2 su formato, 3 el título del vídeo, 4 el del capítulo i.
const uint8_t *pacto_video_texto(PactoVideo *v, int32_t i, int32_t que) {
    v->texto[0] = 0;
    if (que == 3) snprintf(v->texto, sizeof v->texto, "%s", dato(v->f->metadata, "title"));
    else if (que == 4) {
        if (i >= 0 && i < (int32_t)v->f->nb_chapters) snprintf(v->texto, sizeof v->texto, "%s", dato(v->f->chapters[i]->metadata, "title"));
    } else if (i >= 0 && i < (int32_t)v->f->nb_streams) {
        AVStream *s = v->f->streams[i];
        if (que == 0) snprintf(v->texto, sizeof v->texto, "%s", dato(s->metadata, "language"));
        if (que == 1) snprintf(v->texto, sizeof v->texto, "%s", dato(s->metadata, "title"));
        if (que == 2) {
            AVCodecParameters *c = s->codecpar;
            if (c->codec_type == AVMEDIA_TYPE_AUDIO) {
                char como[64] = "";
                av_channel_layout_describe(&c->ch_layout, como, sizeof como);
                snprintf(v->texto, sizeof v->texto, "%s, %s", avcodec_get_name(c->codec_id), c->ch_layout.nb_channels == 1 ? "mono" : c->ch_layout.nb_channels == 2 ? "estéreo" : como);
            }
            else if (c->codec_type == AVMEDIA_TYPE_VIDEO) snprintf(v->texto, sizeof v->texto, "%s %d×%d", avcodec_get_name(c->codec_id), c->width, c->height);
            else snprintf(v->texto, sizeof v->texto, "%s", avcodec_get_name(c->codec_id));
        }
    }
    return (const uint8_t *)v->texto;
}

double pacto_video_capitulo(PactoVideo *v, int32_t i) {
    if (i < 0 || i >= (int32_t)v->f->nb_chapters) return 0;
    AVChapter *c = v->f->chapters[i];
    return (double)c->start * av_q2d(c->time_base) - inicio(v);
}

bool pacto_video_elige(PactoVideo *v, int32_t clase, int32_t i) {
    int32_t x;
    if (i >= 0 && pacto_video_pista(v, i, &x) != clase) return false;
    if (clase == 2) { bool b = pon_sonido(v, i); v->fin_a = v->ia < 0; return b; }
    if (clase == 3) { v->ver_fuera = false; return pon_subtitulos(v, i); }
    return false;
}

static void guarda_sonido(PactoVideo *v, AVFrame *c) {
    // Cambia de forma a mitad en algunas grabaciones de televisión.
    if (!v->swr || v->swr_f != c->format || v->swr_hz != c->sample_rate || av_channel_layout_compare(&v->canales, &c->ch_layout)) {
        swr_free(&v->swr);
        AVChannelLayout dos = AV_CHANNEL_LAYOUT_STEREO;
        if (swr_alloc_set_opts2(&v->swr, &dos, AV_SAMPLE_FMT_S16, SALIDA, &c->ch_layout, c->format, c->sample_rate, 0, NULL) < 0 || swr_init(v->swr) < 0) {
            swr_free(&v->swr);
            return;
        }
        v->swr_f = c->format;
        v->swr_hz = c->sample_rate;
        av_channel_layout_copy(&v->canales, &c->ch_layout);
    }
    double t = segundos(c->best_effort_timestamp, v->f->streams[v->ia]->time_base) - inicio(v);
    if (isnan(t)) t = isnan(v->son_t) ? 0 : v->son_t + (double)v->son_n / SALIDA;
    int64_t libre = SITIO - v->son_n;
    uint8_t *a = (uint8_t *)(v->son + v->son_n * 2);
    int n = swr_convert(v->swr, &a, (int)libre, (const uint8_t **)c->extended_data, c->nb_samples);
    if (n <= 0) return;
    if (!isnan(v->desde) && t + (double)n / SALIDA <= v->desde) return;
    int salta = 0;
    if (!isnan(v->desde) && t < v->desde) {
        salta = (int)((v->desde - t) * SALIDA);
        if (salta >= n) return;
        memmove(v->son + v->son_n * 2, v->son + (v->son_n + salta) * 2, (size_t)(n - salta) * 4);
    }
    if (v->son_n == 0) v->son_t = t + (double)salta / SALIDA;
    v->son_n += n - salta;
}

// ¿Este sonido no sigue al que hay guardado? Las centésimas bailan en muchos ficheros y no cuentan.
static bool hay_hueco(PactoVideo *v, const AVFrame *c) {
    double t = segundos(c->best_effort_timestamp, v->f->streams[v->ia]->time_base) - inicio(v);
    return v->son_n > 0 && !isnan(t) && fabs(t - v->son_t - (double)v->son_n / SALIDA) > 0.06;
}

static void lee_subtitulo(PactoVideo *v) {
    AVSubtitle s;
    int hay = 0;
    if (avcodec_decode_subtitle2(v->cs, &s, &hay, v->p) < 0 || !hay) return;
    double t = segundos(v->p->pts, v->f->streams[v->is]->time_base) - inicio(v);
    double fin = s.end_display_time && s.end_display_time != UINT32_MAX ? t + s.end_display_time / 1000.0 : t + 3600;
    if (v->p->duration > 0) fin = t + (double)v->p->duration * av_q2d(v->f->streams[v->is]->time_base);
    t += s.start_display_time / 1000.0;
    bool son_dibujos = s.num_rects == 0;
    for (unsigned i = 0; i < s.num_rects; i++) {
        if (s.rects[i]->type == SUBTITLE_BITMAP) son_dibujos = true;
        else if (s.rects[i]->ass && v->pista) ass_process_chunk(v->pista, s.rects[i]->ass, (int)strlen(s.rects[i]->ass), (long long)(t * 1000), (long long)((fin - t) * 1000));
    }
    if (son_dibujos) {
        // Lo que llega, dibujo u orden de borrar, acaba con lo que hubiera, pero cuando le toque.
        for (int i = v->hay_dibujos - 1; i >= 0; i--) {
            if (v->dibujos[i].ini >= t) quita_dibujo(v, i);
            else if (v->dibujos[i].fin > t) v->dibujos[i].fin = t;
        }
        if (s.num_rects && fin > t) {
            if (v->hay_dibujos == DIBUJOS) quita_dibujo(v, 0);
            v->dibujos[v->hay_dibujos++] = (Dibujo){ s, t, fin, v->cs->width, v->cs->height };
            return;
        }
    }
    avsubtitle_free(&s);
}

static void lee_arriba(PactoVideo *v) {
    AVSubtitle s;
    int hay = 0;
    if (avcodec_decode_subtitle2(v->cs2, &s, &hay, v->p) < 0 || !hay) return;
    AVRational b = v->f->streams[v->is2]->time_base;
    double t = segundos(v->p->pts, b) - inicio(v), dura = v->p->duration > 0 ? (double)v->p->duration * av_q2d(b) : s.end_display_time / 1000.0;
    for (unsigned i = 0; i < s.num_rects; i++)
        if (s.rects[i]->ass) ass_process_chunk(v->arriba, s.rects[i]->ass, (int)strlen(s.rects[i]->ass), (long long)(t * 1000), (long long)(dura * 1000));
    avsubtitle_free(&s);
}

static int encola(PactoVideo *v) {
    // Lo que siga entrelazado se pinta tal cual, con sus rayas: así no lo rechaza el que lo escala.
    v->cuadro->flags &= ~AV_FRAME_FLAG_INTERLACED;
    AVFrame *c = av_frame_alloc();
    if (!c) return 2;
    av_frame_move_ref(c, v->cuadro);
    v->cola[v->hay++] = c;
    return 1;
}

static void quita_filtro(PactoVideo *v) {
    avfilter_graph_free(&v->filtro);
    v->filtro_entra = v->filtro_sale = NULL;
}

// El filtro que saca dos imágenes completas de cada cuadro entrelazado; los demás los deja pasar.
static bool pon_filtro(PactoVideo *v, const AVFrame *c) {
    AVFilterInOut *entra = NULL, *sale = NULL;
    AVBufferSrcParameters *q = av_buffersrc_parameters_alloc();
    v->filtro = avfilter_graph_alloc();
    bool bien = false;
    if (q && v->filtro) {
        q->format = c->format; q->width = c->width; q->height = c->height;
        q->time_base = AV_TIME_BASE_Q;
        q->sample_aspect_ratio = c->sample_aspect_ratio;
        q->color_space = c->colorspace; q->color_range = c->color_range;
        v->filtro_entra = avfilter_graph_alloc_filter(v->filtro, avfilter_get_by_name("buffer"), "entra");
        bien = v->filtro_entra && av_buffersrc_parameters_set(v->filtro_entra, q) >= 0 && avfilter_init_str(v->filtro_entra, NULL) >= 0
            && avfilter_graph_create_filter(&v->filtro_sale, avfilter_get_by_name("buffersink"), "sale", NULL, NULL, v->filtro) >= 0;
        entra = avfilter_inout_alloc();
        sale = avfilter_inout_alloc();
        if (bien && entra && sale) {
            sale->name = av_strdup("in"); sale->filter_ctx = v->filtro_entra; sale->pad_idx = 0; sale->next = NULL;
            entra->name = av_strdup("out"); entra->filter_ctx = v->filtro_sale; entra->pad_idx = 0; entra->next = NULL;
            bien = avfilter_graph_parse_ptr(v->filtro, "bwdif=mode=send_field:deint=interlaced", &entra, &sale, NULL) >= 0 && avfilter_graph_config(v->filtro, NULL) >= 0;
        } else bien = false;
        avfilter_inout_free(&entra);
        avfilter_inout_free(&sale);
    }
    av_free(q);
    v->filtro_an = c->width; v->filtro_al = c->height; v->filtro_f = c->format;
    if (!bien) quita_filtro(v);
    return bien;
}

// Pasa el cuadro recién descifrado por el filtro si hace falta. Da falso si hay que verlo tal cual.
static bool desentrelaza(PactoVideo *v) {
    AVFrame *c = v->cuadro;
    if (v->filtro && (v->filtro_an != c->width || v->filtro_al != c->height || v->filtro_f != c->format)) quita_filtro(v);
    if (!v->filtro && (!(c->flags & AV_FRAME_FLAG_INTERLACED) || !pon_filtro(v, c))) return false;
    c->pts = c->best_effort_timestamp;
    if (av_buffersrc_add_frame(v->filtro_entra, c) >= 0) return true;
    quita_filtro(v);
    return false;
}

// Hace un poco de trabajo: da 0 si no había nada que hacer (las colas están llenas), 1 si ha avanzado y 2 si se acabó.
int32_t pacto_video_anda(PactoVideo *v) {
    if (v->cv && !v->fin_v && v->hay < COLA) {
        if (v->filtro) {
            int r = av_buffersink_get_frame(v->filtro_sale, v->cuadro);
            if (r >= 0) {
                v->cuadro->best_effort_timestamp = av_rescale_q(v->cuadro->pts, av_buffersink_get_time_base(v->filtro_sale), AV_TIME_BASE_Q);
                return encola(v);
            }
            if (r == AVERROR_EOF || v->fin_des) v->fin_v = true;
        }
        int r = v->fin_des ? AVERROR(EAGAIN) : avcodec_receive_frame(v->cv, v->cuadro);
        if (r == 0) {
            AVStream *s = v->f->streams[v->iv];
            double t = segundos(v->cuadro->best_effort_timestamp, s->time_base) - inicio(v);
            double dura = v->cuadro->duration > 0 ? (double)v->cuadro->duration * av_q2d(s->time_base) : 0.02;
            // Tras un salto, lo de antes solo hacía falta para descifrar lo siguiente.
            if (!isnan(v->desde) && !isnan(t) && t + dura <= v->desde) { av_frame_unref(v->cuadro); return 1; }
            // De aquí en adelante, en microsegundos: con el reloj de algunos ficheros no cabe medio cuadro.
            if (v->cuadro->best_effort_timestamp != AV_NOPTS_VALUE) v->cuadro->best_effort_timestamp = av_rescale_q(v->cuadro->best_effort_timestamp, s->time_base, AV_TIME_BASE_Q);
            v->cuadro->duration = av_rescale_q(v->cuadro->duration, s->time_base, AV_TIME_BASE_Q);
            // Los colores que no diga el cuadro, los del fichero.
            if (v->cuadro->color_trc == AVCOL_TRC_UNSPECIFIED) v->cuadro->color_trc = s->codecpar->color_trc;
            if (v->cuadro->color_primaries == AVCOL_PRI_UNSPECIFIED) v->cuadro->color_primaries = s->codecpar->color_primaries;
            if (v->cuadro->colorspace == AVCOL_SPC_UNSPECIFIED) v->cuadro->colorspace = s->codecpar->color_space;
            if (v->cuadro->color_range == AVCOL_RANGE_UNSPECIFIED) v->cuadro->color_range = s->codecpar->color_range;
            if (desentrelaza(v)) return 1;
            return encola(v);
        }
        if (r == AVERROR_EOF) {
            v->fin_des = true;
            if (!v->filtro || av_buffersrc_add_frame(v->filtro_entra, NULL) < 0) v->fin_v = true;
            return 1;
        }
        if (!v->fin_des && esperan(&v->fila_v)) { saca(&v->fila_v, v->cv); return 1; }
        if (!v->fin_des && v->fin_leer && !v->nulo_v) { v->nulo_v = true; avcodec_send_packet(v->cv, NULL); return 1; }
    }
    if (v->ca && !v->fin_a && v->aparte) {
        if (v->son_n == 0) { guarda_sonido(v, v->aparte); av_frame_free(&v->aparte); return 1; }
    } else if (v->ca && !v->fin_a && v->son_n < SITIO - 48000) {
        int r = avcodec_receive_frame(v->ca, v->cuadro);
        if (r == 0) {
            if (hay_hueco(v, v->cuadro) && (v->aparte = av_frame_alloc())) av_frame_move_ref(v->aparte, v->cuadro);
            else { guarda_sonido(v, v->cuadro); av_frame_unref(v->cuadro); }
            return 1;
        }
        if (r == AVERROR_EOF) { v->fin_a = true; return 1; }
        if (esperan(&v->fila_a)) { saca(&v->fila_a, v->ca); return 1; }
        if (v->fin_leer && !v->nulo_a) { v->nulo_a = true; avcodec_send_packet(v->ca, NULL); return 1; }
    }
    if (v->fin_v && v->fin_a) return 2;
    if (v->fin_leer) return 0;
    // Se lee mientras a uno de los dos le falte algo, hasta un tope: puede que no haya más sonido en mucho rato.
    bool falta_v = v->cv && !v->fin_v && v->hay < COLA, falta_a = v->ca && !v->fin_a && !v->aparte && v->son_n < SALIDA / 2;
    if (!falta_v && !falta_a) return 0;
    if (esperan(&v->fila_v) + esperan(&v->fila_a) >= FILA_PAQUETES || v->fila_v.pesa + v->fila_a.pesa >= FILA_PESO) return 0;
    int r = av_read_frame(v->f, v->p);
    if (r < 0) { v->fin_leer = true; return 1; }
    if (v->p->stream_index == v->iv && v->cv) mete(&v->fila_v, v->p);
    else if (v->p->stream_index == v->ia && v->ca) mete(&v->fila_a, v->p);
    else if (v->p->stream_index == v->is && v->cs) {
        int64_t ts = v->p->dts != AV_NOPTS_VALUE ? v->p->dts : v->p->pts;
        if (v->repasado == AV_NOPTS_VALUE || ts > v->repasado) lee_subtitulo(v);
    }
    else if (v->p->stream_index == v->is2 && v->cs2) {
        int64_t ts = v->p->dts != AV_NOPTS_VALUE ? v->p->dts : v->p->pts;
        if (v->repasado2 == AV_NOPTS_VALUE || ts > v->repasado2) lee_arriba(v);
    }
    av_packet_unref(v->p);
    return 1;
}

int32_t pacto_video_en_cola(PactoVideo *v) { return v->hay; }

// El segundo en el que va el cuadro i de la cola; el -1 es el que se está viendo. NAN si no hay.
double pacto_video_cuando(PactoVideo *v, int32_t i) {
    AVFrame *c = i < 0 ? v->visto : i < v->hay ? v->cola[i] : NULL;
    return c ? segundos(c->best_effort_timestamp, AV_TIME_BASE_Q) - inicio(v) : NAN;
}

// Pasa al siguiente cuadro de la cola.
bool pacto_video_pasa(PactoVideo *v) {
    if (!v->hay) return false;
    av_frame_free(&v->visto);
    v->visto = v->cola[0];
    v->hay--;
    memmove(v->cola, v->cola + 1, (size_t)v->hay * sizeof *v->cola);
    return true;
}

// Saca hasta n instantes de sonido. Da los que ha sacado, y en t el segundo del primero.
int32_t pacto_video_sonido(PactoVideo *v, int16_t *m, uint64_t n, double *t) {
    int64_t k = v->son_n < (int64_t)n ? v->son_n : (int64_t)n;
    *t = v->son_t;
    if (k <= 0) return 0;
    memcpy(m, v->son, (size_t)k * 4);
    v->son_n -= k;
    memmove(v->son, v->son + k * 2, (size_t)v->son_n * 4);
    v->son_t += (double)k / SALIDA;
    return (int32_t)k;
}

static bool ve_a(PactoVideo *v, double t) {
    int64_t a = (int64_t)((t + inicio(v)) * AV_TIME_BASE);
    return avformat_seek_file(v->f, -1, INT64_MIN, a, a, 0) >= 0 || av_seek_frame(v->f, -1, a, AVSEEK_FLAG_BACKWARD) >= 0;
}

// Un subtítulo que empezó antes del segundo t puede seguir en pantalla: se repasan los diez de antes, sin descifrar lo demás.
static void repasa_subtitulos(PactoVideo *v, double t) {
    v->repasado = v->repasado2 = AV_NOPTS_VALUE;
    // Tras un salto FFmpeg numera los de texto otra vez desde cero, y libass tiraría los nuevos por repetidos.
    if (v->pista) ass_flush_events(v->pista);
    if (v->arriba && v->cs2) ass_flush_events(v->arriba);
    if ((!v->cs && !v->cs2) || !ve_a(v, t > 10 ? t - 10 : 0)) return;
    bool sigue = true;
    while (sigue && av_read_frame(v->f, v->p) >= 0) {
        int64_t ts = v->p->dts != AV_NOPTS_VALUE ? v->p->dts : v->p->pts;
        double va = segundos(ts, v->f->streams[v->p->stream_index]->time_base) - inicio(v);
        if (va > t) sigue = false;
        else if (v->p->stream_index == v->is && v->cs) { lee_subtitulo(v); v->repasado = ts; }
        else if (v->p->stream_index == v->is2 && v->cs2) { lee_arriba(v); v->repasado2 = ts; }
        av_packet_unref(v->p);
    }
}

// El segundo en el que empieza el sonido que está a la espera. NAN si no hay.
double pacto_video_cuando_suena(PactoVideo *v) { return v->son_n > 0 ? v->son_t : NAN; }

bool pacto_video_salta(PactoVideo *v, double t) {
    if (t < 0) t = 0;
    if (!ve_a(v, t)) return false;
    if (v->cv) avcodec_flush_buffers(v->cv);
    if (v->ca) avcodec_flush_buffers(v->ca);
    if (v->cs) avcodec_flush_buffers(v->cs);
    if (v->cs2) avcodec_flush_buffers(v->cs2);
    swr_free(&v->swr);
    quita_filtro(v);
    vacia_fila(&v->fila_v);
    vacia_fila(&v->fila_a);
    av_frame_free(&v->aparte);
    v->nulo_v = v->nulo_a = false;
    vacia_cola(v);
    quita_dibujos(v);
    repasa_subtitulos(v, t);
    if (!ve_a(v, t)) return false;
    v->son_n = 0;
    v->son_t = NAN;
    v->desde = t;
    v->fin_leer = false;
    v->fin_v = v->iv < 0;
    v->fin_des = false;
    v->fin_a = v->ia < 0;
    return true;
}

// Lo que queda por leer de un fichero que ya está en memoria.
typedef struct {
    const uint8_t *d;
    int64_t n, va;
} Memoria;

static int lee_memoria(void *q, uint8_t *b, int cuanto) {
    Memoria *m = q;
    if (m->va >= m->n) return AVERROR_EOF;
    int k = m->n - m->va < cuanto ? (int)(m->n - m->va) : cuanto;
    memcpy(b, m->d + m->va, (size_t)k);
    m->va += k;
    return k;
}

static int64_t salta_memoria(void *q, int64_t a, int modo) {
    Memoria *m = q;
    if (modo & AVSEEK_SIZE) return m->n;
    modo &= ~AVSEEK_FORCE;
    if (modo == SEEK_CUR) a += m->va;
    else if (modo == SEEK_END) a += m->n;
    if (a < 0 || a > m->n) return AVERROR(EINVAL);
    return m->va = a;
}

// Los subtítulos de un fichero aparte (.srt, .ass…), en UTF-8.
static bool de_fuera(PactoVideo *v, const uint8_t *d, uint64_t n, ASS_Track **donde) {
    if (!n || n > 64 << 20 || !letras(v)) return false;
    Memoria m = { d, (int64_t)n, 0 };
    uint8_t *b = av_malloc(4096);
    AVIOContext *io = b ? avio_alloc_context(b, 4096, 0, &m, lee_memoria, NULL, salta_memoria) : NULL;
    AVFormatContext *f = io ? avformat_alloc_context() : NULL;
    if (!f) { if (io) avio_context_free(&io); av_free(b); return false; }
    f->pb = io;
    AVDictionary *o = NULL;
    av_dict_set(&o, "format_whitelist", "srt,ass,webvtt,subviewer,subviewer1,microdvd,mpl2,jacosub,sami,realtext,vplayer,stl,pjs", 0);
    bool bien = false;
    AVCodecContext *c = NULL;
    AVPacket *p = av_packet_alloc();
    if (p && avformat_open_input(&f, NULL, NULL, &o) >= 0 && avformat_find_stream_info(f, NULL) >= 0 && f->nb_streams) {
        AVStream *s = f->streams[0];
        const AVCodec *k = avcodec_find_decoder(s->codecpar->codec_id);
        c = k ? avcodec_alloc_context3(k) : NULL;
        if (c && avcodec_parameters_to_context(c, s->codecpar) >= 0) {
            c->pkt_timebase = s->time_base;
            if (avcodec_open2(c, k, NULL) >= 0) {
                if (*donde) ass_free_track(*donde);
                *donde = pista_de(v, c);
                while (*donde && av_read_frame(f, p) >= 0) {
                    AVSubtitle t;
                    int hay = 0;
                    if (avcodec_decode_subtitle2(c, &t, &hay, p) >= 0 && hay) {
                        double ini = segundos(p->pts, s->time_base), dura = (double)p->duration * av_q2d(s->time_base);
                        for (unsigned i = 0; i < t.num_rects; i++)
                            if (t.rects[i]->ass) { ass_process_chunk(*donde, t.rects[i]->ass, (int)strlen(t.rects[i]->ass), (long long)(ini * 1000), (long long)(dura * 1000)); bien = true; }
                        avsubtitle_free(&t);
                    }
                    av_packet_unref(p);
                }
            }
        }
    }
    avcodec_free_context(&c);
    av_packet_free(&p);
    avformat_close_input(&f);
    av_dict_free(&o);
    av_freep(&io->buffer);
    avio_context_free(&io);
    return bien;
}

bool pacto_video_fuera(PactoVideo *v, const uint8_t *d, uint64_t n) { return v->ver_fuera = de_fuera(v, d, n, &v->fuera); }

static void quita_arriba(PactoVideo *v) {
    avcodec_free_context(&v->cs2);
    if (v->arriba) ass_free_track(v->arriba);
    v->arriba = NULL;
    v->is2 = -1;
    v->repasado2 = AV_NOPTS_VALUE;
}

// Lo que iba abajo pasa arriba; lo que tiene su propio sitio (un cartel) se queda en él.
static void sube(ASS_Track *t) {
    for (int i = 0; t && i < t->n_styles; i++)
        if (!(t->styles[i].Alignment & (VALIGN_TOP | VALIGN_CENTER))) t->styles[i].Alignment |= VALIGN_TOP;
}

// Unos segundos subtítulos, arriba, de otra pista de texto. -1 los quita.
bool pacto_video_arriba(PactoVideo *v, int32_t i) {
    quita_arriba(v);
    if (i < 0) return true;
    if (i >= (int32_t)v->f->nb_streams || i == v->is || v->f->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) return false;
    const AVCodecDescriptor *q = avcodec_descriptor_get(v->f->streams[i]->codecpar->codec_id);
    if (!q || !(q->props & AV_CODEC_PROP_TEXT_SUB) || !letras(v)) return false;
    v->cs2 = descifra(v, i, 1);
    v->arriba = v->cs2 ? pista_de(v, v->cs2) : NULL;
    if (!v->arriba) { quita_arriba(v); return false; }
    sube(v->arriba);
    v->is2 = i;
    return true;
}

// Lo mismo, de un fichero aparte.
bool pacto_video_fuera_arriba(PactoVideo *v, const uint8_t *d, uint64_t n) {
    quita_arriba(v);
    if (!de_fuera(v, d, n, &v->arriba)) { quita_arriba(v); return false; }
    sube(v->arriba);
    return true;
}

static inline uint32_t mezcla(uint32_t a, uint32_t b, unsigned k) {
    uint32_t rv = ((a & 0xFF00FF) * (255 - k) + (b & 0xFF00FF) * k + 0x800080) >> 8 & 0xFF00FF;
    uint32_t g = ((a & 0xFF00) * (255 - k) + (b & 0xFF00) * k + 0x8000) >> 8 & 0xFF00;
    return 0xFF000000u | rv | g;
}

static int giro_de(AVStream *s) {
    const AVPacketSideData *d = av_packet_side_data_get(s->codecpar->coded_side_data, s->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    if (!d || d->size < 9 * sizeof(int32_t)) return 0;
    double g = av_display_rotation_get((const int32_t *)(const void *)d->data);
    if (isnan(g)) return 0;
    return (((int)lround(-g / 90) % 4) + 4) % 4;
}

static bool es_hdr(const AVFrame *c) {
#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(8, 3, 100)
    return c->color_trc == AVCOL_TRC_SMPTE2084 || c->color_trc == AVCOL_TRC_ARIB_STD_B67;
#else
    (void)c;
    return false;
#endif
}

// Lo que decide cómo se pasa un HDR a una pantalla normal: su curva, sus colores y el brillo con el que se hizo.
static Tono tono_de(const AVFrame *c) {
    // En PQ, sin saber el brillo, se supondrían 10000 nits y saldría apagado: lo normal son 1000. En HLG no hace falta.
    Tono t = { c->color_trc, c->color_primaries, c->colorspace, c->color_range, 5, 1000, c->color_trc == AVCOL_TRC_SMPTE2084 ? 1000 : 0, 1 };
    if (t.espacio == AVCOL_SPC_RGB || t.espacio == AVCOL_SPC_UNSPECIFIED) t.espacio = AVCOL_SPC_BT2020_NCL;
    if (t.rango != AVCOL_RANGE_JPEG) t.rango = AVCOL_RANGE_MPEG;
    const AVFrameSideData *d = av_frame_get_side_data(c, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
    const AVMasteringDisplayMetadata *m = d ? (const AVMasteringDisplayMetadata *)(const void *)d->data : NULL;
    if (m && m->has_luminance && m->max_luminance.num > 0 && m->max_luminance.den > 0 && m->min_luminance.num >= 0 && m->min_luminance.den > 0) {
        t.min_n = m->min_luminance.num; t.min_d = m->min_luminance.den;
        t.max_n = m->max_luminance.num; t.max_d = m->max_luminance.den;
    }
    return t;
}

// 0 si lo que se ve no es HDR; 1 si vale la tabla de antes; 2 si hay que pedir otra.
int32_t pacto_video_hdr(PactoVideo *v) {
    if (!v->visto || !es_hdr(v->visto)) return 0;
    Tono t = tono_de(v->visto);
    return memcmp(&t, &v->tono, sizeof t) ? 2 : 1;
}

// Los colores de pantalla de 65 por 65 por 65 colores del HDR: primero cambia U, luego Y y al final V. El rojo, el verde y el
// azul van en un solo número, cada uno con 21 bits de sitio y un valor de 0 a 4080: así se mezclan los tres con una cuenta.
bool pacto_video_tabla(PactoVideo *v, uint64_t *tabla, uint64_t n) {
#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(8, 3, 100)
    if (!v->visto || !es_hdr(v->visto) || n < 65 * 65 * 65) return false;
    Tono t = tono_de(v->visto);
    AVFrame *a = av_frame_alloc(), *b = av_frame_alloc();
    SwsContext *s = sws_alloc_context();
    bool bien = a && b && s;
    if (bien) {
        a->width = b->width = 65; a->height = b->height = 65 * 65;
        a->format = AV_PIX_FMT_XV30LE; a->colorspace = t.espacio; a->color_range = t.rango;
        b->format = AV_PIX_FMT_RGBA64LE; b->colorspace = AVCOL_SPC_RGB; b->color_range = AVCOL_RANGE_JPEG;
        a->color_trc = t.trc; a->color_primaries = t.primarios;
        b->color_trc = AVCOL_TRC_BT709; b->color_primaries = AVCOL_PRI_BT709;
        bien = av_frame_get_buffer(a, 0) >= 0 && av_frame_get_buffer(b, 0) >= 0;
    }
    if (bien) {
        for (int i = 0; i < 65 * 65; i++) {
            uint32_t *l = (uint32_t *)(void *)(a->data[0] + (ptrdiff_t)i * a->linesize[0]);
            uint32_t cv = i / 65 * 16, cy = i % 65 * 16;
            for (uint32_t k = 0; k < 65; k++) l[k] = (cv > 1023 ? 1023 : cv) << 20 | (cy > 1023 ? 1023 : cy) << 10 | (k == 64 ? 1023 : k * 16);
        }
        AVMasteringDisplayMetadata *m = t.max_n ? av_mastering_display_metadata_create_side_data(a) : NULL;
        if (m) { m->min_luminance = av_make_q(t.min_n, t.min_d); m->max_luminance = av_make_q(t.max_n, t.max_d); m->has_luminance = 1; }
        s->flags = SWS_BICUBIC;
        bien = sws_scale_frame(s, b, a) >= 0;
    }
    for (int i = 0; bien && i < 65 * 65; i++) {
        const uint16_t *l = (const uint16_t *)(const void *)(b->data[0] + (ptrdiff_t)i * b->linesize[0]);
        for (int k = 0; k < 65; k++) {
            uint64_t c[3];
            for (int j = 0; j < 3; j++) c[j] = (l[k * 4 + j] * 4080u + 32767) / 65535;
            tabla[i * 65 + k] = c[0] << 42 | c[1] << 21 | c[2];
        }
    }
    if (bien) v->tono = t;
    sws_free_context(&s);
    av_frame_free(&a);
    av_frame_free(&b);
    return bien;
#else
    (void)v; (void)tabla; (void)n;
    return false;
#endif
}

// Pasa un cuadro a an por al píxeles.
static bool convierte(PactoVideo *v, AVFrame *c, uint32_t *px, int32_t paso, int32_t an, int32_t al) {
#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(8, 3, 100)
    // Esta manera reparte el trabajo entre núcleos y pasa el HDR a los colores de una pantalla normal.
    if (!v->sws) {
        v->sws = sws_alloc_context();
        if (!v->sws) return false;
        v->sws->flags = SWS_BICUBIC;
    }
    // Sin decirlo, los vídeos en alta definición salen con los colores de la televisión antigua.
    if (c->colorspace == AVCOL_SPC_UNSPECIFIED) c->colorspace = c->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    if (c->colorspace == AVCOL_SPC_RGB) c->color_range = AVCOL_RANGE_JPEG;
    AVFrame *d = av_frame_alloc();
    if (!d) return false;
    d->width = an; d->height = al; d->format = AV_PIX_FMT_BGRA;
    d->data[0] = (uint8_t *)px; d->linesize[0] = paso * 4;
    d->colorspace = AVCOL_SPC_RGB; d->color_range = AVCOL_RANGE_JPEG;
    // El HDR sale como viene, con diez bits por color (V, Y y U): los de la pantalla los pone quien pinta, con pacto_video_tabla.
    if (es_hdr(c)) {
        d->format = AV_PIX_FMT_XV30LE;
        d->colorspace = tono_de(c).espacio; d->color_range = tono_de(c).rango;
    }
    // Cuatro hilos bastan para 4K a 60 cuadros por segundo; con uno por núcleo se gasta más en repartir que en pintar. El HDR,
    // con diez bits por color, cuesta el doble.
    v->sws->threads = es_hdr(c) && av_cpu_count() >= 8 ? 8 : 4;
    d->color_trc = c->color_trc;
    d->color_primaries = c->color_primaries;
    bool bien = sws_scale_frame(v->sws, d, c) >= 0;
    av_frame_free(&d);
    return bien;
#else
    v->sws = sws_getCachedContext(v->sws, c->width, c->height, c->format, an, al, AV_PIX_FMT_BGRA, SWS_BICUBIC, NULL, NULL, NULL);
    if (!v->sws) return false;
    int e = c->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : c->colorspace == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020
        : c->colorspace == AVCOL_SPC_UNSPECIFIED && c->height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601;
    sws_setColorspaceDetails(v->sws, sws_getCoefficients(e), c->color_range == AVCOL_RANGE_JPEG, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    uint8_t *d[4] = { (uint8_t *)px };
    int pasos[4] = { paso * 4 };
    return sws_scale(v->sws, (const uint8_t *const *)c->data, c->linesize, 0, c->height, d, pasos) > 0;
#endif
}

// Elige qué parte del cuadro se enseña, a lo ancho y a lo alto, desde su centro: 1 es entero.
void pacto_video_recorta(PactoVideo *v, double an, double al) {
    v->ver_an = an > 0.05 && an < 0.999 ? an : 0;
    v->ver_al = al > 0.05 && al < 0.999 ? al : 0;
}

// El cuadro que se está viendo, con los bordes quitados si se ha pedido.
static bool convierte_visto(PactoVideo *v, uint32_t *px, int32_t paso, int32_t an, int32_t al) {
    if (!v->ver_an && !v->ver_al) return convierte(v, v->visto, px, paso, an, al);
    AVFrame *c = av_frame_clone(v->visto);
    if (!c) return false;
    double fan = v->giro & 1 ? v->ver_al : v->ver_an, fal = v->giro & 1 ? v->ver_an : v->ver_al;
    // Los bordes, en múltiplos de cuatro: hay formatos que guardan un color cada cuatro píxeles.
    if (fan) c->crop_left = c->crop_right = (size_t)(c->width * (1 - fan) / 2) & ~(size_t)3;
    if (fal) c->crop_top = c->crop_bottom = (size_t)(c->height * (1 - fal) / 2) & ~(size_t)3;
    bool bien = av_frame_apply_cropping(c, AV_FRAME_CROP_UNALIGNED) >= 0 && convierte(v, c, px, paso, an, al);
    av_frame_free(&c);
    return bien;
}

// Pinta el cuadro que se está viendo en la caja (x, y, an, al) de un lienzo de `lan` por `lal` píxeles.
bool pacto_video_pinta(PactoVideo *v, uint32_t *px, uint64_t n, int32_t lan, int32_t lal, int32_t x, int32_t y, int32_t an, int32_t al) {
    if (!v->visto || an < 2 || al < 2 || x < 0 || y < 0 || lan <= 0 || lal <= 0 || an > lan - x || al > lal - y || n < (uint64_t)lan * (uint64_t)lal) return false;
    uint32_t *sale = px + (int64_t)y * lan + x;
    if (!v->giro) return convierte_visto(v, sale, lan, an, al);
    // Girado: primero de pie en un papel aparte, y luego se copia dándole la vuelta.
    int pan = v->giro & 1 ? al : an, pal = v->giro & 1 ? an : al;
    int64_t hace = (int64_t)pan * pal;
    if (hace > v->papel_n) {
        av_free(v->papel);
        v->papel = av_malloc((size_t)hace * 4);
        v->papel_n = v->papel ? hace : 0;
        if (!v->papel) return false;
    }
    if (!convierte_visto(v, v->papel, pan, pan, pal)) return false;
    for (int f = 0; f < al; f++) {
        uint32_t *l = sale + (int64_t)f * lan;
        for (int k = 0; k < an; k++) {
            int ox = v->giro == 1 ? f : v->giro == 2 ? an - 1 - k : al - 1 - f;
            int oy = v->giro == 1 ? an - 1 - k : v->giro == 2 ? al - 1 - f : k;
            l[k] = v->papel[(int64_t)oy * pan + ox];
        }
    }
    return true;
}

static void pinta_letras(ASS_Renderer *p, ASS_Track *pista, uint32_t *px, int lan, int an, int al, double t, double tamano) {
    ass_set_frame_size(p, an, al);
    ass_set_font_scale(p, tamano);
    for (ASS_Image *i = ass_render_frame(p, pista, (long long)(t * 1000), NULL); i; i = i->next) {
        uint32_t color = i->color >> 8;
        unsigned opaco = 255 - (i->color & 255);
        for (int f = 0; f < i->h; f++) {
            int fy = i->dst_y + f;
            if (fy < 0 || fy >= al) continue;
            uint32_t *l = px + (int64_t)fy * lan;
            for (int k = 0; k < i->w; k++) {
                int fx = i->dst_x + k;
                unsigned m = i->bitmap[f * i->stride + k] * opaco / 255;
                if (m && fx >= 0 && fx < an) l[fx] = mezcla(l[fx], color, m);
            }
        }
    }
}

// Pinta los subtítulos del segundo t sobre esa misma caja. `tamano` agranda la letra; 1 es lo normal.
void pacto_video_subtitula(PactoVideo *v, uint32_t *px, uint64_t n, int32_t lan, int32_t lal, int32_t x, int32_t y, int32_t an, int32_t al, double t, double tamano) {
    if (an < 2 || al < 2 || x < 0 || y < 0 || lan <= 0 || lal <= 0 || an > lan - x || al > lal - y || n < (uint64_t)lan * (uint64_t)lal) return;
    ASS_Track *pista = v->ver_fuera ? v->fuera : v->is >= 0 ? v->pista : NULL;
    px += (int64_t)y * lan + x;
    if (pista && v->pinta) pinta_letras(v->pinta, pista, px, lan, an, al, t, tamano);
    if (v->arriba && v->pinta2) pinta_letras(v->pinta2, v->arriba, px, lan, an, al, t, tamano);
    while (v->hay_dibujos && v->dibujos[0].fin <= t) quita_dibujo(v, 0);
    if (!v->ver_fuera && v->hay_dibujos && t >= v->dibujos[0].ini) {
        const Dibujo *d = &v->dibujos[0];
        int da = d->an > 0 ? d->an : v->cv ? v->cv->width : an, dl = d->al > 0 ? d->al : v->cv ? v->cv->height : al;
        for (unsigned i = 0; i < d->s.num_rects; i++) {
            AVSubtitleRect *r = d->s.rects[i];
            if (r->type != SUBTITLE_BITMAP || r->w <= 0 || r->h <= 0 || !r->data[0] || !r->data[1]) continue;
            const uint32_t *paleta = (const uint32_t *)(void *)r->data[1];
            int x0 = (int)((int64_t)r->x * an / da), x1 = (int)((int64_t)(r->x + r->w) * an / da);
            int y0 = (int)((int64_t)r->y * al / dl), y1 = (int)((int64_t)(r->y + r->h) * al / dl);
            for (int f = y0 < 0 ? 0 : y0; f < y1 && f < al; f++) {
                int o = (int)((int64_t)(f - y0) * r->h / (y1 - y0));
                uint32_t *l = px + (int64_t)f * lan;
                for (int k = x0 < 0 ? 0 : x0; k < x1 && k < an; k++) {
                    uint32_t c = paleta[r->data[0][o * r->linesize[0] + (int64_t)(k - x0) * r->w / (x1 - x0)]];
                    if (c >> 24) l[k] = mezcla(l[k], c, c >> 24);
                }
            }
        }
    }
}
