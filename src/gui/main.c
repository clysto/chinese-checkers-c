#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <raylib.h>
#include <rlgl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../checkers.h"
#include "../search.h"

#if defined(__APPLE__)
#include "macos_resize.h"
#endif

#define SCREEN_WIDTH 400
#define SCREEN_HEIGHT 640
#define MIN_SCREEN_WIDTH 320
#define MIN_SCREEN_HEIGHT 480
#define MIN_SCALE 0.35f
#define SQRT3 (1.7320508075688772)
#define BAR_H 78
#define HIST_CAP 256

#if !defined(__APPLE__)
/* GLFW is compiled into raylib. The prebuilt shared library does not export it,
 * so the declaration is weak: a static link resolves the real callback, and a
 * dylib-only link leaves the pointer null and still builds. macOS live resize
 * does not use this hook (see macos_resize.m). */
typedef struct GLFWwindow GLFWwindow;
typedef void (*glfw_refresh_fun)(GLFWwindow *window);

#if defined(__GNUC__) || defined(__clang__)
#define RAYLIB_WEAK __attribute__((weak))
#else
#define RAYLIB_WEAK
#endif

RAYLIB_WEAK glfw_refresh_fun glfwSetWindowRefreshCallback(GLFWwindow *window,
                                                         glfw_refresh_fun callback);
#endif

struct game_t game;
int selected = -1;
enum color_t player_color = PIECE_RED;
uint128_t selected_moves = 0;
struct move_t ai_last_move = {-1, -1};
bool game_over = false;

struct played_t {
  struct move_t move;
  enum color_t side;
  /* Search score from the AI's point of view after this move, or none yet. */
  bool has_score;
  int ai_score;
};

static struct played_t history[HIST_CAP];
static int history_len = 0;
static uint64_t pos_hist[HIST_CAP];
static int pos_hist_len = 0;
/* Last completed AI search. Cleared until the first one finishes, and by New. */
static bool hud_has_score = false;
static int hud_ai_score = 0;

static pthread_mutex_t result_mu = PTHREAD_MUTEX_INITIALIZER;
static struct move_t result_move = {-1, -1};
static int result_gen = -1;
static bool result_ready = false;
static bool search_inflight = false;
static int search_generation = 0;
static atomic_bool search_cancel = false;
static pthread_t search_thread_id;
static bool search_joinable = false;
static bool ai_needed = false;
static bool modal_open = false;
static bool frame_busy = false;
/* 0: one worker per hardware thread. Set from -t / --threads before any search. */
static int ai_threads = 0;

static struct search_info_t result_info;
static int64_t result_ms = 0;

struct search_job {
  struct game_t snapshot;
  int gen;
  int hist_len;
  uint64_t hist[HIST_CAP];
};

static inline void rotate60(float *x, float *y) {
  float x0 = *x;
  float y0 = *y;
  *x = x0 * 0.5f - y0 * SQRT3 / 2;
  *y = x0 * SQRT3 / 2 + y0 * 0.5f;
}

#define foreach_circle(x, y, radius, gap, p)                                   \
  for (p = 0; x = (p % 9) * (2 * radius + gap) + (p / 9) * (radius + gap / 2), \
      y = (p / 9) * (2 * radius + gap) * SQRT3 / 2, rotate60(&x, &y),          \
      y -= 8 * (2 * radius + gap) * SQRT3 / 2, p < 81;                         \
       p++)

static void clear_hud_score(void) {
  hud_has_score = false;
  hud_ai_score = 0;
}

static void restore_hud_score(void) {
  if (history_len <= 0) {
    clear_hud_score();
    return;
  }
  hud_has_score = history[history_len - 1].has_score;
  hud_ai_score = history[history_len - 1].ai_score;
}

static void reset_position(void) {
  init_game(&game);
  history_len = 0;
  pos_hist_len = 0;
  clear_hud_score();
  selected = -1;
  selected_moves = 0;
  ai_last_move = (struct move_t){-1, -1};
  game_over = false;
}

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void log_ai_move(struct move_t move, const struct search_info_t *info, int64_t elapsed_ms) {
  if (elapsed_ms < 1) {
    elapsed_ms = 1;
  }
  double nps = (double)info->nodes * 1000.0 / (double)elapsed_ms;
  printf("move %02d->%02d  depth %d  time %lld ms  nodes %llu  threads %d  nps %.0f  score %+d\n",
         move.src, move.dst, info->depth, (long long)elapsed_ms, (unsigned long long)info->nodes,
         info->threads, nps, info->score);
  fflush(stdout);
}

