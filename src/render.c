/* render.c — предрендер спрайтов и покадровая композиция сцены.
 *
 * Все спрайты — 32-битные DIB-секции с предумноженной альфой; композиция
 * выполняется AlphaBlend в единый буфер окна и затем одним BitBlt в окно.
 * В кадровом цикле GDI-объекты не создаются и не удаляются.
 */
#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PI_F       3.14159265358979323846f
#define SCENE_W    900
#define SCENE_H    1000
#define PANEL_X    150
#define PANEL_Y    148
#define PANEL_S    600
#define PANEL_PAD  18
#define CELL_GAP   12
#define CELL_BASE  132   /* (600 - 2*18 - 3*12) / 4 */

#define PANEL_X2   (900 - 42 - 186)          /* левая панель счёта */
#define PANEL_X1   (PANEL_X2 - 14 - 186)     /* панель рекорда */
#define HUD_Y      22
#define HUD_W      186
#define HUD_H      74

#define C_BG_WARM     RGB(14, 12, 10)
#define C_BG_COLD     RGB(16, 19, 28)
#define C_PANEL       RGB(33, 29, 23)
#define C_CELL        RGB(42, 37, 29)
#define C_TEXT        RGB(239, 231, 218)
#define C_MUTED       RGB(155, 143, 125)
#define C_ACCENT      RGB(255, 180, 84)
#define C_TILE_DARK   RGB(111, 97, 82)
#define C_TILE_LIGHT  RGB(255, 248, 238)
#define C_GOLD        RGB(255, 215, 94)

#define ANIM_SLIDE   0.130
#define ANIM_POP     0.150
#define ANIM_SPAWN   0.170
#define ANIM_TOTAL   (ANIM_SLIDE + ANIM_SPAWN)

typedef struct {
    int       w, h;
    HDC       dc;
    HBITMAP   bmp;
    HGDIOBJ   old;
    uint32_t *px;
} Sprite;

typedef struct {
    Sprite  *spr;
    wchar_t  text[192];
    COLORREF color;
    int      px;
    HFONT    font;
} TextSlot;

typedef struct {
    float x, y, vx, vy, size, alpha;
} Dust;

typedef struct {
    float x, y, vx, vy, life, age, size;
} Particle;

struct Renderer {
    HWND hwnd;
    int  W, H;
    bool preview;
    bool show_hint;
    RECT viewport;

    HDC       dc;
    HBITMAP   bmp;
    HGDIOBJ   old_bmp;
    uint32_t *px;
    HDC       win_dc;

    float scale;
    int   amp;
    int   scene_w, scene_h, base_x, base_y;
    int   ox, oy;
    int   panel_px, panel_px_x, panel_px_y;
    int   cell_px, cell_gap_px, cell_pad_px;

    HFONT f_logo, f_sub, f_label, f_value, f_stats, f_status;
    HFONT f_banner, f_count, f_plus, f_hint, f_arrow;
    HFONT f_tile[4];

    Sprite *bg_warm, *bg_cold, *bg_comp;
    Sprite *panel, *hud_panel, *overlay_dark, *banner_bg;
    Sprite *tile[12];
    Sprite *glow2048, *glow_bg, *dust_spr, *spark;

    TextSlot t_logo, t_sub, t_lbl_score, t_lbl_best, t_score, t_best;
    TextSlot t_stats, t_status, t_hint, t_banner, t_count, t_plus, t_arrow;

    SceneInfo info;
    uint16_t  cells[GAME_CELLS];

    bool       anim;
    double     anim_t;
    double     anim_speed;
    MoveResult anim_res;
    Direction  anim_dir;

    bool   popup;
    double popup_t;
    int    popup_value;

    int    overlay;
    double overlay_t;
    int    prev_overlay;
    double prev_overlay_t;
    double overlay_fade;

    Particle parts[80];
    int      part_n;

    double time;
    float  bg_last;
    bool   bg_dirty;

    uint32_t rng;
    Dust     dust[40];
};

/* ---------- Утилиты ---------- */

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float smoothstepf(float a, float b, float x)
{
    float t = clampf((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static uint32_t rr_rand(Renderer *r)
{
    uint32_t x = r->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (!x)
        x = 0x1234567u;
    r->rng = x;
    return x;
}

static float rr_randf(Renderer *r)
{
    return (float)(rr_rand(r) & 0xFFFFFFu) / (float)0xFFFFFF;
}

/* src-over в предумноженном буфере; r,g,b — прямые компоненты 0..1. */
static inline void blend_px(uint32_t *p, float r, float g, float b, float a)
{
    if (a <= 0.001f)
        return;
    if (a > 1.0f)
        a = 1.0f;
    uint32_t d = *p;
    float dr = (float)((d >> 16) & 255u) / 255.0f;
    float dg = (float)((d >> 8) & 255u) / 255.0f;
    float db = (float)(d & 255u) / 255.0f;
    float da = (float)((d >> 24) & 255u) / 255.0f;
    float ia = 1.0f - a;
    float orr = r * a + dr * ia;
    float og = g * a + dg * ia;
    float ob = b * a + db * ia;
    float oa = a + da * ia;
    *p = ((uint32_t)(oa * 255.0f + 0.5f) << 24) |
         ((uint32_t)(orr * 255.0f + 0.5f) << 16) |
         ((uint32_t)(og * 255.0f + 0.5f) << 8) |
         (uint32_t)(ob * 255.0f + 0.5f);
}

static float round_cov(float px, float py, float x, float y,
                       float w, float h, float rad)
{
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hw = w * 0.5f - rad;
    float hh = h * 0.5f - rad;
    float qx = fabsf(px - cx) - hw;
    float qy = fabsf(py - cy) - hh;
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float m = qx > qy ? qx : qy;
    if (m > 0.0f)
        m = 0.0f;
    float d = sqrtf(ox * ox + oy * oy) + m - rad;
    return clampf(0.5f - d, 0.0f, 1.0f);
}

static float radial_cov(float dx, float dy, float radius, float power)
{
    float d = sqrtf(dx * dx + dy * dy) / radius;
    if (d >= 1.0f)
        return 0.0f;
    return powf(1.0f - d, power);
}

static void spr_free(Sprite *s)
{
    if (!s)
        return;
    if (s->dc) {
        if (s->old)
            SelectObject(s->dc, s->old);
        DeleteDC(s->dc);
    }
    if (s->bmp)
        DeleteObject(s->bmp);
    free(s);
}

static Sprite *spr_new(int w, int h)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    Sprite *s = (Sprite *)calloc(1, sizeof(Sprite));
    if (!s)
        return NULL;
    s->w = w;
    s->h = h;

    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    s->bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!s->bmp) {
        free(s);
        return NULL;
    }
    s->px = (uint32_t *)bits;
    s->dc = CreateCompatibleDC(NULL);
    if (!s->dc) {
        DeleteObject(s->bmp);
        free(s);
        return NULL;
    }
    s->old = SelectObject(s->dc, s->bmp);
    memset(s->px, 0, (size_t)w * (size_t)h * 4u);
    return s;
}

static void spr_round(Sprite *s, float x, float y, float w, float h,
                      float rad, COLORREF col, float alpha)
{
    int x0 = (int)floorf(x - 1.0f);
    int y0 = (int)floorf(y - 1.0f);
    int x1 = (int)ceilf(x + w + 1.0f);
    int y1 = (int)ceilf(y + h + 1.0f);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->w) x1 = s->w;
    if (y1 > s->h) y1 = s->h;
    float r = GetRValue(col) / 255.0f;
    float g = GetGValue(col) / 255.0f;
    float b = GetBValue(col) / 255.0f;
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            float cov = round_cov((float)px + 0.5f, (float)py + 0.5f,
                                  x, y, w, h, rad);
            if (cov > 0.0f)
                blend_px(&s->px[(size_t)py * (size_t)s->w + (size_t)px],
                         r, g, b, cov * alpha);
        }
    }
}

