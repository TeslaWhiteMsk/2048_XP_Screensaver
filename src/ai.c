/* ai.c — expectimax с итеративным углублением.
 *
 * Поле внутри поиска упаковано в uint64_t: 16 нибблов, по одному на клетку
 * (значение = показатель степени двойки, 0 — пусто). Ходы по строкам
 * выполняются через предвычисленные таблицы на 65536 записей.
 *
 * Узлы случая: спавн 2 (0.9) / 4 (0.1). Начиная с 3-го уровня от корня при
 * более чем 6 пустых клетках рассматриваются только 6 представительных
 * клеток с перенормировкой весов — это заметно ускоряет глубокий поиск.
 */
#include "ai.h"

#include <windows.h>
#include <math.h>
#include <string.h>

#define AI_MAX_DEPTH 7

/* ---------- Таблицы ходов ---------- */

static uint16_t g_row_left[65536];
static uint16_t g_row_right[65536];
static uint16_t g_gain_left[65536];
static uint16_t g_gain_right[65536];

static int g_tables_ready = 0;

static uint16_t pack_row(const int v[4])
{
    return (uint16_t)((v[0] & 0xF) | ((v[1] & 0xF) << 4) |
                      ((v[2] & 0xF) << 8) | ((v[3] & 0xF) << 12));
}

static void build_row_tables(void)
{
    for (int row = 0; row < 65536; ++row) {
        int e[4], n = 0;
        for (int i = 0; i < 4; ++i) {
            int v = (row >> (4 * i)) & 0xF;
            if (v)
                e[n++] = v;
        }
        int out[4] = { 0, 0, 0, 0 };
        int o = 0, i = 0, gain = 0;
        while (i < n) {
            if (i + 1 < n && e[i] == e[i + 1]) {
                int nv = e[i] + 1;
                out[o++] = nv;
                if (nv <= 11)
                    gain += (1 << nv);
                i += 2;
            } else {
                out[o++] = e[i];
                i += 1;
            }
        }
        g_row_left[row] = pack_row(out);
        g_gain_left[row] = (uint16_t)gain;

        /* Вправо = развернуть строку, сдвинуть влево, развернуть обратно. */
        int rev_in[4] = { (row >> 12) & 0xF, (row >> 8) & 0xF,
                          (row >> 4) & 0xF, row & 0xF };
        int rev_e[4], rn = 0;
        for (int k = 0; k < 4; ++k)
            if (rev_in[k])
                rev_e[rn++] = rev_in[k];
        int rev_out[4] = { 0, 0, 0, 0 };
        int ro = 0, ri = 0, rgain = 0;
        while (ri < rn) {
            if (ri + 1 < rn && rev_e[ri] == rev_e[ri + 1]) {
                int nv = rev_e[ri] + 1;
                rev_out[ro++] = nv;
                if (nv <= 11)
                    rgain += (1 << nv);
                ri += 2;
            } else {
                rev_out[ro++] = rev_e[ri];
                ri += 1;
            }
        }
        int back[4] = { rev_out[3], rev_out[2], rev_out[1], rev_out[0] };
        g_row_right[row] = pack_row(back);
        g_gain_right[row] = (uint16_t)rgain;
    }
}

/* ---------- Геометрия змейки и эвристика ---------- */

static int   g_snake[8][16];
static float g_snake_w[16];
static float g_exp_val[16];

static const float EMPTY_WEIGHT  = 62.0f;
static const float MERGE_WEIGHT  = 34.0f;
static const float ROUGH_WEIGHT  = 13.0f;
static const float SNAKE_WEIGHT  = 1.0f;

static void build_snake(void)
{
    static const int base_r[16] = { 0,0,0,0, 1,1,1,1, 2,2,2,2, 3,3,3,3 };
    static const int base_c[16] = { 0,1,2,3, 3,2,1,0, 0,1,2,3, 3,2,1,0 };

    for (int mirror = 0; mirror < 2; ++mirror) {
        for (int rot = 0; rot < 4; ++rot) {
            int o = mirror * 4 + rot;
            for (int i = 0; i < 16; ++i) {
                int r = base_r[i];
                int c = mirror ? 3 - base_c[i] : base_c[i];
                for (int k = 0; k < rot; ++k) {
                    int nr = c;
                    int nc = 3 - r;
                    r = nr;
                    c = nc;
                }
                g_snake[o][i] = r * 4 + c;
            }
        }
    }

    float w = 1.0f;
    for (int i = 0; i < 16; ++i) {
        g_snake_w[i] = w;
        w *= 0.72f;
    }
    g_exp_val[0] = 0.0f;
    for (int e = 1; e <= 11; ++e)
        g_exp_val[e] = (float)(1u << e);
}