static void *search_thread(void *arg) {
  struct search_job *job = arg;
  struct move_t best = {-1, -1};
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = 5000;
  lim.max_depth = 24;
  lim.threads = ai_threads;
  lim.history = job->hist;
  lim.history_len = job->hist_len;
  lim.cancel = &search_cancel;
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  int64_t t0 = now_ms();
  think(&job->snapshot, &best, &lim, &info);
  int64_t elapsed = now_ms() - t0;

  pthread_mutex_lock(&result_mu);
  if (job->gen == search_generation && best.src >= 0 &&
      !atomic_load(&search_cancel)) {
    result_move = best;
    result_info = info;
    result_ms = elapsed;
    result_gen = job->gen;
    result_ready = true;
  }
  search_inflight = false;
  pthread_mutex_unlock(&result_mu);
  free(job);
  return NULL;
}

static void join_search_thread(void) {
  pthread_mutex_lock(&result_mu);
  bool joinable = search_joinable;
  pthread_t id = search_thread_id;
  if (joinable) {
    search_joinable = false;
  }
  pthread_mutex_unlock(&result_mu);
  if (joinable) {
    pthread_join(id, NULL);
  }
}

static void start_search(void) {
  pthread_mutex_lock(&result_mu);
  if (search_inflight || game_over) {
    pthread_mutex_unlock(&result_mu);
    return;
  }
  bool join_old = search_joinable;
  pthread_t old_id = search_thread_id;
  if (join_old) {
    search_joinable = false;
  }
  pthread_mutex_unlock(&result_mu);
  if (join_old) {
    pthread_join(old_id, NULL);
  }

  pthread_mutex_lock(&result_mu);
  if (search_inflight || game_over) {
    pthread_mutex_unlock(&result_mu);
    return;
  }
  struct search_job *job = malloc(sizeof(*job));
  if (job == NULL) {
    pthread_mutex_unlock(&result_mu);
    return;
  }
  job->snapshot = game;
  job->gen = search_generation;
  job->hist_len = pos_hist_len;
  if (job->hist_len > HIST_CAP) {
    job->hist_len = HIST_CAP;
  }
  memcpy(job->hist, pos_hist, (size_t)job->hist_len * sizeof(uint64_t));
  search_inflight = true;
  result_ready = false;
  atomic_store(&search_cancel, false);
  pthread_mutex_unlock(&result_mu);

  pthread_t thread_id;
  if (pthread_create(&thread_id, NULL, search_thread, job) != 0) {
    pthread_mutex_lock(&result_mu);
    search_inflight = false;
    pthread_mutex_unlock(&result_mu);
    free(job);
    return;
  }
  pthread_mutex_lock(&result_mu);
  search_thread_id = thread_id;
  search_joinable = true;
  pthread_mutex_unlock(&result_mu);
}

static void request_new_game(void) {
  atomic_store(&search_cancel, true);
  pthread_mutex_lock(&result_mu);
  search_generation++;
  result_ready = false;
  reset_position();
  ai_needed = player_color == PIECE_GREEN;
  pthread_mutex_unlock(&result_mu);
}

static void choose_color(enum color_t color) {
  player_color = color;
  modal_open = false;
  request_new_game();
}

static void push_history_and_apply(struct move_t move) {
  if (pos_hist_len < HIST_CAP) {
    pos_hist[pos_hist_len++] = game.hash;
  }
  if (history_len < HIST_CAP) {
    history[history_len].move = move;
    history[history_len].side = game.turn;
    history[history_len].has_score = hud_has_score;
    history[history_len].ai_score = hud_ai_score;
    history_len++;
  }
  game_apply_move(&game, &move);
}

static void undo_turn(void) {
  pthread_mutex_lock(&result_mu);
  if (search_inflight) {
    atomic_store(&search_cancel, true);
    search_generation++;
    result_ready = false;
  }
  pthread_mutex_unlock(&result_mu);
  if (history_len <= 0) {
    return;
  }
  game_undo_move(&game, &history[history_len - 1].move);
  history_len--;
  if (pos_hist_len > 0) {
    pos_hist_len--;
  }
  if (history_len > 0 && history[history_len - 1].side == player_color) {
    game_undo_move(&game, &history[history_len - 1].move);
    history_len--;
    if (pos_hist_len > 0) {
      pos_hist_len--;
    }
  }
  ai_last_move = (struct move_t){-1, -1};
  selected = -1;
  selected_moves = 0;
  restore_hud_score();
  game_over = is_game_over(&game);
  if (!game_over && game.turn != player_color) {
    ai_needed = true;
  }
}