static void spr_ring(Sprite *s, float x, float y, float w, float h,
                     float rad, float thick, COLORREF col, float alpha)
{
    int x0 = (int)floorf(x - 2.0f);
    int y0 = (int)floorf(y - 2.0f);
    int x1 = (int)ceilf(x + w + 2.0f);
    int y1 = (int)ceilf(y + h + 2.0f);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->w) x1 = s->w;
    if (y1 > s->h) y1 = s->h;
    float r = GetRValue(col) / 255.0f;
    float g = GetGValue(col) / 255.0f;
    float b = GetBValue(col) / 255.0f;
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            float cx = x + w * 0.5f, cy = y + h * 0.5f;
            float hw = w * 0.5f - rad, hh = h * 0.5f - rad;
            float qx = fabsf((float)px + 0.5f - cx) - hw;
            float qy = fabsf((float)py + 0.5f - cy) - hh;
            float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            float m = qx > qy ? qx : qy;
            if (m > 0) m = 0;
            float d = sqrtf(ox * ox + oy * oy) + m - rad;
            float cov = clampf(0.5f - (fabsf(d) - thick * 0.5f), 0.0f, 1.0f);
            if (cov > 0.0f)
                blend_px(&s->px[(size_t)py * (size_t)s->w + (size_t)px],
                         r, g, b, cov * alpha);
        }
    }
}

static void spr_radial(Sprite *s, float cx, float cy, float radius,
                       COLORREF col, float peak, float power)
{
    float r = GetRValue(col) / 255.0f;
    float g = GetGValue(col) / 255.0f;
    float b = GetBValue(col) / 255.0f;
    for (int py = 0; py < s->h; ++py) {
        float dy = (float)py + 0.5f - cy;
        for (int px = 0; px < s->w; ++px) {
            float dx = (float)px + 0.5f - cx;
            float cov = radial_cov(dx, dy, radius, power);
            if (cov > 0.0f)
                blend_px(&s->px[(size_t)py * (size_t)s->w + (size_t)px],
                         r, g, b, cov * peak);
        }
    }
}

static HFONT make_font(const wchar_t *face, int px, int weight)
{
    if (px < 5)
        px = 5;
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}

/* Текст в спрайт с альфой: рисуем белым по чёрному, яркость = покрытие,
 * затем перекрашиваем в нужный цвет и предумножаем. */
