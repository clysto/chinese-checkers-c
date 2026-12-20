#include <errno.h>
#include <limits.h>
#include <raylib.h>
#include <rlgl.h>
#include <stdbool.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../checkers.h"
#include "../ai.h"
#include "../match.h"

#define SCREEN_WIDTH 400
#define SCREEN_HEIGHT 640
#define MIN_SCREEN_WIDTH 320
#define MIN_SCREEN_HEIGHT 480
#define MIN_SCALE 0.35f
#define SQRT3 (1.7320508075688772)
#define BAR_H 78

/* The raylib archives include GLFW but ship without its headers. */
typedef struct GLFWwindow GLFWwindow;
typedef void (*GLFWwindowsizefun)(GLFWwindow *, int, int);
extern GLFWwindow *glfwGetCurrentContext(void);
extern GLFWwindowsizefun glfwSetWindowSizeCallback(GLFWwindow *, GLFWwindowsizefun);

static GLFWwindowsizefun raylib_window_size;

struct game_t game;
int selected = -1;
uint128_t selected_moves = 0;
struct move_t ai_last_move = {-1, -1};
bool game_over = false;
static struct match_t match;
static bool handicap_enabled;
static int next_handicap = 1;
static double finish_time;
static bool result_open, book_enabled;

struct played_t {
  struct move_t move;
  /* Search score from the AI's point of view after this move, or none yet. */
  bool has_score;
  int ai_score;
};

static struct played_t *history;
static uint64_t *pos_hist;
static int history_len;
static int history_capacity;
/* Last completed AI search. Cleared until the first one finishes, and by New. */
static bool hud_has_score = false;
static int hud_ai_score = 0;

static struct ai_player ai = {.move_ms = 5000, .ponder_ms = 15000, .use_book = true};
static bool fixed_book = false;
static bool modal_open = false;
static bool frame_busy = false;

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

static void reset_position(enum color_t player) {
  match_start(&match, &game, player, handicap_enabled ? next_handicap : 0);
  ai.use_book = book_enabled && !match.handicap;
  history_len = 0;
  clear_hud_score();
  selected = -1;
  selected_moves = 0;
  ai_last_move = (struct move_t){-1, -1};
  game_over = false;
  result_open = false;
}

static void log_ai_move(const struct ai_reply *reply) {
  const struct search_info_t *info = &reply->info;
  const char *source = reply->source == MOVE_BOOK ? "book" :
                       reply->source == MOVE_PONDER ? "ponder hit" : "search";
  double nps = (double)info->nodes * 1000.0 / (reply->elapsed_ms > 0 ? reply->elapsed_ms : 1);
  printf("move %02d->%02d  %s  depth %d  time %lld ms  nodes %llu  threads %d  nps %.0f  score %+d\n",
         reply->move.src, reply->move.dst, source, info->depth, (long long)reply->elapsed_ms,
         (unsigned long long)info->nodes, info->threads, nps, info->score);
  fflush(stdout);
}

static void update_ai(void) {
  if (game_over || match.first_at || match_opening_turns(&match, history_len) > 1) {
    ai_stop(&ai);
    finish_time = GetTime() + .48;
    return;
  }
  if (!ai_position(&ai, &game, pos_hist, history_len, game.turn == match.player)) {
    fprintf(stderr, "Cannot start search thread\n");
  }
}

static void request_new_game(enum color_t player) {
  ai_stop(&ai);
  reset_position(player);
  ai.book_seed = fixed_book ? 0 : GetRandomValue(1, 0x3fffffff);
  update_ai();
}

static void choose_color(enum color_t color) {
  modal_open = false;
  request_new_game(color);
}

static bool position_finished(void) {
  return match_status(&match, &game, pos_hist, history_len) >= 2;
}

static bool push_history_and_apply(struct move_t move) {
  if (history_len == history_capacity) {
    int cap = history_capacity ? 2 * history_capacity : 256;
    struct played_t *played = realloc(history, (size_t)cap * sizeof(*played));
    if (!played) {
      return false;
    }
    history = played;
    uint64_t *hashes = realloc(pos_hist, (size_t)cap * sizeof(*hashes));
    if (!hashes) {
      return false;
    }
    pos_hist = hashes;
    history_capacity = cap;
  }
  pos_hist[history_len] = game.hash;
  history[history_len++] = (struct played_t){move, hud_has_score, hud_ai_score};
  match_play(&match, &game, move, history_len);
  game_over = position_finished();
  result_open = game_over;
  return true;
}