static void poll_search(void) {
  pthread_mutex_lock(&result_mu);
  bool finished = search_joinable && !search_inflight;
  pthread_mutex_unlock(&result_mu);
  if (finished) {
    join_search_thread();
  }

  struct move_t move = {-1, -1};
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  int64_t elapsed = 0;
  int gen = -1;
  bool ready = false;
  bool inflight = false;

  pthread_mutex_lock(&result_mu);
  inflight = search_inflight;
  if (result_ready && result_gen == search_generation) {
    ready = true;
    move = result_move;
    info = result_info;
    elapsed = result_ms;
    gen = result_gen;
    result_ready = false;
  }
  pthread_mutex_unlock(&result_mu);

  if (ready && gen == search_generation && game.turn != player_color && !game_over &&
      game_is_move_valid(&game, &move)) {
    /* info.score is from the side to move, which is the AI. Record it before
     * the history entry so Undo can put this exact value back. */
    hud_has_score = true;
    hud_ai_score = info.score;
    push_history_and_apply(move);
    ai_last_move = move;
    selected = -1;
    selected_moves = 0;
    game_over = is_game_over(&game);
    log_ai_move(move, &info, elapsed);
  }

  if (!inflight && ai_needed && !game_over && game.turn != player_color) {
    ai_needed = false;
    start_search();
  }
}

static void handle_click(int p) {
  pthread_mutex_lock(&result_mu);
  bool busy = search_inflight;
  pthread_mutex_unlock(&result_mu);
  if (game.turn != player_color || game_over || busy) {
    return;
  }
  bool own = player_color == PIECE_RED ? ((game.board.red >> p) & 1)
                                       : ((game.board.green >> p) & 1);
  if (own) {
    selected = p;
    selected_moves = 0;
    struct move_t buf[MAX_MOVES];
    int n = gen_moves(&game.board, MASK_AT(selected), buf, MAX_MOVES);
    for (int i = 0; i < n; i++) {
      selected_moves |= MASK_AT(buf[i].dst);
    }
    return;
  }
  if ((selected_moves >> p) & 1) {
    struct move_t move = {(int8_t)selected, (int8_t)p};
    push_history_and_apply(move);
    selected = -1;
    selected_moves = 0;
    ai_last_move = (struct move_t){-1, -1};
    game_over = is_game_over(&game);
    if (!game_over) {
      atomic_store(&search_cancel, true);
      pthread_mutex_lock(&result_mu);
      search_generation++;
      result_ready = false;
      pthread_mutex_unlock(&result_mu);
      ai_needed = true;
    }
    return;
  }
  selected = -1;
  selected_moves = 0;
}

void draw_board_background(Vector2 *points, float r) {
  Vector2 points2[9];
  Vector2 center;
  center.x = (points[0].x + points[2].x) / 2;
  center.y = (points[0].y + points[2].y) / 2;

  for (int i = 0; i < 4; i++) {
    DrawCircleV(points[i], r, GetColor(0x4b3110ff));
  }

  points2[0].x = points[0].x - r * SQRT3 / 2;
  points2[0].y = points[0].y - r / 2;
  points2[1].x = points[0].x + r * SQRT3 / 2;
  points2[1].y = points[0].y - r / 2;

  points2[2].x = points[1].x + r * SQRT3 / 2;
  points2[2].y = points[1].y - r / 2;
  points2[3].x = points[1].x + r * SQRT3 / 2;
  points2[3].y = points[1].y + r / 2;

  points2[4].x = points[2].x + r * SQRT3 / 2;
  points2[4].y = points[2].y + r / 2;
  points2[5].x = points[2].x - r * SQRT3 / 2;
  points2[5].y = points[2].y + r / 2;

  points2[6].x = points[3].x - r * SQRT3 / 2;
  points2[6].y = points[3].y + r / 2;
  points2[7].x = points[3].x - r * SQRT3 / 2;
  points2[7].y = points[3].y - r / 2;

  points2[8] = points2[0];

  rlBegin(RL_TRIANGLES);
  rlColor4ub(0x4b, 0x31, 0x10, 0xff);
  for (int i = 0; i < 8; i++) {
    rlVertex2f(center.x, center.y);
    rlVertex2f(points2[i + 1].x, points2[i + 1].y);
    rlVertex2f(points2[i].x, points2[i].y);
  }
  rlEnd();
}

