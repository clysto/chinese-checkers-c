#include <stdlib.h>
#include <time.h>

#include "ai.h"
#include "endgame.h"
#include "match.h"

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
static struct match_t match;
static struct ai_player ai = {.threads = 1, .move_ms = 5000, .ponder_ms = 15000, .use_book = true};
static uint64_t *history;
static struct move_t *moves;
static int count, capacity;
static int puzzle_goal;  /* Zero in a regular match. */

#define EXPORT(name) __attribute__((export_name(#name))) int name

EXPORT(reset)(uint32_t seed, int seconds, int player, int handicap) {
  ai_stop(&ai);
  puzzle_goal = 0;
  ai.book_seed = seed;
  ai.move_ms = (seconds == 8 || seconds == 10) ? seconds * 1000 : 5000;
  init_zobrist();
  match_start(&match, &game, player, handicap);
  ai.use_book = !match.handicap;
  search_reset_heuristics();
  count = 0;
  return count;
}

EXPORT(puzzle)(uint32_t seed, int goal) {
  if (goal < 4 || goal > SOLO_MAX_MOVES) return -1;
  reset(seed, 5, PIECE_GREEN, 0);
  puzzle_goal = goal;
  game.turn = PIECE_GREEN;
  game.board = (struct board_t){.green = cc_solo_puzzle(seed, goal)};
  game_hash(&game);
  return game.board.green ? 0 : -1;
}

EXPORT(piece)(int p) {
  if ((unsigned)p >= 81) return -1;
  if (game.board.red & MASK_AT(p)) return 1;
  if (game.board.green & MASK_AT(p)) return 2;
  return 0;
}

/* During the finish, only the trailing side still moves. */
EXPORT(status)(void) {
  if (puzzle_goal) {
    /* Score only the completed board. A detour may leave the solo table. */
    if (game.board.green != INITIAL_RED) return PIECE_GREEN;
    return count == puzzle_goal ? 3 : 2;
  }
  return match_status(&match, &game, history, count);
}

EXPORT(first_at)(void) {
  return match.first_at;
}

EXPORT(player_color)(void) {
  return match.player;
}

EXPORT(move_gap)(void) {
  if (puzzle_goal) return status() == 2 ? count - puzzle_goal : 0;
  return match_gap(&match, count);
}

EXPORT(opening_turns)(void) {
  return match_opening_turns(&match, count);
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

/* The worker reads this list synchronously while building one snapshot. */
static struct move_t options[MAX_MOVES];
static int option_count;

EXPORT(list_moves)(void) {
  uint128_t own = game.turn == PIECE_RED ? game.board.red : game.board.green;
  option_count = gen_moves(&game.board, own, options, MAX_MOVES);
  return option_count;
}

EXPORT(move_at)(int index) {
  if ((unsigned)index >= (unsigned)option_count) return -1;
  return options[index].src * 81 + options[index].dst;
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
  if (puzzle_goal) {
    game_apply_move(&game, &moves[count]);
    game_apply_null_move(&game);
  } else {
    match_play(&match, &game, moves[count], count + 1);
  }
  count++;
  if (match.first_at || status() >= 2) ai_stop(&ai);
  return count;
}

/* Called after each change of position. Preserve the previous job until
 * ai_position has compared the played move with its prediction. */
EXPORT(begin_search)(int player) {
  if (puzzle_goal || (unsigned)player > 1 || status() >= 2) return 0;
  if (match.first_at || opening_turns() > 1) {
    ai_stop(&ai);
    return 1;
  }
  return ai_position(&ai, &game, history, count, game.turn == (enum color_t)player);
}

EXPORT(finish_move)(int player) {
  struct move_t move;
  if ((unsigned)player > 1 || !match.first_at || status() != 1 - player ||
      !match_finish_move(&game, &move)) return -1;
  return play(move.src, move.dst);
}

/* -1 means finished. While pending, only foreground depth is public. */
EXPORT(search_step)(int ms) {
  int depth;
  if (ms <= 0 || !ai_step(&ai, ms, &depth)) return -1;
  return depth;
}

EXPORT(reply)(int player) {
  struct ai_reply result;
  if ((unsigned)player > 1 || status() != 1 - player || !ai_poll(&ai, &result)) return -1;
  return play(result.move.src, result.move.dst);
}

EXPORT(undo)(int player) {
  /* Preserve the AI's opening when the human plays green. */
  if (puzzle_goal || (unsigned)player > 1 || !count ||
      (!match.handicap && player == PIECE_GREEN && count == 1)) return count;
  ai_stop(&ai);
  do {
    match_undo(&match, &game, moves[count - 1], count);
    count--;
  } while (count && game.turn != (enum color_t)player);
  return count;
}
