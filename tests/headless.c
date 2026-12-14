/* headless.c — автономная проверка правил и силы ИИ.
 * 20 партий, бюджет 150 мс/ход. Ненулевой код возврата при любом нарушении.
 * Необязательный аргумент — число партий (для быстрой отладки).
 */
#include "../src/game.h"
#include "../src/ai.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int g_fail = 0;

static void fail(const char *what, int game_no, int move_no)
{
    printf("  !! НАРУШЕНИЕ: %s (партия %d, ход %d)\n", what, game_no, move_no);
    ++g_fail;
}

static long board_sum(const uint16_t *c)
{
    long s = 0;
    for (int i = 0; i < GAME_CELLS; ++i)
        s += c[i];
    return s;
}

static int is_valid_tile(uint16_t v)
{
    if (v == 0)
        return 1;
    if (v < 2 || v > GAME_MAX_TILE)
        return 0;
    return (v & (v - 1)) == 0;
}

static int all_valid(const uint16_t *c)
{
    for (int i = 0; i < GAME_CELLS; ++i)
        if (!is_valid_tile(c[i]))
            return 0;
    return 1;
}

int main(int argc, char **argv)
{
    int games = 20;
    if (argc > 1) {
        int n = atoi(argv[1]);
        if (n > 0)
            games = n;
    }

    ai_init();

    int *best_tiles = (int *)calloc((size_t)games, sizeof(int));
    if (!best_tiles)
        return 2;

    printf("2048 AI headless: %d партий, бюджет 150 мс/ход\n\n", games);
    printf("  #   счёт  плитка  ходы  итог     время\n");
    printf("------------------------------------------------\n");

    int wins = 0, losses = 0, unfinished = 0;
    long total_moves = 0;
    DWORD t_all = GetTickCount();

    for (int gi = 0; gi < games; ++gi) {
        Game g;
        uint32_t seed = 0x12345678u + (uint32_t)gi * 0x9e3779b9u;
        game_init(&g, seed);

        long expected_score = 0;
        int move_no = 0;
        DWORD t0 = GetTickCount();
        int guard = 0;

        while (g.state == GAME_PLAYING) {
            if (++guard > 20000) {
                fail("слишком много ходов", gi + 1, move_no);
                break;
            }

            uint16_t before[GAME_CELLS];
            memcpy(before, g.cells, sizeof(before));
            long sum_before = board_sum(before);
            int moves_before = g.moves;

            if (!all_valid(before))
                fail("недопустимое значение плитки", gi + 1, move_no);

            AiStats st;
            int dir = ai_best_move(g.cells, 150, &st);
            if (dir < 0) {
                fail("ИИ не нашёл ход в состоянии playing", gi + 1, move_no);
                break;
            }

            uint16_t slide_out[GAME_CELLS];
            int slide_gain = 0;
            int slide_moved = game_slide(before, slide_out, (Direction)dir, &slide_gain);
            if (!slide_moved) {
                fail("ИИ выбрал нелегальный ход", gi + 1, move_no);
                break;
            }

            MoveResult res;
            int moved = game_move(&g, (Direction)dir, &res);
            ++move_no;

            if (!moved) {
                fail("game_move вернул false для легального хода", gi + 1, move_no);
                continue;
            }
            if (g.moves != moves_before + 1)
                fail("счётчик ходов не увеличился на 1", gi + 1, move_no);

            /* Поле после сдвига до спавна должно совпасть с game_slide. */
            uint16_t after_no_spawn[GAME_CELLS];
            memcpy(after_no_spawn, g.cells, sizeof(after_no_spawn));
            if (res.spawn_pos >= 0 && res.spawn_pos < GAME_CELLS) {
                if (after_no_spawn[res.spawn_pos] != res.spawn_value)
                    fail("спавн не совпадает с полем", gi + 1, move_no);
                after_no_spawn[res.spawn_pos] = 0;
            } else {
                fail("состоявшийся ход без спавна", gi + 1, move_no);
            }
            if (memcmp(after_no_spawn, slide_out, sizeof(slide_out)) != 0)
                fail("game_move и game_slide расходятся", gi + 1, move_no);

            if (!all_valid(g.cells))
                fail("недопустимое значение после хода", gi + 1, move_no);

            long sum_after = board_sum(g.cells);
            if (sum_after - sum_before != (long)res.spawn_value)
                fail("сумма поля выросла не на номинал спавна", gi + 1, move_no);

            expected_score += slide_gain;
            if (g.score != (int)expected_score)
                fail("счёт не равен сумме слияний", gi + 1, move_no);
            if (res.gained != slide_gain)
                fail("gained не совпадает со сдвигом", gi + 1, move_no);

            /* События. */
            if (res.event_count < 1 || res.event_count > GAME_MAX_EVENTS) {
                fail("неверное число событий", gi + 1, move_no);
            } else {
                long ev_sum = 0;
                unsigned seen_to = 0;
                for (int e = 0; e < res.event_count; ++e) {
                    const MoveEvent *ev = &res.events[e];
                    if (ev->to < 0 || ev->to >= GAME_CELLS) {
                        fail("событие с неверной целью", gi + 1, move_no);
                        continue;
                    }
                    if (seen_to & (1u << ev->to))
                        fail("две плитки в одной целевой клетке", gi + 1, move_no);
                    seen_to |= 1u << ev->to;
                    if (g.cells[ev->to] != ev->value)
                        fail("значение события не совпадает с полем", gi + 1, move_no);
                    ev_sum += ev->value;
                    if (ev->merged && ev->from2 < 0)
                        fail("слияние без второй плитки", gi + 1, move_no);
                    if (!ev->merged && ev->from2 >= 0)
                        fail("одиночная плитка со второй", gi + 1, move_no);
                    if (ev->from1 < 0 || ev->from1 >= GAME_CELLS ||
                        (ev->from2 >= GAME_CELLS))
                        fail("неверный источник события", gi + 1, move_no);
                }
                if (ev_sum != sum_after - (long)res.spawn_value)
                    fail("сумма событий не равна сумме поля до спавна", gi + 1, move_no);
            }

            int max_tile = game_max_tile(&g);
            if (g.best_tile != max_tile)
                fail("best_tile не совпадает с максимумом", gi + 1, move_no);

            if (g.state == GAME_WON) {
                if (max_tile != GAME_MAX_TILE)
                    fail("WON без плитки 2048", gi + 1, move_no);
            } else if (g.state == GAME_LOST) {
                if (game_any_move(&g))
                    fail("LOST при наличии хода", gi + 1, move_no);
            } else {
                if (!game_any_move(&g))
                    fail("PLAYING без доступного хода", gi + 1, move_no);
            }
        }

        DWORD elapsed = GetTickCount() - t0;
        const char *result = g.state == GAME_WON ? "ПОБЕДА"
                           : g.state == GAME_LOST ? "проигрыш" : "обрыв";
        if (g.state == GAME_WON)
            ++wins;
        else if (g.state == GAME_LOST)
            ++losses;
        else
            ++unfinished;

        best_tiles[gi] = g.best_tile;
        total_moves += move_no;

        printf("%3d  %5d  %6d  %4d  %-7s  %5.1f с\n",
               gi + 1, g.score, g.best_tile, move_no, result,
               (double)elapsed / 1000.0);
        fflush(stdout);
    }

    DWORD total_ms = GetTickCount() - t_all;

    /* Медиана лучшей плитки. */
    for (int i = 0; i < games; ++i)
        for (int j = i + 1; j < games; ++j)
            if (best_tiles[j] < best_tiles[i]) {
                int t = best_tiles[i];
                best_tiles[i] = best_tiles[j];
                best_tiles[j] = t;
            }
    double median = games % 2 ? (double)best_tiles[games / 2]
                              : (best_tiles[games / 2 - 1] + best_tiles[games / 2]) / 2.0;
    int max_tile = games ? best_tiles[games - 1] : 0;

    printf("------------------------------------------------\n");
    printf("Победы: %d  Проигрыши: %d  Обрывы: %d\n", wins, losses, unfinished);
    printf("Медианная лучшая плитка: %.0f  Максимальная: %d\n", median, max_tile);
    printf("Всего ходов: %ld  Время: %.1f с\n", total_moves, (double)total_ms / 1000.0);

    int ok = 1;
    if (g_fail) {
        printf("Нарушений инвариантов: %d\n", g_fail);
        ok = 0;
    }
    if (median < 1024.0) {
        printf("КРИТЕРИЙ НЕ ВЫПОЛНЕН: медиана < 1024\n");
        ok = 0;
    }
    if (games >= 20 && wins < 1) {
        printf("КРИТЕРИЙ НЕ ВЫПОЛНЕН: нет ни одной победы\n");
        ok = 0;
    }
    if (ok)
        printf("ИТОГ: OK\n");
    else
        printf("ИТОГ: FAIL\n");

    free(best_tiles);
    return ok ? 0 : 1;
}
