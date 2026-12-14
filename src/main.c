/* main.c — режимы .scr (screensaver), окно, ввод, кадровый цикл, поток ИИ. */
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "game.h"
#include "ai.h"
#include "render.h"

#define APP_CLASS      L"2048AIScreenSaver"
#define APP_TITLE      L"2048 AI — автоигра (заставка)"
#define APP_SHORT      L"2048 AI"
#define MUTEX_NAME     L"2048AI_ScreenSaver_SingleInstance"
#define WM_APP_AI      (WM_APP + 1)

#define ANIM_TOTAL_SEC 0.300
#define MOVE_PAUSE_SEC 0.140
#define GRACE_MS       400
#define MOUSE_TOLERANCE 6

typedef enum {
    MODE_CONFIG = 0,
    MODE_SAVER,
    MODE_PREVIEW,
    MODE_PASSWORD,
    MODE_TEST
} AppMode;

typedef struct {
    HWND      hwnd;
    HWND      parent;
    AppMode   mode;
    bool      fullscreen;
    bool      preview;
    bool      test;
    bool      quitting;

    Renderer *renderer;

    Game      game;
    int       game_no;
    int       wins;
    int       best_score;
    int       best_tile;
    int       total_moves;
    bool      win_counted;

    AiStatus  status;
    Direction last_dir;
    double    last_dir_time;

    double    now;
    double    last_frame;
    double    move_applied_at;

    bool      overlay_active;
    double    overlay_start;
    int       overlay_kind;

    CRITICAL_SECTION ai_lock;
    HANDLE    ai_event;
    HANDLE    quit_event;
    HANDLE    ai_thread;
    HWND      ai_hwnd;
    uint16_t  ai_snapshot[GAME_CELLS];
    uint32_t  ai_generation;
    int       ai_budget;
    bool      ai_busy;
    bool      ai_ready;
    Direction ai_dir;
    double    ai_request_time;

    LARGE_INTEGER qpc_freq;
    DWORD     start_tick;
    POINT     mouse_base;
    bool      mouse_base_set;

    int       frames;
    double    test_seconds;
    double    test_start_qpc;
    int       test_moves;
    DWORD     gdi_start;
    DWORD     user_start;
    DWORD     gdi_end;
    DWORD     user_end;
} App;

/* ---------- Утилиты времени ---------- */

static double qpc_now(const App *a)
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)a->qpc_freq.QuadPart;
}

static uint32_t make_seed(const App *a)
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint32_t)GetTickCount() ^ (uint32_t)c.LowPart ^
           ((uint32_t)a->game_no * 0x9e3779b9u);
}

/* ---------- Поток ИИ ---------- */

static DWORD WINAPI ai_thread_proc(LPVOID param)
{
    App *a = (App *)param;
    HANDLE events[2];
    events[0] = a->ai_event;
    events[1] = a->quit_event;

    for (;;) {
        DWORD w = WaitForMultipleObjects(2, events, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 + 1 || w == WAIT_FAILED)
            break;
        if (w != WAIT_OBJECT_0)
            break;

        uint16_t snap[GAME_CELLS];
        uint32_t gen;
        int budget;
        EnterCriticalSection(&a->ai_lock);
        memcpy(snap, a->ai_snapshot, sizeof(snap));
        gen = a->ai_generation;
        budget = a->ai_budget;
        LeaveCriticalSection(&a->ai_lock);

        AiStats st;
        int dir = ai_best_move(snap, budget, &st);

        if (WaitForSingleObject(a->quit_event, 0) == WAIT_OBJECT_0)
            break;
        PostMessageW(a->ai_hwnd, WM_APP_AI, (WPARAM)gen, (LPARAM)dir);
    }
    return 0;
}