static bool can_undo_turn(void) {
  return history_len > (!match.handicap && match.player == PIECE_GREEN ? 1 : 0);
}

static void undo_turn(void) {
  if (!can_undo_turn()) return;
  ai_stop(&ai);
  do {
    match_undo(&match, &game, history[history_len - 1].move, history_len);
    history_len--;
  } while (history_len > 0 && game.turn != match.player);
  result_open = false;
  ai_last_move = (struct move_t){-1, -1};
  selected = -1;
  selected_moves = 0;
  restore_hud_score();
  game_over = position_finished();
  update_ai();
}

static void poll_search(void) {
  if (game_over || game.turn == match.player) return;
  if (match.first_at) {
    if (modal_open || GetTime() < finish_time) return;
    struct move_t move;
    if (match_finish_move(&game, &move) && push_history_and_apply(move)) {
      ai_last_move = move;
      update_ai();
    }
    return;
  }
  if (!ai.job) update_ai();

  struct ai_reply reply;
  if (!ai_poll(&ai, &reply) || !game_is_move_valid(&game, &reply.move)) return;
  hud_has_score = true;
  hud_ai_score = reply.info.score;
  if (!push_history_and_apply(reply.move)) {
    restore_hud_score();
    fprintf(stderr, "Cannot save move history\n");
    return;
  }
  ai_last_move = reply.move;
  selected = -1;
  selected_moves = 0;
  log_ai_move(&reply);
  update_ai();
}