void ai_init(void)
{
    if (g_tables_ready)
        return;
    build_row_tables();
    build_snake();
    g_tables_ready = 1;
}

/* ---------- Упаковка поля ---------- */

static uint64_t to_nibbles(const uint16_t cells[GAME_CELLS])
{
    uint64_t b = 0;
    for (int i = 0; i < 16; ++i) {
        uint16_t v = cells[i];
        int e = 0;
        while (v > 1) {
            v = (uint16_t)(v >> 1);
            ++e;
        }
        b |= (uint64_t)(e & 0xF) << (4 * i);
    }
    return b;
}

static uint64_t transpose_board(uint64_t b)
{
    uint64_t r = 0;
    for (int i = 0; i < 16; ++i) {
        int row = i >> 2, col = i & 3;
        uint64_t v = (b >> (4 * (row * 4 + col))) & 0xF;
        r |= v << (4 * (col * 4 + row));
    }
    return r;
}

static uint64_t move_left(uint64_t b, int *gain)
{
    uint64_t r = 0;
    int g = 0;
    for (int row = 0; row < 4; ++row) {
        uint16_t rw = (uint16_t)((b >> (16 * row)) & 0xFFFF);
        r |= (uint64_t)g_row_left[rw] << (16 * row);
        g += g_gain_left[rw];
    }
    if (gain)
        *gain = g;
    return r;
}

static uint64_t move_right(uint64_t b, int *gain)
{
    uint64_t r = 0;
    int g = 0;
    for (int row = 0; row < 4; ++row) {
        uint16_t rw = (uint16_t)((b >> (16 * row)) & 0xFFFF);
        r |= (uint64_t)g_row_right[rw] << (16 * row);
        g += g_gain_right[rw];
    }
    if (gain)
        *gain = g;
    return r;
}

static uint64_t move_board(uint64_t b, int dir, int *gain)
{
    switch (dir) {
    case DIR_LEFT:
        return move_left(b, gain);
    case DIR_RIGHT:
        return move_right(b, gain);
    case DIR_UP: {
        uint64_t t = transpose_board(b);
        uint64_t m = move_left(t, gain);
        return transpose_board(m);
    }
    default: {
        uint64_t t = transpose_board(b);
        uint64_t m = move_right(t, gain);
        return transpose_board(m);
    }
    }
}

/* ---------- Оценка ---------- */

static float eval_board(uint64_t b)
{
    int e[16];
    float val[16];
    int empties = 0;

    for (int i = 0; i < 16; ++i) {
        int x = (int)((b >> (4 * i)) & 0xF);
        e[i] = x;
        val[i] = g_exp_val[x];
        if (x == 0)
            ++empties;
    }

    float best_snake = -1e30f;
    for (int o = 0; o < 8; ++o) {
        const int *ord = g_snake[o];
        float s = 0.0f;
        for (int i = 0; i < 16; ++i)
            s += val[ord[i]] * g_snake_w[i];
        if (s > best_snake)
            best_snake = s;
    }

    int merge_pairs = 0;
    float rough = 0.0f;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            int i = r * 4 + c;
            int ei = e[i];
            if (c < 3) {
                int ej = e[i + 1];
                if (ei && ej) {
                    if (ei == ej)
                        ++merge_pairs;
                    rough += (float)(ei > ej ? ei - ej : ej - ei);
                }
            }
            if (r < 3) {
                int ej = e[i + 4];
                if (ei && ej) {
                    if (ei == ej)
                        ++merge_pairs;
                    rough += (float)(ei > ej ? ei - ej : ej - ei);
                }
            }
        }
    }

    return SNAKE_WEIGHT * best_snake +
           EMPTY_WEIGHT * (float)empties +
           MERGE_WEIGHT * (float)merge_pairs -
           ROUGH_WEIGHT * rough;
}

/* ---------- Поиск ---------- */

static DWORD    g_deadline;
static uint64_t g_nodes;
static int      g_timeout;