static void ai_request(App *a)
{
    if (!a->ai_thread || a->ai_busy)
        return;
    EnterCriticalSection(&a->ai_lock);
    memcpy(a->ai_snapshot, a->game.cells, sizeof(a->ai_snapshot));
    ++a->ai_generation;
    a->ai_budget = a->test ? 20 : (a->preview ? 10 : 90);
    LeaveCriticalSection(&a->ai_lock);

    a->ai_busy = true;
    a->ai_ready = false;
    a->ai_request_time = a->now;
    SetEvent(a->ai_event);
}

/* ---------- Управление партией ---------- */

static void start_new_game(App *a)
{
    ++a->game_no;
    game_init(&a->game, make_seed(a));
    render_new_game(a->renderer, a->game.cells);

    a->overlay_active = false;
    a->win_counted = false;
    a->last_dir_time = -100.0;
    a->last_dir = DIR_LEFT;
    a->move_applied_at = a->now;
    a->ai_ready = false;
    a->ai_busy = false;
    ai_request(a);
}

static void apply_move(App *a, Direction dir)
{
    MoveResult res;
    if (!game_move(&a->game, dir, &res)) {
        a->ai_ready = false;
        a->ai_busy = false;
        ai_request(a);
        return;
    }

    a->last_dir = dir;
    a->last_dir_time = a->now;
    a->move_applied_at = a->now;
    a->ai_ready = false;
    a->ai_busy = false;
    ++a->total_moves;
    if (a->test)
        ++a->test_moves;

    if (a->game.score > a->best_score)
        a->best_score = a->game.score;
    int mt = game_max_tile(&a->game);
    if (mt > a->best_tile)
        a->best_tile = mt;

    render_apply_move(a->renderer, a->game.cells, &res, dir);

    if (a->game.state == GAME_PLAYING)
        ai_request(a);
}

static void app_update(App *a, double dt)
{
    a->now += dt;
    render_update(a->renderer, dt);

    if (a->game.score > a->best_score)
        a->best_score = a->game.score;
    int mt = game_max_tile(&a->game);
    if (mt > a->best_tile)
        a->best_tile = mt;

    /* База курсора фиксируется по окончании грейс-периода. */
    if (a->fullscreen && !a->mouse_base_set &&
        (GetTickCount() - a->start_tick) >= GRACE_MS) {
        POINT p;
        if (GetCursorPos(&p) && ScreenToClient(a->hwnd, &p)) {
            a->mouse_base = p;
            a->mouse_base_set = true;
        }
    }

    /* Страховка от зависшего запроса ИИ. */
    if (a->ai_busy && (a->now - a->ai_request_time) > 3.0) {
        a->ai_busy = false;
        a->ai_ready = false;
        if (a->game.state == GAME_PLAYING)
            ai_request(a);
    }

    /* Старт оверлея после завершения анимации. */
    if (!a->overlay_active && a->game.state != GAME_PLAYING &&
        !render_busy(a->renderer)) {
        int kind = (a->game.state == GAME_WON) ? OVERLAY_WIN : OVERLAY_LOSE;
        render_set_overlay(a->renderer, kind);
        a->overlay_active = true;
        a->overlay_start = a->now;
        a->overlay_kind = kind;
        if (kind == OVERLAY_WIN && !a->win_counted) {
            ++a->wins;
            a->win_counted = true;
        }
    }

    /* Новая партия после оверлея. */
    if (a->overlay_active && (a->now - a->overlay_start) >= 4.0)
        start_new_game(a);

    /* Применение хода: после анимации + пауза. */
    double anim = ANIM_TOTAL_SEC / (a->test ? 4.0 : 1.0);
    if (a->game.state == GAME_PLAYING && !a->overlay_active && a->ai_ready &&
        !render_busy(a->renderer) &&
        (a->now - a->move_applied_at) >= (anim + MOVE_PAUSE_SEC)) {
        Direction d = a->ai_dir;
        a->ai_ready = false;
        apply_move(a, d);
    }

    if (a->overlay_active || a->game.state != GAME_PLAYING)
        a->status = AI_IDLE;
    else if (render_busy(a->renderer))
        a->status = AI_MOVING;
    else
        a->status = AI_THINKING;

    SceneInfo info;
    memset(&info, 0, sizeof(info));
    info.game_no = a->game_no;
    info.wins = a->wins;
    info.score = a->game.score;
    info.best_score = a->best_score;
    info.best_tile = a->best_tile;
    info.moves = a->game.moves;
    info.state = a->game.state;
    info.status = a->status;
    info.last_dir = a->last_dir;
    info.last_dir_age = a->last_dir_time < -50.0 ? -1.0
                                                   : (a->now - a->last_dir_time);
    info.show_countdown = a->overlay_active;
    render_info(a->renderer, &info);
}