static Sprite *make_text_sprite(const wchar_t *text, HFONT font, COLORREF color)
{
    if (!text || !text[0] || !font)
        return NULL;

    int len = (int)wcslen(text);
    HDC tmp = CreateCompatibleDC(NULL);
    if (!tmp)
        return NULL;
    HGDIOBJ oldf = SelectObject(tmp, font);
    SIZE sz;
    sz.cx = 0;
    sz.cy = 0;
    GetTextExtentPoint32W(tmp, text, len, &sz);
    SelectObject(tmp, oldf);
    DeleteDC(tmp);

    int pad = 2;
    int w = sz.cx + pad * 2;
    int h = sz.cy + pad * 2;
    if (w < 1) w = 1;
    if (h < 1) h = 1;

    Sprite *scratch = spr_new(w, h);
    if (!scratch)
        return NULL;

    SetBkMode(scratch->dc, TRANSPARENT);
    SetTextColor(scratch->dc, RGB(255, 255, 255));
    oldf = SelectObject(scratch->dc, font);
    TextOutW(scratch->dc, pad, pad, text, len);
    SelectObject(scratch->dc, oldf);

    Sprite *out = spr_new(w, h);
    if (!out) {
        spr_free(scratch);
        return NULL;
    }

    int cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);
    for (int i = 0; i < w * h; ++i) {
        uint32_t p = scratch->px[i];
        int a = (int)((p >> 16) & 255u);
        if (a > 0) {
            uint32_t r = (uint32_t)(cr * a / 255);
            uint32_t g = (uint32_t)(cg * a / 255);
            uint32_t b = (uint32_t)(cb * a / 255);
            out->px[i] = ((uint32_t)a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    spr_free(scratch);
    return out;
}

static int tile_exp(uint16_t v)
{
    int e = 0;
    while (v > 1) {
        v = (uint16_t)(v >> 1);
        ++e;
    }
    return e;
}

/* ---------- Построение спрайтов ---------- */

static const COLORREF g_tile_color[12] = {
    RGB(0, 0, 0),
    RGB(236, 227, 211), RGB(234, 215, 178), RGB(244, 169, 94),
    RGB(242, 138, 68),  RGB(238, 106, 58),  RGB(230, 71, 46),
    RGB(237, 201, 99),  RGB(237, 194, 74),  RGB(240, 180, 41),
    RGB(245, 158, 11),  RGB(255, 215, 94)
};

static Sprite *make_tile_sprite(Renderer *r, int value)
{
    int S = r->cell_px;
    if (S < 2)
        S = 2;
    int e = tile_exp((uint16_t)value);
    int pad = (value >= 128) ? (int)(S * 0.30f) : (int)(S * 0.05f);
    if (pad < 1)
        pad = 1;
    int cw = S + pad * 2;

    Sprite *s = spr_new(cw, cw);
    if (!s)
        return NULL;

    COLORREF col = g_tile_color[e];
    int cr = GetRValue(col), cg = GetGValue(col), cb = GetBValue(col);

    if (value >= 128) {
        /* Мягкое тёплое свечение вокруг крупных плиток. */
        float peak = 0.26f + 0.03f * (float)(e - 7);
        spr_radial(s, (float)cw * 0.5f, (float)cw * 0.5f,
                   (float)S * 0.80f + (float)pad, col, peak, 2.4f);
    }

    /* Тело с лёгким вертикальным градиентом. */
    float rad = (float)S * 0.14f;
    if (rad < 1.0f) rad = 1.0f;
    for (int py = pad; py < pad + S; ++py) {
        float t = (float)(py - pad) / (float)S;
        float mix = 0.07f * (1.0f - t);
        float rr = ((float)cr * (1.0f - mix) + 255.0f * mix) / 255.0f;
        float gg = ((float)cg * (1.0f - mix) + 255.0f * mix) / 255.0f;
        float bb = ((float)cb * (1.0f - mix) + 255.0f * mix) / 255.0f;
        for (int px = pad; px < pad + S; ++px) {
            float cov = round_cov((float)px + 0.5f, (float)py + 0.5f,
                                  (float)pad, (float)pad, (float)S, (float)S, rad);
            if (cov > 0.0f)
                blend_px(&s->px[(size_t)py * (size_t)s->w + (size_t)px],
                         rr, gg, bb, cov);
        }
    }
    spr_ring(s, (float)pad, (float)pad, (float)S, (float)S, rad, 1.0f,
             RGB(255, 255, 255), 0.07f);

    /* Цифры. */
    int digits = value >= 1000 ? 4 : value >= 100 ? 3 : value >= 10 ? 2 : 1;
    int fi = digits - 1;
    if (fi > 3) fi = 3;
    if (fi < 0) fi = 0;
    HFONT font = r->f_tile[fi];
    COLORREF tcol = (value <= 4) ? C_TILE_DARK : C_TILE_LIGHT;

    wchar_t buf[8];
    wsprintfW(buf, L"%d", (int)value);
    HGDIOBJ oldf = SelectObject(s->dc, font);
    SetBkMode(s->dc, TRANSPARENT);
    SetTextColor(s->dc, tcol);
    SIZE ts;
    ts.cx = 0;
    ts.cy = 0;
    GetTextExtentPoint32W(s->dc, buf, (int)wcslen(buf), &ts);
    int tx = pad + (S - ts.cx) / 2;
    int ty = pad + (S - ts.cy) / 2;
    TextOutW(s->dc, tx, ty, buf, (int)wcslen(buf));
    SelectObject(s->dc, oldf);

    /* GDI не пишет альфу — восстанавливаем непрозрачность тела. */
    for (int py = pad; py < pad + S; ++py) {
        for (int px = pad; px < pad + S; ++px) {
            float cov = round_cov((float)px + 0.5f, (float)py + 0.5f,
                                  (float)pad, (float)pad, (float)S, (float)S, rad);
            if (cov > 0.5f)
                s->px[(size_t)py * (size_t)s->w + (size_t)px] |= 0xFF000000u;
        }
    }
    return s;
}

static void free_resources(Renderer *r);
static void slot_set(Renderer *r, TextSlot *t, const wchar_t *text,
                     HFONT font, int px, COLORREF color);
static void build_text_cache(Renderer *r);

static int ps(Renderer *r, int base)
{
    int v = (int)((float)base * r->scale + 0.5f);
    return v < 6 ? 6 : v;
}

static void compute_layout(Renderer *r)
{
    int vw = r->viewport.right - r->viewport.left;
    int vh = r->viewport.bottom - r->viewport.top;
    if (vw < 16) vw = 16;
    if (vh < 16) vh = 16;
    int mind = vw < vh ? vw : vh;

    float amp = 0.04f * (float)mind;
    float sx = ((float)vw - 2.0f * amp) / (float)SCENE_W;
    float sy = ((float)vh - 2.0f * amp) / (float)SCENE_H;
    float sc = sx < sy ? sx : sy;
    if (sc < 0.02f) sc = 0.02f;

    r->scale = sc;
    r->amp = (int)(amp + 0.5f);
    r->scene_w = (int)((float)SCENE_W * sc + 0.5f);
    r->scene_h = (int)((float)SCENE_H * sc + 0.5f);
    r->base_x = r->viewport.left + (vw - r->scene_w) / 2;
    r->base_y = r->viewport.top + (vh - r->scene_h) / 2;

    r->cell_gap_px = (int)((float)CELL_GAP * sc + 0.5f);
    if (r->cell_gap_px < 1) r->cell_gap_px = 1;
    r->cell_pad_px = (int)((float)PANEL_PAD * sc + 0.5f);
    if (r->cell_pad_px < 1) r->cell_pad_px = 1;
    r->panel_px = (int)((float)PANEL_S * sc + 0.5f);
    if (r->panel_px < 48) r->panel_px = 48;
    int inner = r->panel_px - 2 * r->cell_pad_px - 3 * r->cell_gap_px;
    if (inner < 8) inner = 8;
    r->cell_px = inner / 4;
    if (r->cell_px < 3) r->cell_px = 3;
    r->panel_px = 2 * r->cell_pad_px + 3 * r->cell_gap_px + 4 * r->cell_px;
    r->panel_px_x = (int)((float)PANEL_X * sc + 0.5f);
    r->panel_px_y = (int)((float)PANEL_Y * sc + 0.5f);
    r->ox = r->base_x;
    r->oy = r->base_y;
}

static void build_fonts(Renderer *r)
{
    r->f_logo   = make_font(L"Verdana", ps(r, 40), FW_BOLD);
    r->f_sub    = make_font(L"Verdana", ps(r, 23), FW_BOLD);
    r->f_label  = make_font(L"Tahoma",  ps(r, 13), FW_NORMAL);
    r->f_value  = make_font(L"Verdana", ps(r, 29), FW_BOLD);
    r->f_stats  = make_font(L"Tahoma",  ps(r, 17), FW_NORMAL);
    r->f_status = make_font(L"Verdana", ps(r, 16), FW_BOLD);
    r->f_banner = make_font(L"Verdana", ps(r, 56), FW_BOLD);
    r->f_count  = make_font(L"Verdana", ps(r, 25), FW_BOLD);
    r->f_plus   = make_font(L"Verdana", ps(r, 22), FW_BOLD);
    r->f_hint   = make_font(L"Tahoma",  ps(r, 13), FW_NORMAL);
    r->f_arrow  = make_font(L"Verdana", ps(r, 24), FW_BOLD);

    int s = r->cell_px;
    int d2 = (int)((float)s * 0.46f);
    int d3 = (int)((float)s * 0.37f);
    int d4 = (int)((float)s * 0.295f);
    if (d2 < 5) d2 = 5;
    if (d3 < 5) d3 = 5;
    if (d4 < 5) d4 = 5;
    r->f_tile[0] = make_font(L"Verdana", d2, FW_BOLD);
    r->f_tile[1] = make_font(L"Verdana", d2, FW_BOLD);
    r->f_tile[2] = make_font(L"Verdana", d3, FW_BOLD);
    r->f_tile[3] = make_font(L"Verdana", d4, FW_BOLD);
}

static void build_backgrounds(Renderer *r)
{
    for (int variant = 0; variant < 2; ++variant) {
        Sprite *s = spr_new(r->W, r->H);
        if (!s)
            continue;
        COLORREF base = variant ? C_BG_COLD : C_BG_WARM;
        float br = GetRValue(base);
        float bg = GetGValue(base);
        float bb = GetBValue(base);
        float halfW = (float)r->W * 0.5f;
        float halfH = (float)r->H * 0.5f;
        for (int y = 0; y < r->H; ++y) {
            float ny = ((float)y - halfH) / (halfH > 1.0f ? halfH : 1.0f);
            float vert = 1.0f + 0.05f * (1.0f - (float)y / (float)(r->H > 1 ? r->H : 2));
            for (int x = 0; x < r->W; ++x) {
                float nx = ((float)x - halfW) / (halfW > 1.0f ? halfW : 1.0f);
                float dd = sqrtf(nx * nx * 0.85f + ny * ny);
                float vig = smoothstepf(0.42f, 1.15f, dd);
                float f = (1.0f - 0.58f * vig) * vert;
                int dither = (int)((((uint32_t)x * 73856093u) ^
                                    ((uint32_t)y * 19349663u)) & 3u) - 1;
                int rr = (int)(br * f) + dither;
                int gg = (int)(bg * f) + dither;
                int bl = (int)(bb * f) + dither;
                if (rr < 0) rr = 0;
                if (gg < 0) gg = 0;
                if (bl < 0) bl = 0;
                if (rr > 255) rr = 255;
                if (gg > 255) gg = 255;
                if (bl > 255) bl = 255;
                s->px[(size_t)y * (size_t)r->W + (size_t)x] =
                    0xFF000000u | ((uint32_t)rr << 16) |
                    ((uint32_t)gg << 8) | (uint32_t)bl;
            }
        }
        if (variant)
            r->bg_cold = s;
        else
            r->bg_warm = s;
    }

    r->bg_comp = spr_new(r->W, r->H);
    if (r->bg_comp && r->bg_warm)
        BitBlt(r->bg_comp->dc, 0, 0, r->W, r->H, r->bg_warm->dc, 0, 0, SRCCOPY);
    r->bg_last = -1.0f;
    r->bg_dirty = true;
}

static void build_panels(Renderer *r)
{
    int P = r->panel_px;
    r->panel = spr_new(P, P);
    if (r->panel) {
        float rad = (float)P * 0.045f;
        if (rad < 3.0f) rad = 3.0f;
        spr_round(r->panel, 0.5f, 0.5f, (float)P - 1.0f, (float)P - 1.0f,
                  rad, C_PANEL, 1.0f);
        spr_ring(r->panel, 0.5f, 0.5f, (float)P - 1.0f, (float)P - 1.0f,
                 rad, 1.2f, RGB(255, 190, 110), 0.14f);
        float crad = (float)r->cell_px * 0.13f;
        if (crad < 1.5f) crad = 1.5f;
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                float x = (float)(r->cell_pad_px +
                                  col * (r->cell_px + r->cell_gap_px));
                float y = (float)(r->cell_pad_px +
                                  row * (r->cell_px + r->cell_gap_px));
                spr_round(r->panel, x, y, (float)r->cell_px,
                          (float)r->cell_px, crad, C_CELL, 1.0f);
            }
        }
    }

    int hw = (int)((float)HUD_W * r->scale + 0.5f);
    int hh = (int)((float)HUD_H * r->scale + 0.5f);
    if (hw < 24) hw = 24;
    if (hh < 16) hh = 16;
    r->hud_panel = spr_new(hw, hh);
    if (r->hud_panel) {
        float rad = (float)hh * 0.16f;
        spr_round(r->hud_panel, 0.5f, 0.5f, (float)hw - 1.0f, (float)hh - 1.0f,
                  rad, RGB(23, 20, 16), 1.0f);
        spr_ring(r->hud_panel, 0.5f, 0.5f, (float)hw - 1.0f, (float)hh - 1.0f,
                 rad, 1.0f, RGB(255, 190, 110), 0.10f);
    }

    r->overlay_dark = spr_new(P, P);
    if (r->overlay_dark) {
        float rad = (float)P * 0.045f;
        if (rad < 3.0f) rad = 3.0f;
        spr_round(r->overlay_dark, 0.5f, 0.5f, (float)P - 1.0f, (float)P - 1.0f,
                  rad, RGB(8, 6, 5), 1.0f);
    }

    int bw = (int)((float)P * 0.90f);
    int bh = (int)((float)P * 0.30f);
    if (bw < 32) bw = 32;
    if (bh < 20) bh = 20;
    r->banner_bg = spr_new(bw, bh);
    if (r->banner_bg) {
        float rad = (float)bh * 0.22f;
        spr_round(r->banner_bg, 0.5f, 0.5f, (float)bw - 1.0f, (float)bh - 1.0f,
                  rad, RGB(8, 6, 5), 1.0f);
    }
}

