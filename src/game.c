/* game.c — реализация правил 2048. Без Win32, без выделения памяти. */
#include "game.h"

#include <string.h>

/* Позиция k-й клетки линии при движении в направлении dir.
 * Линия 0..3 — строка (влево/вправо) или столбец (вверх/вниз),
 * k = 0 соответствует клетке у дальней границы, куда едут плитки. */
static void line_pos(Direction dir, int line, int k, int *out_index)
{
    int r, c;
    switch (dir) {
    case DIR_LEFT:  r = line; c = k;     break;
    case DIR_RIGHT: r = line; c = 3 - k; break;
    case DIR_UP:    r = k;    c = line;  break;
    default:        r = 3 - k; c = line; break; /* DIR_DOWN */
    }
    *out_index = r * GAME_SIZE + c;
}

/* Компактное представление линии: значения без нулей в порядке движения. */
static int line_collect(const uint16_t *cells, Direction dir, int line,
                        int *pos, uint16_t *val)
{
    int n = 0;
    for (int k = 0; k < GAME_SIZE; ++k) {
        int idx;
        line_pos(dir, line, k, &idx);
        uint16_t v = cells[idx];
        if (v != 0) {
            pos[n] = idx;
            val[n] = v;
            ++n;
        }
    }
    return n;
}

void game_seed(Game *g, uint32_t seed)
{
    if (seed == 0)
        seed = 0x9e3779b9u;
    g->rng = seed;
}

uint32_t game_rand(Game *g)
{
    /* xorshift32 — свой ГПСЧ, без rand_s и прочих новых CRT. */
    uint32_t x = g->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x == 0)
        x = 0x9e3779b9u;
    g->rng = x;
    return x;
}

bool game_spawn(Game *g, int *pos, uint16_t *value)
{
    int empty[GAME_CELLS];
    int n = 0;
    for (int i = 0; i < GAME_CELLS; ++i)
        if (g->cells[i] == 0)
            empty[n++] = i;
    if (n == 0)
        return false;

    int pick = (int)(game_rand(g) % (uint32_t)n);
    int cell = empty[pick];
    uint16_t v = (game_rand(g) % 100u) < 90u ? 2u : 4u;
    g->cells[cell] = v;

    if (v > g->best_tile)
        g->best_tile = v;
    if (pos)
        *pos = cell;
    if (value)
        *value = v;
    return true;
}

void game_init(Game *g, uint32_t seed)
{
    memset(g->cells, 0, sizeof(g->cells));
    g->score = 0;
    g->moves = 0;
    g->best_tile = 0;
    g->state = GAME_PLAYING;
    game_seed(g, seed);
    game_spawn(g, NULL, NULL);
    game_spawn(g, NULL, NULL);
}

bool game_slide(const uint16_t src[GAME_CELLS], uint16_t dst[GAME_CELLS],
                Direction dir, int *gained)
{
    int gain = 0;
    memset(dst, 0, sizeof(uint16_t) * GAME_CELLS);

    for (int line = 0; line < GAME_SIZE; ++line) {
        uint16_t val[GAME_SIZE];
        int pos[GAME_SIZE];
        int n = line_collect(src, dir, line, pos, val);

        int out = 0;
        int i = 0;
        while (i < n) {
            int idx;
            line_pos(dir, line, out, &idx);
            if (i + 1 < n && val[i] == val[i + 1]) {
                uint16_t merged = (uint16_t)(val[i] * 2u);
                dst[idx] = merged;
                gain += merged;
                i += 2;
            } else {
                dst[idx] = val[i];
                i += 1;
            }
            ++out;
        }
    }

    if (gained)
        *gained = gain;
    return memcmp(src, dst, sizeof(uint16_t) * GAME_CELLS) != 0;
}

bool game_can_move(const Game *g, Direction dir)
{
    uint16_t out[GAME_CELLS];
    return game_slide(g->cells, out, dir, NULL);
}

bool game_any_move(const Game *g)
{
    for (int d = 0; d < 4; ++d)
        if (game_can_move(g, (Direction)d))
            return true;
    return false;
}

int game_max_tile(const Game *g)
{
    int m = 0;
    for (int i = 0; i < GAME_CELLS; ++i)
        if (g->cells[i] > m)
            m = g->cells[i];
    return m;
}

bool game_move(Game *g, Direction dir, MoveResult *res)
{
    MoveResult local;
    if (!res)
        res = &local;
    memset(res, 0, sizeof(*res));
    res->spawn_pos = -1;

    if (g->state != GAME_PLAYING)
        return false;

    uint16_t out[GAME_CELLS];
    int gain = 0;
    if (!game_slide(g->cells, out, dir, &gain))
        return false;

    /* События анимации строятся по тем же линиям, что и сдвиг. */
    int ec = 0;
    for (int line = 0; line < GAME_SIZE; ++line) {
        uint16_t val[GAME_SIZE];
        int pos[GAME_SIZE];
        int n = line_collect(g->cells, dir, line, pos, val);

        int o = 0;
        int i = 0;
        while (i < n && ec < GAME_MAX_EVENTS) {
            int idx;
            line_pos(dir, line, o, &idx);
            MoveEvent *e = &res->events[ec++];
            if (i + 1 < n && val[i] == val[i + 1]) {
                e->from1 = pos[i];
                e->from2 = pos[i + 1];
                e->to = idx;
                e->value = (uint16_t)(val[i] * 2u);
                e->merged = true;
                i += 2;
            } else {
                e->from1 = pos[i];
                e->from2 = -1;
                e->to = idx;
                e->value = val[i];
                e->merged = false;
                i += 1;
            }
            ++o;
        }
    }

    memcpy(g->cells, out, sizeof(out));
    g->score += gain;
    ++g->moves;

    res->moved = true;
    res->gained = gain;
    res->event_count = ec;

    int sp = -1;
    uint16_t sv = 0;
    game_spawn(g, &sp, &sv);
    res->spawn_pos = sp;
    res->spawn_value = sv;

    int max_tile = game_max_tile(g);
    if (max_tile > g->best_tile)
        g->best_tile = max_tile;

    if (max_tile >= GAME_MAX_TILE)
        g->state = GAME_WON;
    else if (!game_any_move(g))
        g->state = GAME_LOST;

    return true;
}

const char *game_state_name(GameState s)
{
    switch (s) {
    case GAME_PLAYING: return "playing";
    case GAME_WON:     return "won";
    case GAME_LOST:    return "lost";
    default:           return "?";
    }
}

const char *game_dir_name(Direction d)
{
    switch (d) {
    case DIR_LEFT:  return "left";
    case DIR_UP:    return "up";
    case DIR_RIGHT: return "right";
    case DIR_DOWN:  return "down";
    default:        return "?";
    }
}