/* ---------- Выход ---------- */

static void app_quit(App *a)
{
    if (!a || a->quitting)
        return;
    a->quitting = true;
    if (a->quit_event)
        SetEvent(a->quit_event);
    if (a->hwnd && IsWindow(a->hwnd))
        DestroyWindow(a->hwnd);
}

static void input_quit(App *a)
{
    if (!a->fullscreen)
        return;
    if ((GetTickCount() - a->start_tick) < GRACE_MS)
        return;
    app_quit(a);
}

static void mouse_quit_check(App *a)
{
    if (!a->fullscreen || a->quitting)
        return;
    if ((GetTickCount() - a->start_tick) < GRACE_MS)
        return;

    POINT p;
    if (!GetCursorPos(&p) || !ScreenToClient(a->hwnd, &p))
        return;

    if (!a->mouse_base_set) {
        a->mouse_base = p;
        a->mouse_base_set = true;
        return;
    }
    int dx = (int)p.x - (int)a->mouse_base.x;
    int dy = (int)p.y - (int)a->mouse_base.y;
    if (dx * dx + dy * dy > MOUSE_TOLERANCE * MOUSE_TOLERANCE)
        app_quit(a);
}

/* ---------- Окно ---------- */

static void resize_fullscreen(App *a)
{
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw < 1) vw = GetSystemMetrics(SM_CXSCREEN);
    if (vh < 1) vh = GetSystemMetrics(SM_CYSCREEN);

    SetWindowPos(a->hwnd, HWND_TOPMOST, vx, vy, vw, vh,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    render_resize(a->renderer, vw, vh);

    int cx = GetSystemMetrics(SM_CXSCREEN);
    int cy = GetSystemMetrics(SM_CYSCREEN);
    RECT vp;
    vp.left = -vx;
    vp.top = -vy;
    vp.right = -vx + cx;
    vp.bottom = -vy + cy;
    render_set_viewport(a->renderer, &vp);
}