static void build_tiles(Renderer *r)
{
    for (int e = 1; e <= 11; ++e) {
        int value = 1 << e;
        r->tile[e] = make_tile_sprite(r, value);
    }

    int gs = (int)((float)r->cell_px * 2.6f);
    if (gs < 16) gs = 16;
    r->glow2048 = spr_new(gs, gs);
    if (r->glow2048)
        spr_radial(r->glow2048, (float)gs * 0.5f, (float)gs * 0.5f,
                   (float)gs * 0.5f, C_GOLD, 0.55f, 2.2f);

    int bs = (int)((float)r->panel_px * 1.9f);
    if (bs < 32) bs = 32;
    r->glow_bg = spr_new(bs, bs);
    if (r->glow_bg)
        spr_radial(r->glow_bg, (float)bs * 0.5f, (float)bs * 0.5f,
                   (float)bs * 0.5f, C_ACCENT, 0.17f, 2.6f);

    r->dust_spr = spr_new(16, 16);
    if (r->dust_spr)
        spr_radial(r->dust_spr, 8.0f, 8.0f, 8.0f, RGB(255, 244, 224), 1.0f, 2.0f);

    r->spark = spr_new(12, 12);
    if (r->spark)
        spr_radial(r->spark, 6.0f, 6.0f, 6.0f, C_GOLD, 1.0f, 1.8f);
}

static void free_resources(Renderer *r)
{
    HFONT *fonts[] = {
        &r->f_logo, &r->f_sub, &r->f_label, &r->f_value, &r->f_stats,
        &r->f_status, &r->f_banner, &r->f_count, &r->f_plus, &r->f_hint,
        &r->f_arrow, &r->f_tile[0], &r->f_tile[1], &r->f_tile[2],
        &r->f_tile[3]
    };
    for (size_t i = 0; i < sizeof(fonts) / sizeof(fonts[0]); ++i) {
        if (*fonts[i]) {
            DeleteObject(*fonts[i]);
            *fonts[i] = NULL;
        }
    }

    TextSlot *slots[] = {
        &r->t_logo, &r->t_sub, &r->t_lbl_score, &r->t_lbl_best, &r->t_score,
        &r->t_best, &r->t_stats, &r->t_status, &r->t_hint, &r->t_banner,
        &r->t_count, &r->t_plus, &r->t_arrow
    };
    for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); ++i) {
        spr_free(slots[i]->spr);
        slots[i]->spr = NULL;
        slots[i]->text[0] = 0;
    }

    spr_free(r->bg_warm);   r->bg_warm = NULL;
    spr_free(r->bg_cold);   r->bg_cold = NULL;
    spr_free(r->bg_comp);   r->bg_comp = NULL;
    spr_free(r->panel);     r->panel = NULL;
    spr_free(r->hud_panel); r->hud_panel = NULL;
    spr_free(r->overlay_dark); r->overlay_dark = NULL;
    spr_free(r->banner_bg); r->banner_bg = NULL;
    for (int e = 0; e < 12; ++e) {
        spr_free(r->tile[e]);
        r->tile[e] = NULL;
    }
    spr_free(r->glow2048); r->glow2048 = NULL;
    spr_free(r->glow_bg);  r->glow_bg = NULL;
    spr_free(r->dust_spr); r->dust_spr = NULL;
    spr_free(r->spark);    r->spark = NULL;
}

static void build_resources(Renderer *r)
{
    compute_layout(r);
    build_fonts(r);
    build_backgrounds(r);
    build_panels(r);
    build_tiles(r);
    build_text_cache(r);
}

/* Заполняем кэш текстовых спрайтов заранее, чтобы число GDI-объектов
 * не менялось в процессе игры (счёт, статус, оверлеи). */
