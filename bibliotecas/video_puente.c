// FFmpeg y libass para bibliotecas/video.pacto: abre un vídeo, da sus cuadros y su sonido en orden, y pinta un cuadro con
// sus subtítulos sobre un lienzo de píxeles. Todo va en el hilo que llama, salvo los hilos propios de FFmpeg.
#include <ass/ass.h>
#include <errno.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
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
    // El sonido a 48000 Hz y estéreo, a la espera de que lo recojan.
    SwrContext *swr;
    AVChannelLayout canales;
    int swr_f, swr_hz;
    int16_t *son;
    int64_t son_n;
    double son_t;       // el segundo del primero de `son`; NAN si no hay
    double desde;       // tras un salto, lo de antes de este segundo se tira
    bool fin_leer, fin_v, fin_a;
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
    AVSubtitle dibujo;
    bool con_dibujo;
    double dib_ini, dib_fin;
    int dib_an, dib_al;
    char texto[512];
} PactoVideo;

static void callado(void *d, int nivel, const char *f, va_list a) { (void)nivel; (void)f; (void)a; (void)d; }

static double segundos(int64_t t, AVRational b) { return t == AV_NOPTS_VALUE ? NAN : (double)t * av_q2d(b); }

static double inicio(PactoVideo *v) { return v->f->start_time == AV_NOPTS_VALUE ? 0 : (double)v->f->start_time / AV_TIME_BASE; }

static void vacia_cola(PactoVideo *v) {
    for (int i = 0; i < v->hay; i++) av_frame_free(&v->cola[i]);
    v->hay = 0;
}

static void quita_dibujo(PactoVideo *v) {
    if (v->con_dibujo) avsubtitle_free(&v->dibujo);
    v->con_dibujo = false;
}

void pacto_video_cierra(PactoVideo *v) {
    if (!v) return;
    vacia_cola(v);
    quita_dibujo(v);
    av_frame_free(&v->visto);
    av_frame_free(&v->cuadro);
    av_packet_free(&v->p);
    avcodec_free_context(&v->cv);
    avcodec_free_context(&v->ca);
    avcodec_free_context(&v->cs);
    swr_free(&v->swr);
    av_channel_layout_uninit(&v->canales);
    sws_freeContext(v->sws);
    if (v->pista) ass_free_track(v->pista);
    if (v->fuera) ass_free_track(v->fuera);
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
    quita_dibujo(v);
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
    v->iv = v->ia = v->is = -1;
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

// La clase de una pista: 0 otra cosa, 1 vídeo, 2 sonido, 3 subtítulos. `puesta` dice si es la elegida.
int32_t pacto_video_pista(PactoVideo *v, int32_t i, int32_t *puesta) {
    *puesta = 0;
    if (i < 0 || i >= (int32_t)v->f->nb_streams) return 0;
    AVStream *s = v->f->streams[i];
    *puesta = i == v->iv || i == v->ia || (i == v->is && !v->ver_fuera);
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
        quita_dibujo(v);
        if (s.num_rects) {
            v->dibujo = s;
            v->con_dibujo = true;
            v->dib_ini = t; v->dib_fin = fin;
            v->dib_an = v->cs->width; v->dib_al = v->cs->height;
            return;
        }
    }
    avsubtitle_free(&s);
}

// Hace un poco de trabajo: da 0 si no había nada que hacer (las colas están llenas), 1 si ha avanzado y 2 si se acabó.
int32_t pacto_video_anda(PactoVideo *v) {
    if (v->cv && !v->fin_v && v->hay < COLA) {
        int r = avcodec_receive_frame(v->cv, v->cuadro);
        if (r == 0) {
            AVStream *s = v->f->streams[v->iv];
            double t = segundos(v->cuadro->best_effort_timestamp, s->time_base) - inicio(v);
            double dura = v->cuadro->duration > 0 ? (double)v->cuadro->duration * av_q2d(s->time_base) : 0.02;
            // Tras un salto, lo de antes solo hacía falta para descifrar lo siguiente.
            if (!isnan(v->desde) && !isnan(t) && t + dura <= v->desde) { av_frame_unref(v->cuadro); return 1; }
            AVFrame *c = av_frame_alloc();
            if (!c) return 2;
            av_frame_move_ref(c, v->cuadro);
            v->cola[v->hay++] = c;
            return 1;
        }
        if (r == AVERROR_EOF) v->fin_v = true;
    }
    if (v->ca && !v->fin_a && v->son_n < SITIO - 48000) {
        int r = avcodec_receive_frame(v->ca, v->cuadro);
        if (r == 0) { guarda_sonido(v, v->cuadro); av_frame_unref(v->cuadro); return 1; }
        if (r == AVERROR_EOF) v->fin_a = true;
    }
    if (v->fin_v && v->fin_a) return 2;
    if (v->fin_leer) return 0;
    // Con sitio para una de las dos colas se sigue leyendo solo si la otra no está a rebosar.
    if ((v->cv && v->hay >= COLA) || (v->ca && v->son_n >= SITIO - 48000)) return 0;
    int r = av_read_frame(v->f, v->p);
    if (r < 0) {
        v->fin_leer = true;
        if (v->cv) avcodec_send_packet(v->cv, NULL);
        if (v->ca) avcodec_send_packet(v->ca, NULL);
        return 1;
    }
    if (v->p->stream_index == v->iv && v->cv) avcodec_send_packet(v->cv, v->p);
    else if (v->p->stream_index == v->ia && v->ca) avcodec_send_packet(v->ca, v->p);
    else if (v->p->stream_index == v->is && v->cs) lee_subtitulo(v);
    av_packet_unref(v->p);
    return 1;
}