static void preview_frame(App *a)
{
    if (!a->renderer || !a->parent)
        return;
    if (!IsWindow(a->parent)) {
        app_quit(a);
        return;
    }

    RECT rc;
    GetClientRect(a->parent, &rc);
    if (rc.right < 1) rc.right = 1;
    if (rc.bottom < 1) rc.bottom = 1;
    RECT wr;
    GetWindowRect(a->hwnd, &wr);
    if ((wr.right - wr.left) != rc.right || (wr.bottom - wr.top) != rc.bottom) {
        SetWindowPos(a->hwnd, NULL, 0, 0, rc.right, rc.bottom,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        render_resize(a->renderer, rc.right, rc.bottom);
    }

    double now = qpc_now(a);
    double dt = now - a->last_frame;
    if (dt < 0.0) dt = 0.0;
    if (dt > 0.1) dt = 0.1;
    a->last_frame = now;

    app_update(a, dt);
    render_draw(a->renderer);
    render_present(a->renderer);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    App *a = (App *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        a = (App *)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)a);
        if (a)
            a->hwnd = hwnd;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        if (a && a->renderer)
            render_present(a->renderer);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        if (a && a->renderer) {
            render_draw(a->renderer);
            render_blit_to(a->renderer, (HDC)wp);
        }
        return 0;
    case WM_SETCURSOR:
        if (a && a->fullscreen) {
            SetCursor(NULL);
            return TRUE;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_SYSCOMMAND:
        /* Гашение монитора и запуск хранителя не блокируем. */
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_QUERYENDSESSION:
        if (a)
            app_quit(a);
        return TRUE;
    case WM_CLOSE:
        if (a)
            app_quit(a);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_ACTIVATEAPP:
        if (a && !wp && a->fullscreen &&
            (GetTickCount() - a->start_tick) >= GRACE_MS)
            app_quit(a);
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_MOUSEWHEEL:
        if (a)
            input_quit(a);
        return 0;
    case WM_MOUSEMOVE:
        if (a)
            mouse_quit_check(a);
        return 0;
    case WM_TIMER:
        if (a && a->preview && wp == 1)
            preview_frame(a);
        return 0;
    case WM_SIZE:
        if (a && a->renderer && wp != SIZE_MINIMIZED) {
            int w = LOWORD(lp);
            int h = HIWORD(lp);
            if (w > 0 && h > 0)
                render_resize(a->renderer, w, h);
        }
        return 0;
    case WM_DISPLAYCHANGE:
        if (a && a->fullscreen && a->renderer)
            resize_fullscreen(a);
        return 0;
    case WM_APP_AI:
        if (a && (uint32_t)wp == a->ai_generation) {
            a->ai_busy = false;
            if ((int)lp >= 0 && (int)lp < 4) {
                a->ai_dir = (Direction)(int)lp;
                a->ai_ready = true;
            }
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ---------- Разбор командной строки ---------- */

static int split_args(wchar_t *cmd, wchar_t **argv, int max)
{
    int n = 0;
    wchar_t *p = cmd;
    while (*p && n < max) {
        while (*p == L' ' || *p == L'\t')
            ++p;
        if (!*p)
            break;
        if (*p == L'"') {
            ++p;
            argv[n++] = p;
            while (*p && *p != L'"')
                ++p;
            if (*p)
                *p++ = 0;
        } else {
            argv[n++] = p;
            while (*p && *p != L' ' && *p != L'\t')
                ++p;
            if (*p)
                *p++ = 0;
        }
    }
    return n;
}

static HWND parse_hwnd(const wchar_t *s, const wchar_t *next)
{
    const wchar_t *p = s;
    if (!p || !*p)
        p = next;
    if (!p || !*p)
        return NULL;
    while (*p == L' ' || *p == L':')
        ++p;
    int base = 10;
    if (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) {
        base = 16;
        p += 2;
    }
    unsigned long v = wcstoul(p, NULL, base);
    return (HWND)(ULONG_PTR)v;
}

static double parse_seconds(const wchar_t *s, const wchar_t *next)
{
    const wchar_t *p = s;
    if (!p || !*p)
        p = next;
    if (!p || !*p)
        return 12.0;
    while (*p == L' ' || *p == L':')
        ++p;
    double v = wcstod(p, NULL);
    if (v < 3.0) v = 3.0;
    if (v > 120.0) v = 120.0;
    return v;
}

static void parse_command_line(App *a)
{
    wchar_t buf[2048];
    const wchar_t *cmd = GetCommandLineW();
    wcsncpy(buf, cmd ? cmd : L"", 2047);
    buf[2047] = 0;

    wchar_t *argv[8];
    int argc = split_args(buf, argv, 8);

    a->mode = MODE_CONFIG;
    a->parent = NULL;
    a->test_seconds = 12.0;

    if (argc < 2)
        return;

    const wchar_t *arg = argv[1];
    if (arg[0] != L'/' && arg[0] != L'-')
        return;

    const wchar_t *body = arg + 1;

    if (_wcsicmp(body, L"s") == 0) {
        a->mode = MODE_SAVER;
    } else if (_wcsicmp(body, L"p") == 0) {
        a->mode = MODE_PREVIEW;
        a->parent = parse_hwnd(L"", argc > 2 ? argv[2] : NULL);
    } else if (_wcsnicmp(body, L"p:", 2) == 0) {
        a->mode = MODE_PREVIEW;
        a->parent = parse_hwnd(body + 2, argc > 2 ? argv[2] : NULL);
    } else if (_wcsicmp(body, L"c") == 0) {
        a->mode = MODE_CONFIG;
        a->parent = parse_hwnd(L"", argc > 2 ? argv[2] : NULL);
    } else if (_wcsnicmp(body, L"c:", 2) == 0) {
        a->mode = MODE_CONFIG;
        a->parent = parse_hwnd(body + 2, argc > 2 ? argv[2] : NULL);
    } else if (_wcsicmp(body, L"a") == 0 ||
               _wcsnicmp(body, L"a:", 2) == 0) {
        a->mode = MODE_PASSWORD;
    } else if (_wcsnicmp(body, L"test", 4) == 0) {
        a->mode = MODE_TEST;
        const wchar_t *rest = body + 4;
        a->test_seconds = parse_seconds(rest, argc > 2 ? argv[2] : NULL);
    }
}

/* ---------- Инициализация, циклы, режимы ---------- */

static bool register_app_class(HINSTANCE hInst)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.hCursor = NULL;
    wc.hbrBackground = NULL;
    wc.lpszClassName = APP_CLASS;
    return RegisterClassExW(&wc) != 0;
}

static bool app_runtime_init(App *a)
{
    a->game_no = 1;
    a->last_dir_time = -100.0;
    a->last_dir = DIR_LEFT;
    a->status = AI_THINKING;
    a->ai_budget = 90;

    InitializeCriticalSection(&a->ai_lock);
    a->ai_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    a->quit_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!a->ai_event || !a->quit_event)
        return false;

    QueryPerformanceFrequency(&a->qpc_freq);
    if (a->qpc_freq.QuadPart == 0)
        return false;
    return true;
}

static void app_runtime_shutdown(App *a)
{
    if (a->quit_event)
        SetEvent(a->quit_event);
    if (a->ai_thread) {
        WaitForSingleObject(a->ai_thread, 2000);
        CloseHandle(a->ai_thread);
        a->ai_thread = NULL;
    }
    if (a->renderer) {
        render_destroy(a->renderer);
        a->renderer = NULL;
    }
    DeleteCriticalSection(&a->ai_lock);
    if (a->ai_event) {
        CloseHandle(a->ai_event);
        a->ai_event = NULL;
    }
    if (a->quit_event) {
        CloseHandle(a->quit_event);
        a->quit_event = NULL;
    }
}

static void start_ai_thread(App *a)
{
    a->ai_hwnd = a->hwnd;
    a->ai_thread = CreateThread(NULL, 0, ai_thread_proc, a, 0, NULL);
    if (a->ai_thread)
        SetThreadPriority(a->ai_thread, THREAD_PRIORITY_BELOW_NORMAL);
}

static int run_render_loop(App *a, double fps)
{
    MSG msg;
    a->last_frame = qpc_now(a);
    double next_frame = a->last_frame;

    while (!a->quitting) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                a->quitting = true;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (a->quitting)
            break;

        double frame_start = qpc_now(a);
        double dt = frame_start - a->last_frame;
        if (dt < 0.0) dt = 0.0;
        if (dt > 0.05) dt = 0.05;
        a->last_frame = frame_start;

        app_update(a, dt);
        render_draw(a->renderer);
        render_present(a->renderer);
        ++a->frames;

        if (a->test && (qpc_now(a) - a->test_start_qpc) >= a->test_seconds) {
            a->quitting = true;
            break;
        }

        double spent = qpc_now(a) - frame_start;
        double target = next_frame + 1.0 / fps;
        for (;;) {
            double remain = target - qpc_now(a);
            if (remain <= 0.001)
                break;
            if (remain > 0.004)
                Sleep((DWORD)((remain - 0.001) * 1000.0));
            else
                Sleep(1);
        }
        next_frame = target;
        if (next_frame < qpc_now(a) - 0.05)
            next_frame = qpc_now(a);
        (void)spent;
    }
    return 0;
}