static void build_text_cache(Renderer *r)
{
    slot_set(r, &r->t_logo, L"2048", r->f_logo, ps(r, 40), C_ACCENT);
    slot_set(r, &r->t_sub, L"· АВТОИГРА", r->f_sub, ps(r, 23), C_MUTED);
    slot_set(r, &r->t_lbl_score, L"СЧЁТ", r->f_label, ps(r, 13), C_MUTED);
    slot_set(r, &r->t_lbl_best, L"РЕКОРД", r->f_label, ps(r, 13), C_MUTED);
    slot_set(r, &r->t_score, L"0", r->f_value, ps(r, 29), C_ACCENT);
    slot_set(r, &r->t_best, L"0", r->f_value, ps(r, 29), C_ACCENT);
    slot_set(r, &r->t_stats,
             L"Игра №1 · Победы: 0 · Лучшая плитка: 0 · Ходы: 0",
             r->f_stats, ps(r, 17), C_MUTED);
    slot_set(r, &r->t_status, L"ИИ думает...", r->f_status, ps(r, 16), C_ACCENT);
    slot_set(r, &r->t_hint, L"Любая клавиша или движение мыши — выход",
             r->f_hint, ps(r, 13), C_MUTED);
    slot_set(r, &r->t_banner, L"ПОБЕДА! 2048", r->f_banner, ps(r, 56), C_GOLD);
    slot_set(r, &r->t_count, L"Новая игра через 3…", r->f_count, ps(r, 25), C_TEXT);
    slot_set(r, &r->t_plus, L"+2", r->f_plus, ps(r, 22), C_ACCENT);
    slot_set(r, &r->t_arrow, L"→", r->f_arrow, ps(r, 24), C_ACCENT);
}

static void init_dust(Renderer *r)
{
    for (int i = 0; i < 40; ++i) {
        r->dust[i].x = rr_randf(r) * (float)r->W;
        r->dust[i].y = rr_randf(r) * (float)r->H;
        r->dust[i].vx = (rr_randf(r) - 0.5f) * 14.0f;
        r->dust[i].vy = (rr_randf(r) - 0.5f) * 10.0f - 2.0f;
        r->dust[i].size = 1.5f + rr_randf(r) * 3.0f;
        r->dust[i].alpha = 0.10f + rr_randf(r) * 0.15f;
    }
}

/* ---------- Отрисовка ---------- */

static int sx(const Renderer *r, float v)
{
    return r->ox + (int)(v * r->scale + 0.5f);
}

static int sy(const Renderer *r, float v)
{
    return r->oy + (int)(v * r->scale + 0.5f);
}

static int slen(const Renderer *r, float v)
{
    int x = (int)(v * r->scale + 0.5f);
    return x < 1 ? 1 : x;
}

static int cell_sx(const Renderer *r, int idx)
{
    int col = idx & 3;
    return r->ox + r->panel_px_x + r->cell_pad_px +
           col * (r->cell_px + r->cell_gap_px);
}

static int cell_sy(const Renderer *r, int idx)
{
    int row = idx >> 2;
    return r->oy + r->panel_px_y + r->cell_pad_px +
           row * (r->cell_px + r->cell_gap_px);
}

static void draw_spr(Renderer *r, Sprite *s, int x, int y, int w, int h, int alpha)
{
    if (!r->dc || !s || alpha <= 0)
        return;
    if (w <= 0) w = s->w;
    if (h <= 0) h = s->h;
    if (alpha > 255) alpha = 255;
    BLENDFUNCTION bf;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = (BYTE)alpha;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(r->dc, x, y, w, h, s->dc, 0, 0, s->w, s->h, bf);
}

static void slot_set(Renderer *r, TextSlot *t, const wchar_t *text,
                     HFONT font, int px, COLORREF color)
{
    (void)r;
    const wchar_t *txt = text ? text : L"";
    if (t->spr && t->font == font && t->color == color && t->px == px &&
        wcscmp(t->text, txt) == 0)
        return;

    spr_free(t->spr);
    t->spr = NULL;
    t->font = font;
    t->px = px;
    t->color = color;
    t->text[0] = 0;

    if (!txt[0] || !font)
        return;

    t->spr = make_text_sprite(txt, font, color);
    wcsncpy(t->text, txt, 191);
    t->text[191] = 0;
}

static void draw_slot_center(Renderer *r, TextSlot *t, int cx, int y, int alpha)
{
    if (!t->spr)
        return;
    draw_spr(r, t->spr, cx - t->spr->w / 2, y, 0, 0, alpha);
}

static void draw_tile(Renderer *r, int value, float cx, float cy,
                      float sc, float alpha)
{
    int e = tile_exp((uint16_t)value);
    if (e < 1 || e > 11 || !r->tile[e] || alpha <= 0.01f)
        return;
    Sprite *s = r->tile[e];

    if (value >= 2048 && r->glow2048) {
        float pulse = 0.34f + 0.22f * sinf(2.0f * PI_F * (float)r->time / 1.7f);
        int gs = (int)((float)r->glow2048->w * sc + 0.5f);
        int ga = (int)(pulse * alpha * 255.0f);
        draw_spr(r, r->glow2048, (int)(cx - (float)gs * 0.5f + 0.5f),
                 (int)(cy - (float)gs * 0.5f + 0.5f), gs, gs, ga);
    }

    int dw = (int)((float)s->w * sc + 0.5f);
    int dh = (int)((float)s->h * sc + 0.5f);
    int a = (int)(alpha * 255.0f + 0.5f);
    draw_spr(r, s, (int)(cx - (float)dw * 0.5f + 0.5f),
             (int)(cy - (float)dh * 0.5f + 0.5f), dw, dh, a);
}

static void update_bg(Renderer *r)
{
    if (!r->bg_comp || !r->bg_warm)
        return;
    float f = 0.5f + 0.5f * sinf(2.0f * PI_F * (float)r->time / 90.0f);
    if (!r->bg_dirty && fabsf(f - r->bg_last) < 0.004f)
        return;

    BitBlt(r->bg_comp->dc, 0, 0, r->W, r->H, r->bg_warm->dc, 0, 0, SRCCOPY);
    if (r->bg_cold) {
        BLENDFUNCTION bf;
        bf.BlendOp = AC_SRC_OVER;
        bf.BlendFlags = 0;
        bf.SourceConstantAlpha = (BYTE)(f * 255.0f + 0.5f);
        bf.AlphaFormat = 0;
        AlphaBlend(r->bg_comp->dc, 0, 0, r->W, r->H,
                   r->bg_cold->dc, 0, 0, r->W, r->H, bf);
    }
    r->bg_last = f;
    r->bg_dirty = false;
}

static void draw_dust(Renderer *r)
{
    if (!r->dust_spr)
        return;
    for (int i = 0; i < 40; ++i) {
        int px = (int)r->dust[i].x;
        int py = (int)r->dust[i].y;
        int sz = (int)(r->dust[i].size + 0.5f);
        if (sz < 1) sz = 1;
        draw_spr(r, r->dust_spr, px - sz / 2, py - sz / 2, sz, sz,
                 (int)(r->dust[i].alpha * 255.0f));
    }
}

static void update_origin(Renderer *r)
{
    int dx = (int)lroundf((float)r->amp *
                          sinf(2.0f * PI_F * (float)r->time / 41.0f));
    int dy = (int)lroundf((float)r->amp *
                          sinf(2.0f * PI_F * (float)r->time / 67.0f));
    int x = r->base_x + dx;
    int y = r->base_y + dy;
    RECT vp = r->viewport;
    if (x < vp.left) x = vp.left;
    if (y < vp.top) y = vp.top;
    if (x + r->scene_w > vp.right) x = vp.right - r->scene_w;
    if (y + r->scene_h > vp.bottom) y = vp.bottom - r->scene_h;
    r->ox = x;
    r->oy = y;
}