void gui_draw_circle(float x, float y, float radius, int p) {
  float ring_thickness = radius * (3.5f / 15.0f);
  if (ring_thickness < 1.5f) {
    ring_thickness = 1.5f;
  }
  if (ring_thickness > radius - 1.0f) {
    ring_thickness = radius - 1.0f;
  }

  if ((game.board.red >> p) & 1) {
    if (p == selected) {
      DrawCircleV((Vector2){x, y}, radius, GetColor(0xffafafff));
      DrawCircleV((Vector2){x, y}, radius - ring_thickness, GetColor(0xe50000ff));
    } else {
      DrawCircleV((Vector2){x, y}, radius, GetColor(0xe50000ff));
    }
  } else if ((game.board.green >> p) & 1) {
    if (p == selected) {
      DrawCircleV((Vector2){x, y}, radius, GetColor(0xcfffcfff));
      DrawCircleV((Vector2){x, y}, radius - ring_thickness, GetColor(0x35cc35ff));
    } else {
      DrawCircleV((Vector2){x, y}, radius, GetColor(0x35cc35ff));
    }
  } else {
    if ((selected_moves >> p) & 1) {
      DrawCircleV((Vector2){x, y}, radius, GetColor(0xd6b17dff));
    } else {
      DrawCircleV((Vector2){x, y}, radius, GetColor(0x977d5aff));
    }
  }
}

static void draw_turn_indicator(Vector2 *corners, float r, float gap) {
  if (game_over) {
    return;
  }
  if (game.turn != PIECE_RED && game.turn != PIECE_GREEN) {
    return;
  }

  float min_x = corners[0].x;
  float max_x = corners[0].x;
  float min_y = corners[0].y;
  float max_y = corners[0].y;
  for (int i = 1; i < 4; i++) {
    if (corners[i].x < min_x) min_x = corners[i].x;
    if (corners[i].x > max_x) max_x = corners[i].x;
    if (corners[i].y < min_y) min_y = corners[i].y;
    if (corners[i].y > max_y) max_y = corners[i].y;
  }

  float row_step = (2.0f * r + gap) * SQRT3 / 2.0f;
  float edge_offset = -4 * r;
  float indicator_x;
  float indicator_y;
  if (game.turn == player_color) {
    indicator_x = max_x + edge_offset;
    indicator_y = max_y - row_step;
  } else {
    indicator_x = min_x - edge_offset;
    indicator_y = min_y + row_step;
  }

  float indicator_radius = 0.45f * r;
  if (indicator_radius < 3.0f) {
    indicator_radius = 3.0f;
  }

  float t = (float)GetTime();
  float phase = 0.5f + 0.5f * sinf(6.28318530718f * t);
  float alpha = 0.35f + phase * 0.65f;
  Color base = GetColor(0x6b4423ff);
  DrawCircleV((Vector2){indicator_x, indicator_y}, indicator_radius, ColorAlpha(base, alpha));
}