static int run_saver(App *a, HINSTANCE hInst)
{
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw < 1) vw = GetSystemMetrics(SM_CXSCREEN);
    if (vh < 1) vh = GetSystemMetrics(SM_CYSCREEN);

    a->fullscreen = true;
    a->hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, APP_CLASS,
                              APP_TITLE, WS_POPUP, vx, vy, vw, vh,
                              NULL, NULL, hInst, a);
    if (!a->hwnd)
        return 1;

    a->renderer = render_create(a->hwnd, vw, vh, false, true);
    if (!a->renderer)
        return 1;

    int cx = GetSystemMetrics(SM_CXSCREEN);
    int cy = GetSystemMetrics(SM_CYSCREEN);
    RECT vp;
    vp.left = -vx;
    vp.top = -vy;
    vp.right = -vx + cx;
    vp.bottom = -vy + cy;
    render_set_viewport(a->renderer, &vp);

    game_init(&a->game, make_seed(a));
    render_board(a->renderer, a->game.cells);
    a->move_applied_at = 0.0;

    start_ai_thread(a);
    ai_request(a);

    a->start_tick = GetTickCount();
    ShowWindow(a->hwnd, SW_SHOW);
    SetWindowPos(a->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetForegroundWindow(a->hwnd);
    SetFocus(a->hwnd);
    SetCursor(NULL);

    POINT base;
    if (GetCursorPos(&base) && ScreenToClient(a->hwnd, &base)) {
        a->mouse_base = base;
        a->mouse_base_set = true;
    }

    run_render_loop(a, 60.0);
    return 0;
}

