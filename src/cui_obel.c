/* Obel Mono, the opt-in monospace face (SIL OFL 1.1; data in cui_font_obel.c). Linked only by an app that calls it. */
#include "cui_internal.h"

#ifndef CUI_NO_DEFAULT_FONTS

#define CUI__EMBEDDED(n) extern const unsigned char n[]; extern const unsigned int n##_size, n##_packed;
CUI__EMBEDDED(cui_font_obel_regular)
CUI__EMBEDDED(cui_font_obel_bold)
CUI__EMBEDDED(cui_font_obel_italic)
CUI__EMBEDDED(cui_font_obel_bold_italic)

cui_font cui_font_load_obel_mono(cui_ctx *ui, int style) {
    if (!ui || style < 0 || style > 3) return -1;
    const unsigned char *data[4] = { cui_font_obel_regular, cui_font_obel_bold, cui_font_obel_italic, cui_font_obel_bold_italic };
    unsigned size[4] = { cui_font_obel_regular_size, cui_font_obel_bold_size, cui_font_obel_italic_size, cui_font_obel_bold_italic_size };
    unsigned packed[4] = { cui_font_obel_regular_packed, cui_font_obel_bold_packed, cui_font_obel_italic_packed, cui_font_obel_bold_italic_packed };
    unsigned char *buf = cui__alloc(ui, size[style]);
    if (!buf) return -1;
    cui_font f = -1;
    if (cui__inflate(data[style], packed[style], buf, size[style]) == size[style]) f = cui_font_load_memory(ui, buf, size[style], false);
    if (f < 0) { cui__free(ui, buf); return -1; }
    cui__font_own(ui, f);                                           /* the buffer is freed with the context */
    cui_font_add_fallback(ui, f, CUI_FONT_BODY);                    /* what Obel lacks (outside Latin and Cyrillic): Inter, then the system's fonts */
    return f;
}

cui_font cui_font_use_obel_mono(cui_ctx *ui) {
    cui_font f = cui_font_load_obel_mono(ui, 0);
    if (f >= 0) cui_font_set_role(ui, CUI_FONT_MONO, f);
    return f;
}

#else

cui_font cui_font_load_obel_mono(cui_ctx *ui, int style) { (void)ui; (void)style; return -1; }
cui_font cui_font_use_obel_mono(cui_ctx *ui) { (void)ui; return -1; }

#endif