static void draw_hud(Renderer *r)
{
    const SceneInfo *in = &r->info;
    int cx = r->ox + r->scene_w / 2;

    slot_set(r, &r->t_logo, L"2048", r->f_logo, ps(r, 40), C_ACCENT);
    int lx = sx(r, 42.0f);
    int ly = sy(r, 22.0f);
    if (r->t_logo.spr)
        draw_spr(r, r->t_logo.spr, lx, ly, 0, 0, 255);

    slot_set(r, &r->t_sub, L"· АВТОИГРА", r->f_sub, ps(r, 23), C_MUTED);
    if (r->t_sub.spr && r->t_logo.spr) {
        int tx = lx + r->t_logo.spr->w + slen(r, 10.0f);
        int ty = ly + r->t_logo.spr->h - r->t_sub.spr->h - slen(r, 4.0f);
        draw_spr(r, r->t_sub.spr, tx, ty, 0, 0, 255);
    }

    int hw = r->hud_panel ? r->hud_panel->w : 0;
    int hh = r->hud_panel ? r->hud_panel->h : 0;
    int p1x = sx(r, (float)PANEL_X1);
    int p2x = sx(r, (float)PANEL_X2);
    int py = sy(r, (float)HUD_Y);
    if (r->hud_panel) {
        draw_spr(r, r->hud_panel, p1x, py, 0, 0, 255);
        draw_spr(r, r->hud_panel, p2x, py, 0, 0, 255);
    }

    slot_set(r, &r->t_lbl_score, L"СЧЁТ", r->f_label, ps(r, 13), C_MUTED);
    slot_set(r, &r->t_lbl_best, L"РЕКОРД", r->f_label, ps(r, 13), C_MUTED);
    if (r->t_lbl_score.spr)
        draw_spr(r, r->t_lbl_score.spr, p1x + slen(r, 14.0f),
                 py + slen(r, 10.0f), 0, 0, 255);
    if (r->t_lbl_best.spr)
        draw_spr(r, r->t_lbl_best.spr, p2x + slen(r, 14.0f),
                 py + slen(r, 10.0f), 0, 0, 255);

    wchar_t buf[256];
    wsprintfW(buf, L"%d", in->score);
    slot_set(r, &r->t_score, buf, r->f_value, ps(r, 29), C_ACCENT);
    if (r->t_score.spr)
        draw_spr(r, r->t_score.spr, p1x + hw - slen(r, 14.0f) - r->t_score.spr->w,
                 py + hh - r->t_score.spr->h - slen(r, 6.0f), 0, 0, 255);

    wsprintfW(buf, L"%d", in->best_score);
    slot_set(r, &r->t_best, buf, r->f_value, ps(r, 29), C_ACCENT);
    if (r->t_best.spr)
        draw_spr(r, r->t_best.spr, p2x + hw - slen(r, 14.0f) - r->t_best.spr->w,
                 py + hh - r->t_best.spr->h - slen(r, 6.0f), 0, 0, 255);

    wsprintfW(buf, L"Игра №%d · Победы: %d · Лучшая плитка: %d · Ходы: %d",
              in->game_no, in->wins, in->best_tile, in->moves);
    slot_set(r, &r->t_stats, buf, r->f_stats, ps(r, 17), C_MUTED);
    draw_slot_center(r, &r->t_stats, cx, sy(r, 776.0f), 255);

    if (r->show_hint) {
        slot_set(r, &r->t_hint, L"Любая клавиша или движение мыши — выход",
                 r->f_hint, ps(r, 13), C_MUTED);
        draw_slot_center(r, &r->t_hint, cx, sy(r, 906.0f), 150);
    }

    if (r->popup && r->popup_t < 0.6) {
        wsprintfW(buf, L"+%d", r->popup_value);
        slot_set(r, &r->t_plus, buf, r->f_plus, ps(r, 22), C_ACCENT);
        float pr = (float)(r->popup_t / 0.6);
        int a = (int)((1.0f - pr) * 255.0f);
        int yy = py + hh + slen(r, 4.0f) +
                 (int)(18.0f * pr * r->scale);
        if (r->t_plus.spr)
            draw_spr(r, r->t_plus.spr,
                     p1x + (hw - r->t_plus.spr->w) / 2, yy, 0, 0, a);
    }
}

static void draw_board(Renderer *r)
{
    float mul = 1.0f;
    if (r->overlay_fade > 0.0)
        mul = clampf(1.0f - (float)r->overlay_fade, 0.0f, 1.0f);

    if (!r->anim) {
        for (int i = 0; i < GAME_CELLS; ++i) {
            uint16_t v = r->cells[i];
            if (!v)
                continue;
            float cx = (float)cell_sx(r, i) + (float)r->cell_px * 0.5f;
            float cy = (float)cell_sy(r, i) + (float)r->cell_px * 0.5f;
            draw_tile(r, (int)v, cx, cy, 1.0f, mul);
        }
        return;
    }

    double speed = r->anim_speed > 0.01 ? r->anim_speed : 1.0;
    double slide = ANIM_SLIDE / speed;
    double pop = ANIM_POP / speed;
    double spawn = ANIM_SPAWN / speed;
    double t = r->anim_t;
    float p = (float)clampf((float)(t / slide), 0.0f, 1.0f);
    float e = 1.0f - powf(1.0f - p, 3.0f);

    const MoveResult *res = &r->anim_res;
    float half_cell = (float)r->cell_px * 0.5f;

    for (int i = 0; i < res->event_count; ++i) {
        const MoveEvent *ev = &res->events[i];
        float tcx = (float)cell_sx(r, ev->to) + half_cell;
        float tcy = (float)cell_sy(r, ev->to) + half_cell;

        if (ev->merged && t >= slide) {
            float pp = (float)clampf((float)((t - slide) / pop), 0.0f, 1.0f);
            float sc = 1.0f + 0.16f * sinf(PI_F * pp);
            draw_tile(r, (int)ev->value, tcx, tcy, sc, mul);
        } else if (ev->merged) {
            uint16_t half = (uint16_t)(ev->value / 2);
            float acx = (float)cell_sx(r, ev->from1) + half_cell;
            float acy = (float)cell_sy(r, ev->from1) + half_cell;
            float bcx = (float)cell_sx(r, ev->from2) + half_cell;
            float bcy = (float)cell_sy(r, ev->from2) + half_cell;
            draw_tile(r, (int)half, acx + (tcx - acx) * e,
                      acy + (tcy - acy) * e, 1.0f, mul);
            draw_tile(r, (int)half, bcx + (tcx - bcx) * e,
                      bcy + (tcy - bcy) * e, 1.0f, mul);
        } else {
            float fcx = (float)cell_sx(r, ev->from1) + half_cell;
            float fcy = (float)cell_sy(r, ev->from1) + half_cell;
            draw_tile(r, (int)ev->value, fcx + (tcx - fcx) * e,
                      fcy + (tcy - fcy) * e, 1.0f, mul);
        }
    }

    if (res->spawn_pos >= 0 && t >= slide) {
        float pp = (float)clampf((float)((t - slide) / spawn), 0.0f, 1.0f);
        float sc = 0.5f + 0.5f * pp;
        float a = pp * mul;
        float cx = (float)cell_sx(r, res->spawn_pos) + half_cell;
        float cy = (float)cell_sy(r, res->spawn_pos) + half_cell;
        draw_tile(r, (int)res->spawn_value, cx, cy, sc, a);
    }
}

static const wchar_t *dir_arrow(Direction d)
{
    switch (d) {
    case DIR_LEFT:  return L"←";
    case DIR_UP:    return L"↑";
    case DIR_RIGHT: return L"→";
    default:        return L"↓";
    }
}

