/* game.h — чистая логика 2048 без UI.
 * Поле 4x4, uint16_t[16], классические правила слияния.
 * Модуль не зависит от Win32 и может использоваться в консольном тесте.
 */
#ifndef GAME_H
#define GAME_H

#include <stdint.h>
#include <stdbool.h>

#define GAME_SIZE        4
#define GAME_CELLS       16
#define GAME_MAX_EVENTS  16   /* по одному событию на каждую итоговую плитку */
#define GAME_MAX_TILE    2048

typedef enum {
    GAME_PLAYING = 0,
    GAME_WON     = 1,
    GAME_LOST    = 2
} GameState;

typedef enum {
    DIR_LEFT  = 0,
    DIR_UP    = 1,
    DIR_RIGHT = 2,
    DIR_DOWN  = 3
} Direction;

/* Событие анимации хода. from2 == -1 для одиночной плитки. */
typedef struct {
    int      from1;
    int      from2;
    int      to;
    uint16_t value;
    bool     merged;
} MoveEvent;

/* Полный результат хода: события сдвига/слияния и событие спавна. */
typedef struct {
    bool      moved;
    int       gained;
    int       event_count;
    MoveEvent events[GAME_MAX_EVENTS];
    int       spawn_pos;    /* -1, если спавна не было */
    uint16_t  spawn_value;
} MoveResult;

typedef struct {
    uint16_t  cells[GAME_CELLS];
    uint32_t  rng;
    int       score;
    int       moves;
    int       best_tile;
    GameState state;
} Game;

/* Инициализация ГПСЧ (нулевой сид заменяется на константу). */
void     game_seed(Game *g, uint32_t seed);
uint32_t game_rand(Game *g);

/* Новая партия: чистое поле + две стартовые плитки. */
void game_init(Game *g, uint32_t seed);

/* Поставить случайную плитку (2 — 90%, 4 — 10%). Возвращает false, если места нет. */
bool game_spawn(Game *g, int *pos, uint16_t *value);

/* Чистый сдвиг без побочных эффектов: пригодится ИИ и тестам. */
bool game_slide(const uint16_t src[GAME_CELLS], uint16_t dst[GAME_CELLS],
                Direction dir, int *gained);

bool game_can_move(const Game *g, Direction dir);
bool game_any_move(const Game *g);

/* Ход. Возвращает true, только если поле изменилось. */
bool game_move(Game *g, Direction dir, MoveResult *res);

int game_max_tile(const Game *g);
const char *game_state_name(GameState s);
const char *game_dir_name(Direction d);

#endif /* GAME_H */