static int run_preview(App *a, HINSTANCE hInst)
{
    if (!a->parent || !IsWindow(a->parent))
        return 0;

    a->preview = true;
    RECT rc;
    GetClientRect(a->parent, &rc);
    int w = rc.right > 0 ? rc.right : 1;
    int h = rc.bottom > 0 ? rc.bottom : 1;

    a->hwnd = CreateWindowExW(0, APP_CLASS, L"", WS_CHILD | WS_VISIBLE,
                              0, 0, w, h, a->parent, NULL, hInst, a);
    if (!a->hwnd)
        return 0;

    a->renderer = render_create(a->hwnd, w, h, true, false);
    if (!a->renderer)
        return 0;

    game_init(&a->game, make_seed(a));
    render_board(a->renderer, a->game.cells);
    a->move_applied_at = 0.0;

    start_ai_thread(a);
    ai_request(a);
    SetTimer(a->hwnd, 1, 50, NULL);
    a->last_frame = qpc_now(a);

    MSG msg;
    while (!a->quitting) {
        BOOL r = GetMessageW(&msg, NULL, 0, 0);
        if (r <= 0)
            break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (a->hwnd && IsWindow(a->hwnd))
        KillTimer(a->hwnd, 1);
    return 0;
}

static void write_test_log(App *a, int ok)
{
    wchar_t wbuf[1024];
    wsprintfW(wbuf,
              L"2048 AI selftest\r\n"
              L"duration_ms=%d\r\n"
              L"frames=%d\r\n"
              L"moves=%d\r\n"
              L"games=%d\r\n"
              L"gdi_start=%d\r\n"
              L"gdi_end=%d\r\n"
              L"user_start=%d\r\n"
              L"user_end=%d\r\n"
              L"result=%s\r\n",
              (int)((qpc_now(a) - a->test_start_qpc) * 1000.0),
              a->frames, a->test_moves, a->game_no,
              (int)a->gdi_start, (int)a->gdi_end,
              (int)a->user_start, (int)a->user_end,
              ok ? L"OK" : L"FAIL");

    char ubuf[2048];
    int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, ubuf,
                                (int)sizeof(ubuf), NULL, NULL);
    if (n <= 0)
        return;

    HANDLE h = CreateFileW(L"build\\selftest.log", GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        CreateDirectoryW(L"build", NULL);
        h = CreateFileW(L"build\\selftest.log", GENERIC_WRITE, 0, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, ubuf, (DWORD)(n - 1), &written, NULL);
        CloseHandle(h);
    }
}