static void draw_status(Renderer *r)
{
    if (r->overlay || r->overlay_fade > 0.0)
        return;

    const SceneInfo *in = &r->info;
    int cx = r->ox + r->scene_w / 2;
    int y = sy(r, 810.0f);

    const wchar_t *arrow = L"";
    float aa = 0.0f;
    if (in->last_dir_age >= 0.0 && in->last_dir_age < 1.2) {
        aa = 1.0f - (float)(in->last_dir_age / 1.2);
        if (aa < 0.0f) aa = 0.0f;
        arrow = dir_arrow(in->last_dir);
    }

    wchar_t buf[64];
    const wchar_t *st = L"";
    if (in->status == AI_THINKING) {
        static const wchar_t *dots[3] = { L".", L"..", L"..." };
        int k = (int)(r->time * 2.5f) % 3;
        wsprintfW(buf, L"ИИ думает%s", dots[k]);
        st = buf;
    } else if (in->status == AI_MOVING) {
        st = L"ход";
    }

    slot_set(r, &r->t_status, st, r->f_status, ps(r, 16), C_ACCENT);
    slot_set(r, &r->t_arrow, arrow, r->f_arrow, ps(r, 24), C_ACCENT);

    int sw = r->t_status.spr ? r->t_status.spr->w : 0;
    int aw = (aa > 0.01f && r->t_arrow.spr) ? r->t_arrow.spr->w : 0;
    int gap = (sw > 0 && aw > 0) ? slen(r, 8.0f) : 0;
    int total = sw + gap + aw;
    int x = cx - total / 2;

    if (aw > 0)
        draw_spr(r, r->t_arrow.spr, x, y, 0, 0, (int)(aa * 255.0f));
    if (sw > 0)
        draw_spr(r, r->t_status.spr, x + aw + gap, y, 0, 0, 255);
}

static void draw_overlay_kind(Renderer *r, int kind, double age, float alpha)
{
    if (kind == OVERLAY_NONE || !r->overlay_dark || alpha <= 0.01f)
        return;

    int px = sx(r, (float)PANEL_X);
    int py = sy(r, (float)PANEL_Y);
    float dark = (kind == OVERLAY_WIN) ? 0.28f : 0.62f;
    draw_spr(r, r->overlay_dark, px, py, r->panel_px, r->panel_px,
             (int)(dark * alpha * 255.0f));

    int cx = r->ox + r->panel_px_x + r->panel_px / 2;
    int cy = r->oy + r->panel_px_y + r->panel_px / 2;

    int remain = 3 - (int)(age / (4.0 / 3.0));
    if (remain < 1) remain = 1;
    if (remain > 3) remain = 3;

    wchar_t buf[128];
    if (kind == OVERLAY_WIN) {
        slot_set(r, &r->t_banner, L"ПОБЕДА! 2048", r->f_banner,
                 ps(r, 56), C_GOLD);
        wsprintfW(buf, L"Новая игра через %d…", remain);
        slot_set(r, &r->t_count, buf, r->f_count, ps(r, 25), C_TEXT);
    } else {
        slot_set(r, &r->t_banner, L"ИГРА ОКОНЧЕНА", r->f_banner,
                 ps(r, 56), C_TEXT);
        wsprintfW(buf, L"Счёт: %d · новая игра через %d…",
                  r->info.score, remain);
        slot_set(r, &r->t_count, buf, r->f_count, ps(r, 25), C_ACCENT);
    }

    int bh_text = r->t_banner.spr ? r->t_banner.spr->h : 0;
    int ch_text = r->t_count.spr ? r->t_count.spr->h : 0;
    int gap = (bh_text > 0 && ch_text > 0) ? slen(r, 16.0f) : 0;
    int content = bh_text + gap + ch_text;
    int pad = slen(r, 20.0f);
    int card_w = (int)((float)r->panel_px * 0.88f);
    int card_h = content + pad * 2;
    int top = cy - content / 2;

    if (r->banner_bg)
        draw_spr(r, r->banner_bg, cx - card_w / 2, cy - card_h / 2,
                 card_w, card_h, (int)(0.88f * alpha * 255.0f));
    if (r->t_banner.spr)
        draw_slot_center(r, &r->t_banner, cx, top, (int)(alpha * 255.0f));
    if (r->t_count.spr)
        draw_slot_center(r, &r->t_count, cx, top + bh_text + gap,
                         (int)(alpha * 255.0f));
}

static void spawn_particles(Renderer *r)
{
    r->part_n = 80;
    float bx = (float)PANEL_X + (float)PANEL_S * 0.5f;
    float by = (float)PANEL_Y + (float)PANEL_S * 0.45f;
    for (int i = 0; i < r->part_n; ++i) {
        float ang = rr_randf(r) * 2.0f * PI_F;
        float spd = 90.0f + rr_randf(r) * 520.0f;
        r->parts[i].x = bx;
        r->parts[i].y = by;
        r->parts[i].vx = cosf(ang) * spd;
        r->parts[i].vy = sinf(ang) * spd - 90.0f;
        r->parts[i].life = 1.0f + rr_randf(r) * 1.2f;
        r->parts[i].age = 0.0f;
        r->parts[i].size = 5.0f + rr_randf(r) * 9.0f;
    }
}

static void update_particles(Renderer *r, double dt)
{
    for (int i = 0; i < r->part_n; ++i) {
        Particle *p = &r->parts[i];
        if (p->age >= p->life)
            continue;
        p->age += (float)dt;
        p->x += p->vx * (float)dt;
        p->y += p->vy * (float)dt;
        p->vy += 420.0f * (float)dt;
    }
}

static void draw_particles(Renderer *r)
{
    if (!r->spark || r->overlay != OVERLAY_WIN)
        return;
    for (int i = 0; i < r->part_n; ++i) {
        Particle *p = &r->parts[i];
        if (p->age >= p->life)
            continue;
        float a = 1.0f - p->age / p->life;
        int sz = (int)(p->size * r->scale + 0.5f);
        if (sz < 1)
            sz = 1;
        draw_spr(r, r->spark, sx(r, p->x) - sz / 2, sy(r, p->y) - sz / 2,
                 sz, sz, (int)(a * 235.0f));
    }
}

static void destroy_backbuffer(Renderer *r)
{
    if (r->dc) {
        if (r->old_bmp)
            SelectObject(r->dc, r->old_bmp);
        DeleteDC(r->dc);
        r->dc = NULL;
    }
    if (r->bmp) {
        DeleteObject(r->bmp);
        r->bmp = NULL;
    }
    r->old_bmp = NULL;
    r->px = NULL;
}

static bool create_backbuffer(Renderer *r, int w, int h)
{
    if (r->dc || r->bmp)
        destroy_backbuffer(r);

    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    r->bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!r->bmp)
        return false;
    r->px = (uint32_t *)bits;
    r->dc = CreateCompatibleDC(NULL);
    if (!r->dc) {
        DeleteObject(r->bmp);
        r->bmp = NULL;
        return false;
    }
    r->old_bmp = SelectObject(r->dc, r->bmp);
    r->W = w;
    r->H = h;
    return true;
}

/* ---------- Публичный API ---------- */

