/* ai.h — expectimax-ИИ для 2048. Потокобезопасен при одном активном вызове. */
#ifndef AI_H
#define AI_H

#include <stdint.h>
#include "game.h"

typedef struct {
    uint64_t nodes;      /* посещённые узлы (для отчёта) */
    int      depth;      /* последняя полностью завершённая глубина */
    uint32_t elapsed_ms; /* фактическое время поиска */
} AiStats;

/* Построить таблицы ходов и весов. Вызывать один раз до первого поиска. */
void ai_init(void);

/* Вернуть лучшее направление (0..3) или -1, если ходов нет.
 * budget_ms — бюджет времени на ход по GetTickCount. */
int ai_best_move(const uint16_t cells[GAME_CELLS], int budget_ms, AiStats *stats);

#endif /* AI_H */
