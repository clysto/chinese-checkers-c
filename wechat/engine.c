#include <stdlib.h>
#include <time.h>

#include "search.h"

/* The worker supplies milliseconds as a JS Number. Keep WASI's i64 clock
 * arguments and the engine's 128-bit bitboards inside the module. */
__attribute__((import_module("env"), import_name("now_ms")))
extern double js_now_ms(void);

int worker_clock_gettime(clockid_t id, struct timespec *ts) {
  (void)id;
  int64_t ms = (int64_t)js_now_ms();
  ts->tv_sec = ms / 1000;
  ts->tv_nsec = (ms % 1000) * 1000000;
  return 0;
}

static struct game_t game;
static uint64_t *history;
static struct move_t *moves;
static int count, capacity;

#define EXPORT(name) __attribute__((export_name(#name))) int name

EXPORT(reset)(void) {
  init_zobrist();
  init_game(&game);
  search_reset_heuristics();
  count = 0;
  return count;
}

EXPORT(piece)(int p) {
  if ((unsigned)p >= 81) return -1;
  if (game.board.red & MASK_AT(p)) return 1;
  if (game.board.green & MASK_AT(p)) return 2;
  return 0;
}

/* 0/1 = red/green to move, 2/3 = red/green won, 4 = repetition. */
EXPORT(status)(void) {
  if (game.board.red == INITIAL_GREEN) return 2;
  if (game.board.green == INITIAL_RED) return 3;
  if (game_threefold(history, count, game.hash)) return 4;
  return game.turn;
}

EXPORT(last_move)(void) {
  if (!count) return -1;
  struct move_t m = moves[count - 1];
  return m.src * 81 + m.dst;
}

EXPORT(legal)(int src, int dst) {
  if ((unsigned)src >= 81 || (unsigned)dst >= 81) return 0;
  struct move_t m = {src, dst};
  return game_is_move_valid(&game, &m);
}

/* Return the new ply count or -1 on failure. */
EXPORT(play)(int src, int dst) {
  if (status() >= 2 || !legal(src, dst)) return -1;
  if (count == capacity) {
    int n = capacity ? capacity * 2 : 256;
    uint64_t *next = realloc(history, n * sizeof(*history));
    if (!next) return -1;
    history = next;
    struct move_t *more = realloc(moves, n * sizeof(*moves));
    if (!more) return -1;
    moves = more;
    capacity = n;
  }
  history[count] = game.hash;
  moves[count] = (struct move_t){src, dst};
  game_apply_move(&game, &moves[count++]);
  return count;
}

EXPORT(reply)(int ms, int player) {
  if ((unsigned)player > 1 || status() != 1 - player || ms <= 0) return -1;
  struct search_limits_t limits = {
      .time_ms = ms, .max_depth = 24, .threads = 1,
      .history = history, .history_len = count,
  };
  struct move_t best;
  think(&game, &best, &limits, NULL);
  return play(best.src, best.dst);
}

EXPORT(undo)(int player) {
  /* Preserve the AI's opening when the human plays green. */
  if ((unsigned)player > 1 || !count || (player == PIECE_GREEN && count == 1)) return count;
  do {
    game_undo_move(&game, &moves[--count]);
  } while (count && game.turn != (enum color_t)player);
  return count;
}