static bool ui_button(Rectangle r, const char *label, bool enabled, bool input) {
  Vector2 mouse = GetMousePosition();
  bool hot = enabled && CheckCollisionPointRec(mouse, r);
  Color bg = GetColor(0x4b3110ff);
  if (!enabled) {
    bg = GetColor(0x4b311088);
  } else if (hot) {
    bg = GetColor(0x6b4423ff);
  }
  DrawRectangleRounded(r, 0.4f, 6, bg);
  int size = 18;
  int tw = MeasureText(label, size);
  Color fg = enabled ? GetColor(0xfff6e8ff) : GetColor(0xfff6e888);
  DrawText(label, (int)(r.x + (r.width - tw) / 2), (int)(r.y + (r.height - size) / 2.0f), size, fg);
  return input && hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

static bool color_button(Rectangle r, const char *label, Color fill, Color hot, Color marble_color,
                          bool input) {
  Vector2 mouse = GetMousePosition();
  bool over = CheckCollisionPointRec(mouse, r);
  DrawRectangleRounded(r, 0.28f, 8, over ? hot : fill);
  float radius = r.height * 0.28f;
  Vector2 marble = {r.x + 22.0f, r.y + r.height * 0.5f};
  DrawCircleV(marble, radius + 2.0f, GetColor(0xfff6e8ff));
  DrawCircleV(marble, radius, marble_color);
  int size = 20;
  int tw = MeasureText(label, size);
  float text_x = marble.x + radius + 10.0f;
  float text_w = r.x + r.width - 8.0f - text_x;
  if (text_w > tw) {
    text_x += (text_w - tw) * 0.5f;
  }
  DrawText(label, (int)text_x, (int)(r.y + (r.height - size) / 2.0f), size, GetColor(0xfff6e8ff));
  return input && over && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

/* Mate scores sit within MAX_PLY * 4 of +/-SCORE_WIN, matching search.c. */
static bool hud_mate_score(int score) {
  int bound = SCORE_WIN - MAX_PLY * 4;
  return score >= bound || score <= -bound;
}

/* SCORE_NAN is INT_MIN; negating it is undefined. */
static int flip_score(int score) {
  if (score == SCORE_NAN) {
    return SCORE_NAN;
  }
  return -score;
}

static void format_hud_score(char *dst, size_t cap, const char *who, int score) {
  if (score == SCORE_NAN) {
    snprintf(dst, cap, "%s: --", who);
    return;
  }
  if (hud_mate_score(score)) {
    if (score > 0) {
      int plies = SCORE_WIN - score;
      if (plies <= 0) {
        snprintf(dst, cap, "%s: Win", who);
      } else {
        snprintf(dst, cap, "%s: M%d", who, plies);
      }
    } else {
      int plies = SCORE_WIN + score;
      if (plies <= 0) {
        snprintf(dst, cap, "%s: Lose", who);
      } else {
        snprintf(dst, cap, "%s: -M%d", who, plies);
      }
    }
    return;
  }
  if (score == 0) {
    snprintf(dst, cap, "%s: 0", who);
    return;
  }
  snprintf(dst, cap, "%s: %+d", who, score);
}

static void draw_score_hud(float scale) {
  unsigned int ai_rgb;
  unsigned int you_rgb;
  if (player_color == PIECE_RED) {
    you_rgb = 0xe50000ff;
    ai_rgb = 0x35cc35ff;
  } else {
    you_rgb = 0x35cc35ff;
    ai_rgb = 0xe50000ff;
  }

  float s = scale;
  if (s < 0.85f) {
    s = 0.85f;
  }
  if (s > 1.8f) {
    s = 1.8f;
  }
  int font = (int)(16.0f * s + 0.5f);
  if (font < 14) {
    font = 14;
  }
  if (font > 28) {
    font = 28;
  }
  float pad = 10.0f * s;
  if (pad < 8.0f) {
    pad = 8.0f;
  }
  float dot_r = (float)font * 0.28f;
  if (dot_r < 4.0f) {
    dot_r = 4.0f;
  }
  float text_x = pad + dot_r * 2.0f + 8.0f;
  float line = (float)font + 7.0f;
  Color ink = GetColor(0x3d2814ff);
  Color ring = GetColor(0x3d2814ff);

  char ai_line[48];
  char you_line[48];
  if (!hud_has_score) {
    snprintf(ai_line, sizeof(ai_line), "AI: --");
    snprintf(you_line, sizeof(you_line), "You: --");
  } else {
    format_hud_score(ai_line, sizeof(ai_line), "AI", hud_ai_score);
    format_hud_score(you_line, sizeof(you_line), "You", flip_score(hud_ai_score));
  }

  float cy0 = pad + (float)font * 0.45f;
  float cy1 = pad + line + (float)font * 0.45f;
  float cx = pad + dot_r;
  DrawCircleV((Vector2){cx, cy0}, dot_r + 1.5f, ring);
  DrawCircleV((Vector2){cx, cy0}, dot_r, GetColor(ai_rgb));
  DrawText(ai_line, (int)text_x, (int)pad, font, ink);
  DrawCircleV((Vector2){cx, cy1}, dot_r + 1.5f, ring);
  DrawCircleV((Vector2){cx, cy1}, dot_r, GetColor(you_rgb));
  DrawText(you_line, (int)text_x, (int)(pad + line), font, ink);
}

static const char *status_text(bool searching) {
  if (game_over) {
    bool red_won = game.board.red == INITIAL_GREEN;
    bool i_won = player_color == PIECE_RED ? red_won : !red_won;
    return i_won ? "You win" : "AI wins";
  }
  if (searching || game.turn != player_color) {
    return "AI thinking";
  }
  return "Your turn";
}

static void draw_bottom_bar(int w, int h, bool searching, bool input, int *action) {
  float top = (float)(h - BAR_H);
  DrawRectangle(0, (int)top, w, BAR_H, GetColor(0x3d2814ff));
  DrawLine(0, (int)top, w, (int)top, GetColor(0x2a1a0cff));

  const char *status = status_text(searching);
  int tw = MeasureText(status, 18);
  DrawText(status, (w - tw) / 2, (int)top + 8, 18, GetColor(0xfff4dfff));

  float bw = 104.0f;
  float gap = 18.0f;
  float total = bw * 2.0f + gap;
  float x = ((float)w - total) / 2.0f;
  float y = top + 36.0f;
  Rectangle bnew = {x, y, bw, 32};
  Rectangle bundo = {x + bw + gap, y, bw, 32};
  bool can_undo = !searching && history_len > 0;
  if (ui_button(bnew, "New", true, input)) {
    *action = 1;
  }
  if (ui_button(bundo, "Undo", can_undo, input)) {
    *action = 2;
  }
}

static void draw_new_game_modal(int w, int h, bool input, int *action) {
  DrawRectangle(0, 0, w, h, (Color){32, 18, 6, 150});

  float pad = 18.0f;
  float mw = 300.0f;
  float mh = pad + 24.0f + 10.0f + 18.0f + 14.0f + 48.0f + 16.0f + 36.0f + pad;
  if (mw > (float)w - 24.0f) {
    mw = (float)w - 24.0f;
  }
  if (mh > (float)h - 24.0f) {
    mh = (float)h - 24.0f;
  }
  Rectangle box = {((float)w - mw) / 2.0f, ((float)h - mh) / 2.0f, mw, mh};
  DrawRectangleRounded(box, 0.08f, 8, GetColor(0xfff6e8ff));
  DrawRectangleRoundedLinesEx(box, 0.08f, 8, 2.0f, GetColor(0x4b3110ff));

  int title_size = 24;
  const char *title = "New Game";
  int title_w = MeasureText(title, title_size);
  float y = box.y + pad;
  DrawText(title, (int)(box.x + (mw - title_w) / 2.0f), (int)y, title_size, GetColor(0x3d2814ff));
  y += title_size + 10.0f;

  int sub_size = 18;
  const char *sub = "Play as";
  int sub_w = MeasureText(sub, sub_size);
  DrawText(sub, (int)(box.x + (mw - sub_w) / 2.0f), (int)y, sub_size, GetColor(0x6b4423ff));
  y += sub_size + 14.0f;

  float gap = 12.0f;
  float bw = (mw - pad * 2.0f - gap) / 2.0f;
  Rectangle red_r = {box.x + pad, y, bw, 48.0f};
  Rectangle green_r = {red_r.x + bw + gap, y, bw, 48.0f};
  y += 48.0f + 16.0f;
  Rectangle cancel_r = {box.x + pad, y, mw - pad * 2.0f, 36.0f};

  if (color_button(red_r, "Red", GetColor(0xc62828ff), GetColor(0xe53935ff), GetColor(0xe50000ff),
                   input)) {
    *action = 3;
  }
  if (color_button(green_r, "Green", GetColor(0x2e7d32ff), GetColor(0x43a047ff),
                   GetColor(0x35cc35ff), input)) {
    *action = 4;
  }
  if (ui_button(cancel_r, "Cancel", true, input)) {
    *action = 5;
  }

  Vector2 mouse = GetMousePosition();
  if (input && *action == 0 && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
      !CheckCollisionPointRec(mouse, box)) {
    *action = 5;
  }
}

void gui_draw_board(float x0, float y0, float r, float gap, int screen_h, bool input) {
  Vector2 mouse = GetMousePosition();
  bool click_circle = false;
  float marker_size = r * (6.0f / 15.0f);
  if (marker_size < 2.0f) {
    marker_size = 2.0f;
  }
  float marker_half = marker_size * 0.5f;
  float dx = 0, dy = 0;
  int p, _p;
  Vector2 points[5];
  int points_len = 0;

  foreach_circle(dx, dy, r, gap, p) {
    _p = player_color == PIECE_RED ? p : 80 - p;
    Vector2 center = {x0 + dx, y0 + dy};
    if (input && mouse.y < (float)(screen_h - BAR_H) &&
        CheckCollisionPointCircle(mouse, center, r) &&
        IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
      handle_click(_p);
      click_circle = true;
    }
    if (_p == 0 || _p == 8 || _p == 72 || _p == 80) {
      points[points_len].x = center.x;
      points[points_len].y = center.y;
      points_len += 1;
    }
  }

  points[4] = points[2];
  points[2] = points[3];
  points[3] = points[4];
  draw_board_background(points, 1.8f * r);

  foreach_circle(dx, dy, r, gap, p) {
    _p = player_color == PIECE_RED ? p : 80 - p;
    gui_draw_circle(x0 + dx, y0 + dy, r, _p);
    if (ai_last_move.src == _p || ai_last_move.dst == _p) {
      DrawRectangleV((Vector2){x0 + dx - marker_half, y0 + dy - marker_half},
                     (Vector2){marker_size, marker_size}, ColorAlpha(WHITE, 0.7f));
    }
  }

  draw_turn_indicator(points, r, gap);

  if (input && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !click_circle &&
      mouse.y < (float)(screen_h - BAR_H)) {
    selected = -1;
    selected_moves = 0;
  }
}

/* `points_w/h` are the live window size in the same unit GetScreenWidth uses.
 * Pass 0 to read that from raylib. `backing_w/h` is the drawable in pixels;
 * pass 0 to leave the viewport raylib already installed. A macOS live-resize
 * step passes both, because BeginDrawing does not refresh the projection and
 * GetScreenWidth can still be the pre-drag size when our observer runs first.
 * Modelview is left alone: BeginDrawing reloads it and applies screenScale. */
static void apply_live_projection(int points_w, int points_h, int backing_w, int backing_h) {
  if (points_w < 1 || points_h < 1 || backing_w < 1 || backing_h < 1) {
    return;
  }
  rlViewport(0, 0, backing_w, backing_h);
  rlMatrixMode(RL_PROJECTION);
  rlLoadIdentity();
  rlOrtho(0, points_w, points_h, 0, 0, 1);
  rlMatrixMode(RL_MODELVIEW);
}

/* Draws one frame. `input` is false while the platform is inside its modal
 * resize loop, so a drag cannot also press a button. */
static int render_frame_sized(int points_w, int points_h, int backing_w, int backing_h, bool input) {
  if (frame_busy) {
    return 0;
  }
  frame_busy = true;

  pthread_mutex_lock(&result_mu);
  bool searching = search_inflight;
  pthread_mutex_unlock(&result_mu);

  /* Projection is installed before BeginDrawing. BeginDrawing only reloads the
   * modelview (and the screen-scale matrix) and leaves this ortho in place.
   * The viewport is set again afterwards so the clear covers the new drawable
   * without wiping that modelview. */
  apply_live_projection(points_w, points_h, backing_w, backing_h);
  BeginDrawing();
  if (points_w > 0 && points_h > 0 && backing_w > 0 && backing_h > 0) {
    rlViewport(0, 0, backing_w, backing_h);
  }
  ClearBackground(GetColor(0xe8b061ff));

  int w = points_w > 0 ? points_w : GetScreenWidth();
  int h = points_h > 0 ? points_h : GetScreenHeight();
  if (w < 1) {
    w = 1;
  }
  if (h < 1) {
    h = 1;
  }
  float area_h = (float)(h - BAR_H);
  if (area_h < 1.0f) {
    area_h = 1.0f;
  }
  float sx = (float)w / (float)SCREEN_WIDTH;
  float sy = area_h / (float)(SCREEN_HEIGHT - BAR_H);
  float scale = sx < sy ? sx : sy;
  if (scale < MIN_SCALE) {
    scale = MIN_SCALE;
  }
  float x0 = (float)w * 0.5f;
  float y0 = area_h * 0.5f;
  bool board_input = input && !modal_open;
  gui_draw_board(x0, y0, 15.0f * scale, 5.0f * scale, h, board_input);
  draw_score_hud(scale);

  int action = 0;
  draw_bottom_bar(w, h, searching, board_input, &action);
  if (modal_open) {
    action = 0;
    draw_new_game_modal(w, h, input, &action);
  }

  if (input) {
    EndDrawing();
  } else {
    /* Already inside GLFW's event loop. Polling here would nest that loop,
     * and EndDrawing would also wait out the frame budget mid-drag. */
    rlDrawRenderBatchActive();
    SwapScreenBuffer();
  }
  frame_busy = false;
  return action;
}

static int render_frame(bool input) {
  return render_frame_sized(0, 0, 0, 0, input);
}

#if defined(__APPLE__)
/* Cocoa calls this on every drag step. Raylib's BeginDrawing does not rebuild
 * the projection, and GetScreenWidth may still be stale if this observer runs
 * before GLFW's windowDidResize: delegate, so the live point size and the
 * Retina backing size are passed in. */
static void on_macos_live_resize(int points_w, int points_h, int backing_w, int backing_h) {
  static bool in_resize_redraw = false;
  if (in_resize_redraw || frame_busy || !IsWindowReady()) {
    return;
  }
  if (points_w < 1 || points_h < 1) {
    return;
  }
  if (backing_w < 1) {
    backing_w = points_w;
  }
  if (backing_h < 1) {
    backing_h = points_h;
  }
  in_resize_redraw = true;
  poll_search();
  render_frame_sized(points_w, points_h, backing_w, backing_h, false);
  in_resize_redraw = false;
}
#endif

#if !defined(__APPLE__)
/* Windows and Linux run a modal loop while the pointer drags a window edge,
 * so the main loop does not draw and the compositor scales the previous
 * framebuffer until the button is released. GLFW invokes this refresh hook
 * after the size callback has updated raylib's viewport. macOS does not use
 * it: GetWindowHandle() is an NSWindow*, and Cocoa does not reliably call the
 * refresh callback on each drag step. */
static void on_window_refresh(GLFWwindow *window) {
  (void)window;
  if (frame_busy || !IsWindowReady()) {
    return;
  }
  poll_search();
  render_frame(false);
}

RAYLIB_WEAK GLFWwindow *glfwGetCurrentContext(void);
#endif

static void install_live_resize(void) {
#if defined(__APPLE__)
  if (macos_resize_install(GetWindowHandle(), on_macos_live_resize) != 0) {
    fprintf(stderr, "checkers_gui: macOS live-resize hook was not installed\n");
  }
#else
  if (glfwSetWindowRefreshCallback == NULL) {
    return;
  }
  /* GetWindowHandle() is the GLFWwindow* on Linux and an HWND on Windows.
   * The current-context symbol is the real GLFW window when raylib was linked
   * statically and exported GLFW. A dylib leaves it null. */
  GLFWwindow *window = NULL;
  if (glfwGetCurrentContext != NULL) {
    window = glfwGetCurrentContext();
  }
  if (window == NULL) {
    window = (GLFWwindow *)GetWindowHandle();
  }
  if (window == NULL) {
    return;
  }
  glfwSetWindowRefreshCallback(window, on_window_refresh);
#endif
}

static void print_usage(FILE *out) {
  fprintf(out,
          "usage: checkers_gui [-t N | --threads N] [-h | --help]\n"
          "  -t N, --threads N, -t=N, --threads=N\n"
          "      search threads, N >= 1 (default: one per hardware thread)\n"
          "  -h, --help\n"
          "      show this help and exit\n");
}

/* 0: run. 1: help, exit 0. -1: bad arguments, exit 2. */
static int parse_thread_args(int argc, char **argv, int *threads) {
  *threads = 0;
  for (int i = 1; i < argc; i++) {
    const char *arg = argv[i];
    if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
      print_usage(stdout);
      return 1;
    }
    const char *value = NULL;
    if (strcmp(arg, "-t") == 0 || strcmp(arg, "--threads") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "checkers_gui: missing thread count after %s\n", arg);
        print_usage(stderr);
        return -1;
      }
      value = argv[++i];
    } else if (strncmp(arg, "-t=", 3) == 0) {
      value = arg + 3;
    } else if (strncmp(arg, "--threads=", 10) == 0) {
      value = arg + 10;
    } else {
      fprintf(stderr, "checkers_gui: unknown argument '%s'\n", arg);
      print_usage(stderr);
      return -1;
    }
    errno = 0;
    char *end = NULL;
    long n = strtol(value, &end, 10);
    if (value[0] == '\0' || end == value || *end != '\0' || errno == ERANGE || n < 1 ||
        n > INT_MAX) {
      fprintf(stderr, "checkers_gui: invalid thread count '%s' (expected an integer >= 1)\n",
              value);
      print_usage(stderr);
      return -1;
    }
    /* search_resolve_threads clamps this to the engine cap. */
    *threads = (int)n;
  }
  return 0;
}

