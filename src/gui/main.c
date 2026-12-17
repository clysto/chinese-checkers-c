#include <pthread.h>
#include <raylib.h>
#include <rlgl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../checkers.h"
#include "../search.h"

#define SCREEN_WIDTH 400
#define SCREEN_HEIGHT 640
#define MIN_SCREEN_WIDTH 320
#define MIN_SCREEN_HEIGHT 480
#define MIN_SCALE 0.35f
#define SQRT3 (1.7320508075688772)
#define BAR_H 78
#define HIST_CAP 256

struct game_t game;
int selected = -1;
enum color_t player_color;
uint128_t selected_moves = 0;
struct move_t ai_last_move = {-1, -1};
struct move_t hint_move = {-1, -1};
bool game_over = false;

struct played_t {
  struct move_t move;
  enum color_t side;
};

static struct played_t history[HIST_CAP];
static int history_len = 0;
static uint64_t pos_hist[HIST_CAP];
static int pos_hist_len = 0;

static pthread_mutex_t result_mu = PTHREAD_MUTEX_INITIALIZER;
static struct move_t result_move = {-1, -1};
static int result_gen = -1;
static int result_kind = 0;
static bool result_ready = false;
static bool search_inflight = false;
static int search_generation = 0;
static atomic_bool search_cancel = false;
static pthread_t search_thread_id;
static bool search_joinable = false;
static bool ai_needed = false;

enum { JOB_AI = 0, JOB_HINT = 1 };