int32_t pacto_video_en_cola(PactoVideo *v) { return v->hay; }

// El segundo en el que va el cuadro i de la cola; el -1 es el que se está viendo. NAN si no hay.
double pacto_video_cuando(PactoVideo *v, int32_t i) {
    AVFrame *c = i < 0 ? v->visto : i < v->hay ? v->cola[i] : NULL;
    return c ? segundos(c->best_effort_timestamp, v->f->streams[v->iv]->time_base) - inicio(v) : NAN;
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

bool pacto_video_salta(PactoVideo *v, double t) {
    if (t < 0) t = 0;
    int64_t a = (int64_t)((t + inicio(v)) * AV_TIME_BASE);
    if (avformat_seek_file(v->f, -1, INT64_MIN, a, a, 0) < 0 && av_seek_frame(v->f, -1, a, AVSEEK_FLAG_BACKWARD) < 0) return false;
    if (v->cv) avcodec_flush_buffers(v->cv);
    if (v->ca) avcodec_flush_buffers(v->ca);
    if (v->cs) avcodec_flush_buffers(v->cs);
    swr_free(&v->swr);
    vacia_cola(v);
    quita_dibujo(v);
    v->son_n = 0;
    v->son_t = NAN;
    v->desde = t;
    v->fin_leer = false;
    v->fin_v = v->iv < 0;
    v->fin_a = v->ia < 0;
    return true;
}

// Los subtítulos de un fichero aparte (.srt, .ass…).
bool pacto_video_fuera(PactoVideo *v, const uint8_t *ruta) {
    size_t n = strlen((const char *)ruta);
    char *r = malloc(n + 6);
    if (!r || !letras(v)) { free(r); return false; }
    memcpy(r, "file:", 5);
    memcpy(r + 5, ruta, n + 1);
    AVFormatContext *f = NULL;
    AVDictionary *o = NULL;
    av_dict_set(&o, "protocol_whitelist", "file", 0);
    av_dict_set(&o, "format_whitelist", "srt,ass,webvtt,subviewer,subviewer1,microdvd,mpl2,jacosub,sami,realtext,vplayer,stl,pjs", 0);
    bool bien = false;
    AVCodecContext *c = NULL;
    AVPacket *p = av_packet_alloc();
    if (p && avformat_open_input(&f, r, NULL, &o) >= 0 && avformat_find_stream_info(f, NULL) >= 0 && f->nb_streams) {
        AVStream *s = f->streams[0];
        const AVCodec *k = avcodec_find_decoder(s->codecpar->codec_id);
        c = k ? avcodec_alloc_context3(k) : NULL;
        if (c && avcodec_parameters_to_context(c, s->codecpar) >= 0) {
            c->pkt_timebase = s->time_base;
            if (avcodec_open2(c, k, NULL) >= 0) {
                if (v->fuera) ass_free_track(v->fuera);
                v->fuera = pista_de(v, c);
                while (v->fuera && av_read_frame(f, p) >= 0) {
                    AVSubtitle t;
                    int hay = 0;
                    if (avcodec_decode_subtitle2(c, &t, &hay, p) >= 0 && hay) {
                        double ini = segundos(p->pts, s->time_base), dura = (double)p->duration * av_q2d(s->time_base);
                        for (unsigned i = 0; i < t.num_rects; i++)
                            if (t.rects[i]->ass) { ass_process_chunk(v->fuera, t.rects[i]->ass, (int)strlen(t.rects[i]->ass), (long long)(ini * 1000), (long long)(dura * 1000)); bien = true; }
                        avsubtitle_free(&t);
                    }
                    av_packet_unref(p);
                }
            }
        }
    }
    v->ver_fuera = bien;
    avcodec_free_context(&c);
    av_packet_free(&p);
    avformat_close_input(&f);
    av_dict_free(&o);
    free(r);
    return bien;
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

// Pasa un cuadro a an por al píxeles.
static bool convierte(PactoVideo *v, AVFrame *c, uint32_t *px, int32_t paso, int32_t an, int32_t al) {
#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(8, 3, 100)
    // Esta manera reparte el trabajo entre núcleos y pasa el HDR a los colores de una pantalla normal.
    if (!v->sws) {
        v->sws = sws_alloc_context();
        if (!v->sws) return false;
        v->sws->threads = 0;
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
    // Solo se cambian los colores si vienen de HDR; los demás se dejan como están.
    bool hdr = c->color_trc == AVCOL_TRC_SMPTE2084 || c->color_trc == AVCOL_TRC_ARIB_STD_B67;
    d->color_trc = hdr ? AVCOL_TRC_BT709 : c->color_trc;
    d->color_primaries = hdr ? AVCOL_PRI_BT709 : c->color_primaries;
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

// Pinta el cuadro que se está viendo en la caja (x, y, an, al) de un lienzo de `lan` por `lal` píxeles.
bool pacto_video_pinta(PactoVideo *v, uint32_t *px, uint64_t n, int32_t lan, int32_t lal, int32_t x, int32_t y, int32_t an, int32_t al) {
    if (!v->visto || an < 2 || al < 2 || x < 0 || y < 0 || lan <= 0 || lal <= 0 || an > lan - x || al > lal - y || n < (uint64_t)lan * (uint64_t)lal) return false;
    uint32_t *sale = px + (int64_t)y * lan + x;
    if (!v->giro) return convierte(v, v->visto, sale, lan, an, al);
    // Girado: primero de pie en un papel aparte, y luego se copia dándole la vuelta.
    int pan = v->giro & 1 ? al : an, pal = v->giro & 1 ? an : al;
    int64_t hace = (int64_t)pan * pal;
    if (hace > v->papel_n) {
        av_free(v->papel);
        v->papel = av_malloc((size_t)hace * 4);
        v->papel_n = v->papel ? hace : 0;
        if (!v->papel) return false;
    }
    if (!convierte(v, v->visto, v->papel, pan, pan, pal)) return false;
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

// Pinta los subtítulos del segundo t sobre esa misma caja. `tamano` agranda la letra; 1 es lo normal.
void pacto_video_subtitula(PactoVideo *v, uint32_t *px, uint64_t n, int32_t lan, int32_t lal, int32_t x, int32_t y, int32_t an, int32_t al, double t, double tamano) {
    if (an < 2 || al < 2 || x < 0 || y < 0 || lan <= 0 || lal <= 0 || an > lan - x || al > lal - y || n < (uint64_t)lan * (uint64_t)lal) return;
    ASS_Track *pista = v->ver_fuera ? v->fuera : v->is >= 0 ? v->pista : NULL;
    if (pista && v->pinta) {
        ass_set_frame_size(v->pinta, an, al);
        ass_set_font_scale(v->pinta, tamano);
        for (ASS_Image *i = ass_render_frame(v->pinta, pista, (long long)(t * 1000), NULL); i; i = i->next) {
            uint32_t color = i->color >> 8;
            unsigned opaco = 255 - (i->color & 255);
            for (int f = 0; f < i->h; f++) {
                int fy = i->dst_y + f;
                if (fy < 0 || fy >= al) continue;
                uint32_t *l = px + (int64_t)(y + fy) * lan + x;
                for (int k = 0; k < i->w; k++) {
                    int fx = i->dst_x + k;
                    unsigned m = i->bitmap[f * i->stride + k] * opaco / 255;
                    if (m && fx >= 0 && fx < an) l[fx] = mezcla(l[fx], color, m);
                }
            }
        }
    }
    if (!v->ver_fuera && v->con_dibujo && t >= v->dib_ini && t < v->dib_fin) {
        int da = v->dib_an > 0 ? v->dib_an : v->cv ? v->cv->width : an, dl = v->dib_al > 0 ? v->dib_al : v->cv ? v->cv->height : al;
        for (unsigned i = 0; i < v->dibujo.num_rects; i++) {
            AVSubtitleRect *r = v->dibujo.rects[i];
            if (r->type != SUBTITLE_BITMAP || r->w <= 0 || r->h <= 0 || !r->data[0] || !r->data[1]) continue;
            const uint32_t *paleta = (const uint32_t *)(void *)r->data[1];
            int x0 = (int)((int64_t)r->x * an / da), x1 = (int)((int64_t)(r->x + r->w) * an / da);
            int y0 = (int)((int64_t)r->y * al / dl), y1 = (int)((int64_t)(r->y + r->h) * al / dl);
            for (int f = y0 < 0 ? 0 : y0; f < y1 && f < al; f++) {
                int o = (int)((int64_t)(f - y0) * r->h / (y1 - y0));
                uint32_t *l = px + (int64_t)(y + f) * lan + x;
                for (int k = x0 < 0 ? 0 : x0; k < x1 && k < an; k++) {
                    uint32_t c = paleta[r->data[0][o * r->linesize[0] + (int64_t)(k - x0) * r->w / (x1 - x0)]];
                    if (c >> 24) l[k] = mezcla(l[k], c, c >> 24);
                }
            }
        }
    }
}