int main(int argc, char **argv) {
  int threads = 0;
  int parsed = parse_thread_args(argc, argv, &threads);
  if (parsed > 0) {
    return 0;
  }
  if (parsed < 0) {
    return 2;
  }
  ai_threads = threads;
  player_color = PIECE_RED;

  init_zobrist();
  reset_position();

  SetTraceLogLevel(LOG_NONE);
  SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIGHDPI | FLAG_WINDOW_RESIZABLE);
  InitWindow(SCREEN_WIDTH, SCREEN_HEIGHT, "Chinese Checkers");
  SetWindowMinSize(MIN_SCREEN_WIDTH, MIN_SCREEN_HEIGHT);
  SetTargetFPS(60);
  install_live_resize();

  const char *shot = getenv("CHECKERS_SCREENSHOT");
  int frames = 0;

  while (!WindowShouldClose()) {
    poll_search();

    int key = GetKeyPressed();
    if (modal_open) {
      if (key == KEY_ESCAPE) {
        modal_open = false;
      }
    } else if (key == KEY_N) {
      modal_open = true;
    } else if (key == KEY_R || key == KEY_Z) {
      undo_turn();
    }

    int action = render_frame(true);
    if (action == 1) {
      modal_open = true;
    } else if (action == 2) {
      undo_turn();
    } else if (action == 3) {
      choose_color(PIECE_RED);
    } else if (action == 4) {
      choose_color(PIECE_GREEN);
    } else if (action == 5) {
      modal_open = false;
    }

    frames++;
    if (shot != NULL && frames == 3) {
      TakeScreenshot(shot);
    }
    if (shot != NULL && frames > 6) {
      break;
    }
  }

  atomic_store(&search_cancel, true);
  join_search_thread();
#if defined(__APPLE__)
  macos_resize_uninstall();
#endif
  CloseWindow();
  return 0;
}