struct search_job {
  struct game_t snapshot;
  int gen;
  int kind;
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

static void reset_position(void) {
  init_game(&game);
  history_len = 0;
  pos_hist_len = 0;
  selected = -1;
  selected_moves = 0;
  ai_last_move = (struct move_t){-1, -1};
  hint_move = (struct move_t){-1, -1};
  game_over = false;
}

static void *search_thread(void *arg) {
  struct search_job *job = arg;
  struct move_t best = {-1, -1};
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = job->kind == JOB_HINT ? 800 : 5000;
  lim.max_depth = 24;
  lim.threads = 0;
  lim.history = job->hist;
  lim.history_len = job->hist_len;
  lim.cancel = &search_cancel;
  struct search_info_t info;
  think(&job->snapshot, &best, &lim, &info);

  pthread_mutex_lock(&result_mu);
  if (job->gen == search_generation && best.src >= 0 &&
      !atomic_load(&search_cancel)) {
    result_move = best;
    result_gen = job->gen;
    result_kind = job->kind;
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

static void start_search(int kind) {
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
  job->kind = kind;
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

static void push_history_and_apply(struct move_t move) {
  if (pos_hist_len < HIST_CAP) {
    pos_hist[pos_hist_len++] = game.hash;
  }
  if (history_len < HIST_CAP) {
    history[history_len].move = move;
    history[history_len].side = game.turn;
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
  hint_move = (struct move_t){-1, -1};
  selected = -1;
  selected_moves = 0;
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
  int kind = JOB_AI;
  int gen = -1;
  bool ready = false;
  bool inflight = false;

  pthread_mutex_lock(&result_mu);
  inflight = search_inflight;
  if (result_ready && result_gen == search_generation) {
    ready = true;
    move = result_move;
    kind = result_kind;
    gen = result_gen;
    result_ready = false;
  }
  pthread_mutex_unlock(&result_mu);

  if (ready && gen == search_generation) {
    if (kind == JOB_HINT && game.turn == player_color && !game_over &&
        game_is_move_valid(&game, &move)) {
      hint_move = move;
    } else if (kind == JOB_AI && game.turn != player_color && !game_over &&
               game_is_move_valid(&game, &move)) {
      push_history_and_apply(move);
      ai_last_move = move;
      hint_move = (struct move_t){-1, -1};
      selected = -1;
      selected_moves = 0;
      game_over = is_game_over(&game);
    }
  }

  if (!inflight && ai_needed && !game_over && game.turn != player_color) {
    ai_needed = false;
    start_search(JOB_AI);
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
    hint_move = (struct move_t){-1, -1};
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

static bool ui_button(Rectangle r, const char *label, bool enabled) {
  Vector2 mouse = GetMousePosition();
  bool hot = enabled && CheckCollisionPointRec(mouse, r);
  Color bg = GetColor(0x4b3110ff);
  if (!enabled) {
    bg = GetColor(0x4b311088);
  } else if (hot) {
    bg = GetColor(0x6b4423ff);
  }
  DrawRectangleRounded(r, 0.4f, 6, bg);
  int tw = MeasureText(label, 18);
  Color fg = enabled ? GetColor(0xfff6e8ff) : GetColor(0xfff6e888);
  DrawText(label, (int)(r.x + (r.width - tw) / 2), (int)(r.y + 6), 18, fg);
  return hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

static const char *status_text(bool searching) {
  if (game_over) {
    bool red_won = game.board.red == INITIAL_GREEN;
    bool i_won = player_color == PIECE_RED ? red_won : !red_won;
    return i_won ? "You win" : "AI wins";
  }
  if (searching && game.turn == player_color) {
    return "Hint...";
  }
  if (searching || game.turn != player_color) {
    return "AI thinking";
  }
  return "Your turn";
}

static void draw_bottom_bar(int w, int h, bool searching, int *action) {
  float top = (float)(h - BAR_H);
  DrawRectangle(0, (int)top, w, BAR_H, GetColor(0x3d2814ff));
  DrawLine(0, (int)top, w, (int)top, GetColor(0x2a1a0cff));

  const char *status = status_text(searching);
  int tw = MeasureText(status, 18);
  DrawText(status, (w - tw) / 2, (int)top + 8, 18, GetColor(0xfff4dfff));

  float bw = 78.0f;
  float gap = 10.0f;
  float total = bw * 3.0f + gap * 2.0f;
  float x = ((float)w - total) / 2.0f;
  float y = top + 36.0f;
  Rectangle bnew = {x, y, bw, 30};
  Rectangle bundo = {x + bw + gap, y, bw, 30};
  Rectangle bhint = {x + 2.0f * (bw + gap), y, bw, 30};
  bool can_undo = !searching && history_len > 0;
  bool can_hint = !searching && !game_over && game.turn == player_color;
  if (ui_button(bnew, "New", true)) {
    *action = 1;
  }
  if (ui_button(bundo, "Undo", can_undo)) {
    *action = 2;
  }
  if (ui_button(bhint, "Hint", can_hint)) {
    *action = 3;
  }
}

void gui_draw_board(float x0, float y0, float r, float gap, int screen_h) {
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
    if (mouse.y < (float)(screen_h - BAR_H) &&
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
    if (hint_move.src == _p || hint_move.dst == _p) {
      DrawCircleLinesV((Vector2){x0 + dx, y0 + dy}, r + 2.0f, GetColor(0xfff6e8ff));
    }
  }

  draw_turn_indicator(points, r, gap);

  if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !click_circle &&
      mouse.y < (float)(screen_h - BAR_H)) {
    selected = -1;
    selected_moves = 0;
  }
}

int main(int argc, char *argv[]) {
  if (argc != 2) {
    printf("Usage: %s [red|green]\n", argv[0]);
    return 1;
  }
  if (strcmp(argv[1], "red") == 0) {
    player_color = PIECE_RED;
  } else if (strcmp(argv[1], "green") == 0) {
    player_color = PIECE_GREEN;
  } else {
    printf("Usage: %s [red|green]\n", argv[0]);
    return 1;
  }

  init_zobrist();
  reset_position();
  if (player_color == PIECE_GREEN) {
    ai_needed = true;
  }

  SetTraceLogLevel(LOG_NONE);
  SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIGHDPI | FLAG_WINDOW_RESIZABLE);
  InitWindow(SCREEN_WIDTH, SCREEN_HEIGHT, "Chinese Checkers");
  SetWindowMinSize(MIN_SCREEN_WIDTH, MIN_SCREEN_HEIGHT);
  SetTargetFPS(60);

  const char *shot = getenv("CHECKERS_SCREENSHOT");
  int frames = 0;

  while (!WindowShouldClose()) {
    poll_search();

    pthread_mutex_lock(&result_mu);
    bool searching = search_inflight;
    pthread_mutex_unlock(&result_mu);

    int key = GetKeyPressed();
    if (key == KEY_N) {
      request_new_game();
    } else if (key == KEY_R || key == KEY_Z) {
      undo_turn();
    } else if (key == KEY_H && !searching && !game_over && game.turn == player_color) {
      start_search(JOB_HINT);
    }

    BeginDrawing();
    ClearBackground(GetColor(0xe8b061ff));

    int w = GetScreenWidth();
    int h = GetScreenHeight();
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
    gui_draw_board(x0, y0, 15.0f * scale, 5.0f * scale, h);

    int action = 0;
    draw_bottom_bar(w, h, searching, &action);
    EndDrawing();

    if (action == 1) {
      request_new_game();
    } else if (action == 2) {
      undo_turn();
    } else if (action == 3) {
      start_search(JOB_HINT);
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
  CloseWindow();
  return 0;
}