static int run_test(App *a, HINSTANCE hInst)
{
    a->test = true;

    RECT rc;
    rc.left = 0;
    rc.top = 0;
    rc.right = 960;
    rc.bottom = 720;
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    a->hwnd = CreateWindowExW(0, APP_CLASS, L"2048 AI — самотест",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              rc.right - rc.left, rc.bottom - rc.top,
                              NULL, NULL, hInst, a);
    if (!a->hwnd)
        return 1;

    ShowWindow(a->hwnd, SW_SHOW);

    RECT cr;
    GetClientRect(a->hwnd, &cr);
    int cw = cr.right > 0 ? cr.right : 960;
    int ch = cr.bottom > 0 ? cr.bottom : 720;

    a->renderer = render_create(a->hwnd, cw, ch, false, false);
    if (!a->renderer)
        return 1;
    render_set_anim_speed(a->renderer, 4.0);

    game_init(&a->game, make_seed(a));
    render_board(a->renderer, a->game.cells);
    a->move_applied_at = 0.0;

    a->gdi_start = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    a->user_start = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    start_ai_thread(a);
    ai_request(a);

    a->test_start_qpc = qpc_now(a);
    run_render_loop(a, 60.0);

    a->gdi_end = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    a->user_end = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    int ok = (a->frames >= 300) &&
             (a->test_moves >= 15) &&
             (a->gdi_end <= a->gdi_start + 8) &&
             (a->user_end <= a->user_start + 4);

    write_test_log(a, ok);
    return ok ? 0 : 1;
}

/* ---------- Точка входа ---------- */

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdLine, int nShow)
{
    (void)hPrev;
    (void)cmdLine;
    (void)nShow;

    App app;
    memset(&app, 0, sizeof(app));
    parse_command_line(&app);

    if (app.mode == MODE_PASSWORD)
        return 0;

    if (app.mode == MODE_CONFIG) {
        HWND parent = (app.parent && IsWindow(app.parent)) ? app.parent : NULL;
        MessageBoxW(parent,
                    L"2048 AI — автоигра (заставка)\n\n"
                    L"Компьютер сам играет в 2048 сильным expectimax-ИИ: "
                    L"анимации ходов, счёт, статистика сессии, "
                    L"автоматический перезапуск партии.\n\n"
                    L"Настроек нет.",
                    APP_SHORT, MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    HANDLE mutex = NULL;
    if (app.mode == MODE_SAVER) {
        mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
        if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mutex);
            return 0;
        }
    }

    if (!app_runtime_init(&app)) {
        if (mutex) {
            ReleaseMutex(mutex);
            CloseHandle(mutex);
        }
        return 1;
    }
    if (!register_app_class(hInst)) {
        app_runtime_shutdown(&app);
        if (mutex) {
            ReleaseMutex(mutex);
            CloseHandle(mutex);
        }
        return 1;
    }

    ai_init();
    timeBeginPeriod(1);

    int code = 1;
    if (app.mode == MODE_SAVER)
        code = run_saver(&app, hInst);
    else if (app.mode == MODE_PREVIEW)
        code = run_preview(&app, hInst);
    else if (app.mode == MODE_TEST)
        code = run_test(&app, hInst);

    timeEndPeriod(1);
    app_runtime_shutdown(&app);

    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }

    SetCursor(LoadCursorW(NULL, IDC_ARROW));
    return code;
}