static int time_is_up(void)
{
    return (int32_t)((int32_t)GetTickCount() - (int32_t)g_deadline) >= 0;
}

static float max_node(uint64_t b, int depth, int ply);
static float chance_node(uint64_t b, int depth, int ply);

static float max_node(uint64_t b, int depth, int ply)
{
    ++g_nodes;
    if ((g_nodes & 255u) == 0u && time_is_up()) {
        g_timeout = 1;
        return 0.0f;
    }
    if (depth <= 0)
        return eval_board(b);

    float best = -1e30f;
    int any = 0;
    for (int dir = 0; dir < 4; ++dir) {
        int gain = 0;
        uint64_t nb = move_board(b, dir, &gain);
        if (nb == b)
            continue;
        any = 1;
        float v = chance_node(nb, depth - 1, ply + 1);
        if (g_timeout)
            return 0.0f;
        if (v > best)
            best = v;
    }
    if (!any)
        return -1.0e9f;
    return best;
}

static float chance_node(uint64_t b, int depth, int ply)
{
    ++g_nodes;
    if ((g_nodes & 255u) == 0u && time_is_up()) {
        g_timeout = 1;
        return 0.0f;
    }
    if (depth <= 0)
        return eval_board(b);

    int empty[16];
    int n = 0;
    for (int i = 0; i < 16; ++i)
        if (((b >> (4 * i)) & 0xF) == 0)
            empty[n++] = i;
    if (n == 0)
        return eval_board(b);

    int cells[6];
    int count;
    if (ply >= 3 && n > 6) {
        /* 6 представительных клеток, равномерно по списку пустых. */
        count = 6;
        for (int j = 0; j < 6; ++j)
            cells[j] = empty[(j * n) / 6];
    } else {
        count = n;
        for (int j = 0; j < n; ++j)
            cells[j] = empty[j];
    }

    float total = 0.0f;
    float cell_w = 1.0f / (float)count;
    for (int j = 0; j < count; ++j) {
        uint64_t base = b | ((uint64_t)1 << (4 * cells[j]));
        float v2 = max_node(base, depth, ply + 1);
        if (g_timeout)
            return 0.0f;
        base = b | ((uint64_t)2 << (4 * cells[j]));
        float v4 = max_node(base, depth, ply + 1);
        if (g_timeout)
            return 0.0f;
        total += cell_w * (0.9f * v2 + 0.1f * v4);
    }
    return total;
}

int ai_best_move(const uint16_t cells[GAME_CELLS], int budget_ms, AiStats *stats)
{
    if (!g_tables_ready)
        ai_init();

    uint64_t root = to_nibbles(cells);

    int legal[4];
    int legal_n = 0;
    for (int d = 0; d < 4; ++d) {
        int gain = 0;
        uint64_t nb = move_board(root, d, &gain);
        if (nb != root)
            legal[legal_n++] = d;
    }
    if (legal_n == 0) {
        if (stats)
            memset(stats, 0, sizeof(*stats));
        return -1;
    }

    DWORD start = GetTickCount();
    if (budget_ms < 1)
        budget_ms = 1;
    g_deadline = start + (DWORD)budget_ms;
    g_nodes = 0;
    g_timeout = 0;

    int best_dir = legal[0];
    int best_depth = 1;
    float best_val = -1e30f;

    for (int depth = 1; depth <= AI_MAX_DEPTH; ++depth) {
        int cur_dir = -1;
        float cur_val = -1e30f;
        for (int k = 0; k < legal_n; ++k) {
            int d = legal[k];
            int gain = 0;
            uint64_t nb = move_board(root, d, &gain);
            float v = (depth == 1) ? eval_board(nb)
                                   : chance_node(nb, depth - 1, 1);
            if (g_timeout)
                break;
            if (v > cur_val) {
                cur_val = v;
                cur_dir = d;
            }
        }
        if (g_timeout)
            break;
        if (cur_dir >= 0) {
            best_dir = cur_dir;
            best_val = cur_val;
            best_depth = depth;
        }
        if (time_is_up())
            break;
    }

    (void)best_val;
    if (stats) {
        stats->nodes = g_nodes;
        stats->depth = best_depth;
        stats->elapsed_ms = (uint32_t)(GetTickCount() - start);
    }
    return best_dir;
}
