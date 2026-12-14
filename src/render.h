/* render.h — DIB-фреймбуфер, предрендеренные спрайты, композиция сцены.
 * В кадровом цикле не создаются и не удаляются GDI-объекты.
 */
#ifndef RENDER_H
#define RENDER_H

#include <windows.h>
#include <stdbool.h>
#include "game.h"

typedef struct Renderer Renderer;

#define OVERLAY_NONE 0
#define OVERLAY_WIN  1
#define OVERLAY_LOSE 2

typedef enum {
    AI_THINKING = 0,
    AI_MOVING   = 1,
    AI_IDLE     = 2
} AiStatus;

typedef struct {
    int       game_no;
    int       wins;
    int       score;
    int       best_score;
    int       best_tile;
    int       moves;
    GameState state;
    AiStatus  status;
    Direction last_dir;       /* направление последнего хода */
    double    last_dir_age;   /* секунды с последнего хода; <0 — ходов не было */
    bool      show_countdown; /* рисовать отсчёт поверх оверлея */
    int       countdown;      /* 3..1 */
} SceneInfo;

Renderer *render_create(HWND hwnd, int width, int height, bool preview, bool show_hint);
void      render_destroy(Renderer *r);

/* Пересоздать буфер и все спрайты (WM_SIZE / WM_DISPLAYCHANGE). */
void      render_resize(Renderer *r, int width, int height);

/* Область, в которой живёт сцена (клиентские координаты). */
void      render_set_viewport(Renderer *r, const RECT *viewport);

void      render_info(Renderer *r, const SceneInfo *info);

/* Мгновенная установка поля без анимации. */
void      render_board(Renderer *r, const uint16_t cells[GAME_CELLS]);

/* Запустить анимацию хода (поле уже новое). */
void      render_apply_move(Renderer *r, const uint16_t cells[GAME_CELLS],
                            const MoveResult *res, Direction dir);

/* Новая партия с кроссфейдом. */
void      render_new_game(Renderer *r, const uint16_t cells[GAME_CELLS]);

void      render_set_overlay(Renderer *r, int kind);
int       render_overlay_kind(const Renderer *r);
double    render_overlay_age(const Renderer *r);

bool      render_busy(const Renderer *r);

void      render_set_anim_speed(Renderer *r, double speed);
void      render_update(Renderer *r, double dt);
void      render_draw(Renderer *r);

/* Показать готовый кадр в окне (BitBlt). */
void      render_present(Renderer *r);

/* Скопировать текущий буфер в произвольный HDC (WM_PRINTCLIENT). */
void      render_blit_to(Renderer *r, HDC dst);

#endif /* RENDER_H */