Renderer *render_create(HWND hwnd, int width, int height, bool preview, bool show_hint)
{
    Renderer *r = (Renderer *)calloc(1, sizeof(Renderer));
    if (!r)
        return NULL;

    r->hwnd = hwnd;
    r->preview = preview;
    r->show_hint = show_hint;
    r->W = width < 1 ? 1 : width;
    r->H = height < 1 ? 1 : height;
    r->viewport.left = 0;
    r->viewport.top = 0;
    r->viewport.right = r->W;
    r->viewport.bottom = r->H;
    r->rng = 0x20482048u ^ (uint32_t)GetTickCount();
    r->anim_speed = 1.0;
    r->overlay = OVERLAY_NONE;
    r->prev_overlay = OVERLAY_NONE;
    r->bg_last = -1.0f;
    r->bg_dirty = true;

    if (!create_backbuffer(r, r->W, r->H)) {
        free(r);
        return NULL;
    }
    r->win_dc = GetDC(hwnd);

    build_resources(r);
    init_dust(r);
    return r;
}

void render_destroy(Renderer *r)
{
    if (!r)
        return;
    free_resources(r);
    destroy_backbuffer(r);
    if (r->win_dc && r->hwnd)
        ReleaseDC(r->hwnd, r->win_dc);
    free(r);
}

void render_resize(Renderer *r, int width, int height)
{
    if (!r || width < 1 || height < 1)
        return;
    if (width == r->W && height == r->H && r->bg_comp)
        return;

    free_resources(r);
    if (!create_backbuffer(r, width, height))
        return;

    if (r->win_dc) {
        ReleaseDC(r->hwnd, r->win_dc);
        r->win_dc = GetDC(r->hwnd);
    }
    r->viewport.left = 0;
    r->viewport.top = 0;
    r->viewport.right = width;
    r->viewport.bottom = height;
    build_resources(r);
    init_dust(r);
    r->bg_dirty = true;
}

void render_set_viewport(Renderer *r, const RECT *viewport)
{
    if (!r || !viewport)
        return;
    if (memcmp(&r->viewport, viewport, sizeof(RECT)) == 0)
        return;
    r->viewport = *viewport;
    free_resources(r);
    build_resources(r);
    r->bg_dirty = true;
}

void render_info(Renderer *r, const SceneInfo *info)
{
    if (r && info)
        r->info = *info;
}

void render_board(Renderer *r, const uint16_t cells[GAME_CELLS])
{
    if (!r)
        return;
    memcpy(r->cells, cells, sizeof(r->cells));
    r->anim = false;
}

void render_apply_move(Renderer *r, const uint16_t cells[GAME_CELLS],
                       const MoveResult *res, Direction dir)
{
    if (!r || !res)
        return;
    memcpy(r->cells, cells, sizeof(r->cells));
    r->anim_res = *res;
    r->anim_dir = dir;
    r->anim = true;
    r->anim_t = 0.0;
    if (res->gained > 0) {
        r->popup = true;
        r->popup_t = 0.0;
        r->popup_value = res->gained;
    }
}

void render_new_game(Renderer *r, const uint16_t cells[GAME_CELLS])
{
    if (!r)
        return;
    memcpy(r->cells, cells, sizeof(r->cells));
    r->anim = false;
    r->popup = false;
    r->prev_overlay = r->overlay;
    r->prev_overlay_t = r->overlay_t;
    r->overlay = OVERLAY_NONE;
    r->overlay_t = 0.0;
    r->overlay_fade = 1.0;
    r->part_n = 0;
}

void render_set_overlay(Renderer *r, int kind)
{
    if (!r)
        return;
    r->overlay = kind;
    r->overlay_t = 0.0;
    r->prev_overlay = OVERLAY_NONE;
    r->overlay_fade = 0.0;
    r->part_n = 0;
    if (kind == OVERLAY_WIN)
        spawn_particles(r);
}

int render_overlay_kind(const Renderer *r)
{
    return r ? r->overlay : OVERLAY_NONE;
}

double render_overlay_age(const Renderer *r)
{
    return r ? r->overlay_t : 0.0;
}

bool render_busy(const Renderer *r)
{
    return r ? r->anim : false;
}

void render_set_anim_speed(Renderer *r, double speed)
{
    if (r)
        r->anim_speed = speed > 0.05 ? speed : 0.05;
}

void render_update(Renderer *r, double dt)
{
    if (!r)
        return;
    if (dt < 0.0)
        dt = 0.0;
    if (dt > 0.1)
        dt = 0.1;

    r->time += dt;

    if (r->anim) {
        r->anim_t += dt;
        double speed = r->anim_speed > 0.01 ? r->anim_speed : 1.0;
        if (r->anim_t >= ANIM_TOTAL / speed)
            r->anim = false;
    }
    if (r->popup) {
        r->popup_t += dt;
        if (r->popup_t >= 0.6)
            r->popup = false;
    }
    if (r->overlay) {
        r->overlay_t += dt;
        if (r->overlay == OVERLAY_WIN && r->overlay_t < 2.6)
            update_particles(r, dt);
    }
    if (r->overlay_fade > 0.0) {
        r->overlay_fade -= dt / 0.35;
        if (r->overlay_fade < 0.0)
            r->overlay_fade = 0.0;
    }

    for (int i = 0; i < 40; ++i) {
        r->dust[i].x += r->dust[i].vx * (float)dt;
        r->dust[i].y += r->dust[i].vy * (float)dt;
        if (r->dust[i].x < -8.0f)
            r->dust[i].x = (float)r->W + 8.0f;
        if (r->dust[i].x > (float)r->W + 8.0f)
            r->dust[i].x = -8.0f;
        if (r->dust[i].y < -8.0f)
            r->dust[i].y = (float)r->H + 8.0f;
        if (r->dust[i].y > (float)r->H + 8.0f)
            r->dust[i].y = -8.0f;
    }
}

void render_draw(Renderer *r)
{
    if (!r || !r->dc || !r->bg_comp)
        return;

    update_bg(r);
    BitBlt(r->dc, 0, 0, r->W, r->H, r->bg_comp->dc, 0, 0, SRCCOPY);
    draw_dust(r);
    update_origin(r);

    if (r->glow_bg) {
        int gs = r->glow_bg->w;
        int gx = r->ox + r->panel_px_x + r->panel_px / 2 - gs / 2;
        int gy = r->oy + r->panel_px_y + r->panel_px / 2 - gs / 2;
        draw_spr(r, r->glow_bg, gx, gy, 0, 0, 255);
    }
    if (r->panel)
        draw_spr(r, r->panel, sx(r, (float)PANEL_X), sy(r, (float)PANEL_Y),
                 r->panel_px, r->panel_px, 255);

    draw_hud(r);
    draw_board(r);
    draw_status(r);
    draw_overlay_kind(r, r->overlay, r->overlay_t, 1.0f);
    draw_particles(r);

    if (r->overlay_fade > 0.001)
        draw_overlay_kind(r, r->prev_overlay, r->prev_overlay_t,
                          (float)r->overlay_fade);
}

void render_present(Renderer *r)
{
    if (!r || !r->dc)
        return;
    if (!r->win_dc)
        r->win_dc = GetDC(r->hwnd);
    if (r->win_dc)
        BitBlt(r->win_dc, 0, 0, r->W, r->H, r->dc, 0, 0, SRCCOPY);
}

void render_blit_to(Renderer *r, HDC dst)
{
    if (!r || !r->dc || !dst)
        return;
    BitBlt(dst, 0, 0, r->W, r->H, r->dc, 0, 0, SRCCOPY);
}


