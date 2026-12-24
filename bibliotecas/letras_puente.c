// Letras con FreeType y Fontconfig para bibliotecas/letras.pacto: busca un tipo por su nombre y dibuja sus caracteres.
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct PactoTipo {
    FT_Library lib;
    FT_Face cara;
    // Otros tipos, para los caracteres que a este le faltan.
    FT_Face otras[4];
    int cuantas, px;
} PactoTipo;

void pacto_letras_cierra(PactoTipo *t) {
    if (!t) return;
    for (int i = 0; i < t->cuantas; i++) FT_Done_Face(t->otras[i]);
    if (t->cara) FT_Done_Face(t->cara);
    if (t->lib) FT_Done_FreeType(t->lib);
    free(t);
}

PactoTipo *pacto_letras_abre(const uint8_t *nombre, int32_t px) {
    PactoTipo *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    FcPattern *p = FcNameParse(nombre), *q = NULL;
    FcResult r;
    if (p) {
        FcConfigSubstitute(NULL, p, FcMatchPattern);
        FcDefaultSubstitute(p);
        q = FcFontMatch(NULL, p, &r);
    }
    FcChar8 *ruta = NULL;
    int cual = 0;
    int bien = q && FcPatternGetString(q, FC_FILE, 0, &ruta) == FcResultMatch;
    if (bien) FcPatternGetInteger(q, FC_INDEX, 0, &cual);
    bien = bien && FT_Init_FreeType(&t->lib) == 0 && FT_New_Face(t->lib, (const char *)ruta, cual, &t->cara) == 0
        && FT_Set_Pixel_Sizes(t->cara, 0, (FT_UInt)px) == 0;
    if (q) FcPatternDestroy(q);
    if (p) FcPatternDestroy(p);
    if (!bien) { pacto_letras_cierra(t); return NULL; }
    t->px = px;
    return t;
}

// d: lo que sube y lo que baja una línea, en píxeles.
void pacto_letras_altura(PactoTipo *t, int32_t *d) {
    d[0] = (int32_t)(t->cara->size->metrics.ascender >> 6);
    d[1] = (int32_t)(-t->cara->size->metrics.descender >> 6);
}

// Un tipo instalado que tenga este carácter. Se guardan hasta cuatro.
static FT_Face otra_cara(PactoTipo *t, uint32_t c) {
    for (int i = 0; i < t->cuantas; i++) if (FT_Get_Char_Index(t->otras[i], c)) return t->otras[i];
    if (t->cuantas == 4) return NULL;
    FcPattern *p = FcPatternCreate(), *q = NULL;
    FcCharSet *cs = FcCharSetCreate();
    FT_Face cara = NULL;
    if (p && cs && FcCharSetAddChar(cs, c)) {
        FcResult r;
        FcPatternAddCharSet(p, FC_CHARSET, cs);
        FcPatternAddString(p, FC_LANG, (const FcChar8 *)"ja");
        FcConfigSubstitute(NULL, p, FcMatchPattern);
        FcDefaultSubstitute(p);
        q = FcFontMatch(NULL, p, &r);
        FcChar8 *ruta = NULL;
        int cual = 0;
        if (q && FcPatternGetString(q, FC_FILE, 0, &ruta) == FcResultMatch) {
            FcPatternGetInteger(q, FC_INDEX, 0, &cual);
            if (FT_New_Face(t->lib, (const char *)ruta, cual, &cara) != 0) cara = NULL;
        }
    }
    if (q) FcPatternDestroy(q);
    if (cs) FcCharSetDestroy(cs);
    if (p) FcPatternDestroy(p);
    if (cara && (FT_Get_Char_Index(cara, c) == 0 || FT_Set_Pixel_Sizes(cara, 0, (FT_UInt)t->px) != 0)) { FT_Done_Face(cara); cara = NULL; }
    if (cara) t->otras[t->cuantas++] = cara;
    return cara;
}

// Dibuja un carácter en m (hasta 64 por 64, por filas). d: ancho, alto, izquierda, arriba y avance en 1/64 de píxel.
int32_t pacto_letras_dibuja(PactoTipo *t, uint32_t c, uint8_t *m, int32_t *d) {
    memset(d, 0, 5 * sizeof *d);
    FT_UInt g = FT_Get_Char_Index(t->cara, c);
    FT_Face cara = t->cara;
    if (g == 0 && c > 127) {
        FT_Face otra = otra_cara(t, c);
        if (otra) { cara = otra; g = FT_Get_Char_Index(cara, c); }
    }
    if (FT_Load_Glyph(cara, g, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT) != 0) return 0;
    FT_GlyphSlot s = cara->glyph;
    FT_Bitmap *b = &s->bitmap;
    int an = (int)b->width, al = (int)b->rows;
    if (an > 64) an = 64;
    if (al > 64) al = 64;
    if (b->pixel_mode != FT_PIXEL_MODE_GRAY) an = al = 0;
    for (int y = 0; y < al; y++) memcpy(m + y * an, b->buffer + y * b->pitch, (size_t)an);
    d[0] = an; d[1] = al; d[2] = s->bitmap_left; d[3] = s->bitmap_top; d[4] = (int32_t)s->advance.x;
    return g != 0;
}
