#ifndef _CHECKERS_H
#define _CHECKERS_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#include "eval_weights.h"

#define uint128_t unsigned __int128

#define BOARD_MASK (((uint128_t)0x1ffff << 64) | 0xffffffffffffffff)
#define INITIAL_RED (((uint128_t)0x1e0e0 << 64) | 0x6020000000000000)
#define INITIAL_GREEN 0x80c0e0f
#define MASK_AT(p) ((uint128_t)1 << (p))
#define SCORE_MAX (INT_MAX)
#define SCORE_MIN (-INT_MAX)
#define SCORE_NAN (INT_MIN)
#define SCORE_WIN (99999)

#define MAX_MOVES 512
#define MAX_PLY 64

extern const int BOARD_DISTANCES[81];

enum color_t {
  PIECE_RED,
  PIECE_GREEN,
};

struct board_t {
  uint128_t red;
  uint128_t green;
};

struct game_t {
  struct board_t board;
  enum color_t turn;
  int round;
  uint64_t hash;
};

struct move_t {
  int8_t src;
  int8_t dst;
};

#define INIT_BOARD {INITIAL_RED, INITIAL_GREEN}

static inline int forward_distance(enum color_t color, int src, int dst) {
  int delta = BOARD_DISTANCES[dst] - BOARD_DISTANCES[src];
  return color == PIECE_GREEN ? delta : -delta;
}

void init_zobrist(void);

int gen_moves(const struct board_t *board, uint128_t from, struct move_t *moves,
              int max_moves);

void draw_board(struct board_t *board);

void game_apply_move(struct game_t *game, struct move_t *move);

void game_undo_move(struct game_t *game, struct move_t *move);

void game_apply_null_move(struct game_t *game);

void game_undo_null_move(struct game_t *game);

int game_evaluate(struct game_t *game);

/* Classic 3 * SCORE_TABLE + forward-move count. Same cache protocol as
 * game_evaluate, with a different key tag so the two evals can alternate. */
int classic_evaluate(struct game_t *game);

/* Per-side feature vector. progress is the sum of steps traveled from home.
 * feat[EVAL_FT_TEMPO] is left 0; cc_eval_diff writes the side-to-move sign. */
void cc_eval_features(const struct board_t *board, enum color_t color,
                      int feat[EVAL_FEATURE_COUNT], int *progress);

/* Red-minus-green features and the shared game phase in 0..EVAL_PHASE_MAX. */
void cc_eval_diff(const struct game_t *game, int diff[EVAL_FEATURE_COUNT], int *phase);

/* Red-relative tapered score. NULL weight pointers use the tuned tables. */
int cc_eval_combine(const int diff[EVAL_FEATURE_COUNT], int phase, const int *mg,
                    const int *eg);

/* Per-side tapered scores using EVAL_W_MG / EVAL_W_EG and the same phase as
 * cc_eval_diff. Tempo is awarded to the side about to move, so the red score
 * minus the green score matches cc_eval_combine of that diff, within one point
 * of integer rounding. NULL score pointers are skipped. */
void cc_eval_side_scores(const struct game_t *game, int *red_score, int *green_score);

int cc_sym_id(int square);

/* 0: one shared lockless cache. 1: a private cache per thread. */
void game_set_local_eval_cache(int enabled);

void init_game(struct game_t *game);

bool game_is_move_valid(struct game_t *game, struct move_t *move);

bool is_game_over(struct game_t *game);
bool cc_finish_in_one(const struct game_t *game, struct move_t *out);
/* Score the end of alternating play, assuming Green takes an available tie. */
bool game_terminal_score(const struct game_t *game, int ply, int *out);

/* History excludes the current position. Hashes include the side to move. */
bool game_threefold(const uint64_t *history, int len, uint64_t hash);

uint64_t game_hash(struct game_t *game);

int cc_square_score(enum color_t color, int square);
int cc_dist_to_goal(enum color_t color, int square);
int cc_goal_depth(enum color_t color, int square);
int cc_goal_count(const struct board_t *board, enum color_t color);
bool cc_is_goal(enum color_t color, int square);
bool cc_adjacent(int a, int b);

#endif  // _CHECKERS_H