static void handle_click(int p) {
  if (game.turn != match.player || game_over) return;
  bool own = match.player == PIECE_RED ? ((game.board.red >> p) & 1)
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
    if (!push_history_and_apply(move)) {
      restore_hud_score();
      fprintf(stderr, "Cannot save move history\n");
      return;
    }
    selected = -1;
    selected_moves = 0;
    ai_last_move = (struct move_t){-1, -1};
    update_ai();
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
  if (game.turn == match.player) {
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
  if (match.player == PIECE_RED) {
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
  if (game_over && !is_game_over(&game)) {
    snprintf(ai_line, sizeof(ai_line), "AI: 0");
    snprintf(you_line, sizeof(you_line), "You: 0");
  } else if (!hud_has_score) {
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
  bool green_to_reply = match.first_side == PIECE_RED && history_len == match.first_at;
  if (match.first_at && !green_to_reply) {
    int gap = match_gap(&match, history_len);
    if (game_over && !gap) return "Draw in the same round";
    if (game_over)
      return TextFormat("%s by %d move%s", match.first_side == match.player ? "You win" : "AI wins",
                        gap, gap == 1 ? "" : "s");
    if (!gap) return game.turn == match.player ? "AI finished. Keep playing" : "You won. AI finishing";
    return TextFormat("%s played %d extra move%s", game.turn == match.player ? "You" : "AI",
                      gap, gap == 1 ? "" : "s");
  }
  if (game_over) {
    return "Draw by repetition";
  }
  int left = match_opening_turns(&match, history_len);
  if (left) {
    return TextFormat("Your start   %d move%s left", left, left == 1 ? "" : "s");
  }
  if (searching || game.turn != match.player) {
    return "AI thinking";
  }
  return ai_pondering(&ai) ? "Your turn  (AI pondering)" : "Your turn";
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
  if (ui_button(bnew, "New", true, input)) {
    *action = 1;
  }
  if (ui_button(bundo, "Undo", can_undo_turn(), input)) {
    *action = 2;
  }
}

static void open_new_game_modal(void) {
  handicap_enabled = match.handicap > 0;
  next_handicap = match.handicap ? match.handicap : 1;
  modal_open = true;
}

static void draw_new_game_modal(int w, int h, bool input, int *action) {
  DrawRectangle(0, 0, w, h, (Color){32, 18, 6, 150});

  float pad = 18.0f;
  float mw = 300.0f;
  if (mw > (float)w - 24.0f) {
    mw = (float)w - 24.0f;
  }
  float top = ((float)h - 271.0f) / 2.0f;
  float left = ((float)w - mw) / 2.0f;
  Rectangle toggle = {left + pad, top + 52, mw - 2 * pad, 34};
  Vector2 mouse = GetMousePosition();
  if (input && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mouse, toggle)) {
    handicap_enabled = !handicap_enabled;
  }
  Rectangle box = {left, top, mw, handicap_enabled ? 296.0f : 246.0f};
  DrawRectangleRounded(box, 0.08f, 8, GetColor(0xfff6e8ff));
  DrawRectangleRoundedLinesEx(box, 0.08f, 8, 2.0f, GetColor(0x4b3110ff));

  int title_size = 24;
  const char *title = "New Game";
  int title_w = MeasureText(title, title_size);
  float y = box.y + pad;
  DrawText(title, (int)(box.x + (mw - title_w) / 2.0f), (int)y, title_size, GetColor(0x3d2814ff));
  DrawText("Head start", (int)toggle.x, (int)toggle.y + 8, 18, GetColor(0x6b4423ff));
  Rectangle track = {toggle.x + toggle.width - 46, toggle.y + 4, 46, 26};
  DrawRectangleRounded(track, 1, 12, GetColor(handicap_enabled ? 0x2e7d32ff : 0xb6a995ff));
  DrawCircleV((Vector2){track.x + (handicap_enabled ? 33 : 13), track.y + 13}, 10, WHITE);
  y = toggle.y + 44;
  if (handicap_enabled) {
    float unit = (mw - 2 * pad - 12) / 3;
    for (int i = 1; i <= 3; i++) {
      Rectangle option = {box.x + pad + (unit + 6) * (i - 1), y, unit, 34};
      if (ui_button(option, TextFormat("+%d", i), true, input)) next_handicap = i;
      if (i == next_handicap)
        DrawRectangleRoundedLinesEx(option, .4f, 6, 3, GetColor(0xe79732ff));
    }
    y += 50.0f;
  }

  int sub_size = 18;
  const char *sub = handicap_enabled ? TextFormat("You start with %d moves", next_handicap + 1)
                                     : "Play as (red first)";
  int sub_w = MeasureText(sub, sub_size);
  DrawText(sub, (int)(box.x + (mw - sub_w) / 2.0f), (int)y, sub_size, GetColor(0x6b4423ff));
  y += sub_size + 14.0f;

  float gap = 12.0f;
  float bw = (mw - pad * 2.0f - gap) / 2.0f;
  Rectangle red_r = {box.x + pad, y, handicap_enabled ? mw - 2 * pad : bw, 48.0f};
  Rectangle green_r = {red_r.x + bw + gap, y, bw, 48.0f};
  y += 48.0f + 16.0f;
  Rectangle cancel_r = {box.x + pad, y, mw - pad * 2.0f, 36.0f};

  if (color_button(red_r, handicap_enabled ? "Start as Red" : "Red", GetColor(0xc62828ff),
                   GetColor(0xe53935ff), GetColor(0xe50000ff), input)) {
    *action = 3;
  }
  if (!handicap_enabled && color_button(green_r, "Green", GetColor(0x2e7d32ff),
                                     GetColor(0x43a047ff), GetColor(0x35cc35ff), input)) {
    *action = 4;
  }
  if (ui_button(cancel_r, "Cancel", true, input)) {
    *action = 5;
  }

  if (input && *action == 0 && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
      !CheckCollisionPointRec(mouse, box)) {
    *action = 5;
  }
}

static void draw_result_modal(int w, int h, bool input, int *action) {
  DrawRectangle(0, 0, w, h, (Color){32, 18, 6, 150});
  Rectangle box = {(w - 296) / 2.0f, (h - 146) / 2.0f, 296, 146};
  DrawRectangleRounded(box, .15f, 8, GetColor(0xfff6e8ff));
  const char *text = status_text(false);
  DrawText(text, (w - MeasureText(text, 20)) / 2, (int)box.y + 32, 20, GetColor(0x3d2814ff));
  if (ui_button((Rectangle){box.x + 16, box.y + 86, 126, 40}, "View board", true, input)) *action = 6;
  if (ui_button((Rectangle){box.x + 154, box.y + 86, 126, 40}, "Play again", true, input)) *action = 1;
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
    _p = match.player == PIECE_RED ? p : 80 - p;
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
    _p = match.player == PIECE_RED ? p : 80 - p;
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

/* Both paths draw in raylib's logical coordinates. Only normal frames
 * process clicks, frame timing and input events. */
static int render_frame(bool input) {
  frame_busy = true;

  bool searching = !game_over && game.turn != match.player;

  BeginDrawing();
  ClearBackground(GetColor(0xe8b061ff));

  int w = GetScreenWidth();
  int h = GetScreenHeight();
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
  bool board_input = input && !modal_open && !result_open;
  gui_draw_board(x0, y0, 15.0f * scale, 5.0f * scale, h, board_input);
  if (!match.first_at) draw_score_hud(scale);

  int action = 0;
  draw_bottom_bar(w, h, searching, board_input && !result_open, &action);
  if (modal_open) {
    action = 0;
    draw_new_game_modal(w, h, input, &action);
  } else if (result_open) {
    draw_result_modal(w, h, input && !board_input, &action);
  }

  if (input) {
    /* EndDrawing polls GLFW after submitting this frame. Resize events
     * during that poll must be able to render before the drag ends. */
    frame_busy = false;
    EndDrawing();
  } else {
    /* Never re-enter event polling or frame pacing from a GLFW callback. */
    rlDrawRenderBatchActive();
    SwapScreenBuffer();
    frame_busy = false;
  }
  return action;
}

static void on_window_size(GLFWwindow *window, int width, int height) {
  /* Let raylib update its screen size, projection and HiDPI viewport first. */
  if (raylib_window_size) {
    raylib_window_size(window, width, height);
  }
  if (width <= 0 || height <= 0 || frame_busy || !IsWindowReady()) {
    return;
  }
  poll_search();
  render_frame(false);
}

static void print_usage(FILE *out) {
  fprintf(out,
          "usage: checkers_gui [-t N | --threads N] [--no-book | --fixed-book] [--no-ponder] [-h | --help]\n"
          "  -t N, --threads N, -t=N, --threads=N\n"
          "      search threads, N >= 1 (default: one per hardware thread)\n"
          "  --no-book        Skip the built-in opening book\n"
          "  --fixed-book     Always use the primary book line\n"
          "  --no-ponder      Do not search during the player's turn\n"
          "  -h, --help\n"
          "      show this help and exit\n");
}

/* 0: run. 1: help, exit 0. -1: bad arguments, exit 2. */
static int parse_args(int argc, char **argv, int *threads) {
  *threads = 0;
  for (int i = 1; i < argc; i++) {
    const char *arg = argv[i];
    if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
      print_usage(stdout);
      return 1;
    }
    if (strcmp(arg, "--no-book") == 0) {
      ai.use_book = false;
      continue;
    }
    if (strcmp(arg, "--fixed-book") == 0) {
      fixed_book = true;
      continue;
    }
    if (strcmp(arg, "--no-ponder") == 0) {
      ai.ponder_ms = 0;
      continue;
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
  int parsed = parse_args(argc, argv, &threads);
  if (parsed > 0) {
    return 0;
  }
  if (parsed < 0) {
    return 2;
  }
  ai.threads = threads;
  book_enabled = ai.use_book;

  init_zobrist();

  SetTraceLogLevel(LOG_NONE);
  SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIGHDPI | FLAG_WINDOW_RESIZABLE);
  InitWindow(SCREEN_WIDTH, SCREEN_HEIGHT, "Chinese Checkers");
  request_new_game(PIECE_RED);
  open_new_game_modal();
  SetWindowMinSize(MIN_SCREEN_WIDTH, MIN_SCREEN_HEIGHT);
  SetTargetFPS(60);
  /* GetWindowHandle returns a platform-native handle on macOS and Windows. */
  GLFWwindow *window = glfwGetCurrentContext();
  if (window) {
    raylib_window_size = glfwSetWindowSizeCallback(window, on_window_size);
  } else {
    fprintf(stderr, "checkers_gui: no current GLFW context for live resize\n");
  }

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
      open_new_game_modal();
    } else if (key == KEY_R || key == KEY_Z) {
      undo_turn();
    }

    int action = render_frame(true);
    if (action == 1) {
      open_new_game_modal();
    } else if (action == 2) {
      undo_turn();
    } else if (action == 3) {
      choose_color(PIECE_RED);
    } else if (action == 4) {
      choose_color(PIECE_GREEN);
    } else if (action == 5) {
      modal_open = false;
    } else if (action == 6) {
      result_open = false;
    }

    frames++;
    if (shot != NULL && frames == 3) {
      TakeScreenshot(shot);
    }
    if (shot != NULL && frames > 6) {
      break;
    }
  }

  ai_stop(&ai);
  if (window) {
    glfwSetWindowSizeCallback(window, raylib_window_size);
  }
  free(history);
  free(pos_hist);
  CloseWindow();
  return 0;
}
