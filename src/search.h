#ifndef _SEARCH_H
#define _SEARCH_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "checkers.h"

struct search_result_t {
  struct move_t best_move;
  int searched_nodes;
};

enum hash_flag_t {
  HASH_EMPTY = 0,
  HASH_EXACT = 1,
  HASH_ALPHA = 2,
  HASH_BETA = 3,
};

struct hash_entry_t {
  uint64_t key;
  int value;
  int depth;
  int flag;
  int generation;
  struct move_t best;
};

/* Single-thread cooperative search. Zero-initialize for each new position
 * and history. A time slice may finish only a prefix of the next iteration. */
struct search_progress {
  int depth, score;
  struct move_t best;
  int completed, partial_score;
  struct move_t partial_best, order[MAX_MOVES];
};

struct search_limits_t {
  /* >0: wall-clock budget in ms. 0: no time limit. <0: already expired. */
  int time_ms;
  int max_depth;
  uint64_t max_nodes;
  /* Position hashes from earlier in the game, not including the current one. */
  const uint64_t *history;
  int history_len;
  atomic_bool *cancel;
  /* 0: one worker per hardware thread. 1: deterministic single-thread search.
   * Larger values are clamped to the engine's thread cap. */
  int threads;
  /* Ignored by the search. The engine stays quiet so tests, bench, and the
   * tuner print nothing. The GUI writes one summary line after each AI move. */
  bool verbose;
  /* Optional independent TT namespace for each side of a benchmark. */
  uint64_t tt_salt;
  /* For paired tests with and without the solo endgame table. */
  bool disable_endgame;
  /* Optional absolute CLOCK_MONOTONIC deadline in ms, adjustable while
   * thinking. A ponder hit can keep the current iteration and all helpers. */
  const _Atomic(int64_t) *live_deadline_ms;
  struct search_progress *progress;
};

struct search_info_t {
  int score;
  int depth;
  int seldepth;
  uint64_t nodes;
  bool timed_out;
  bool partial;
  int threads;
  uint64_t tt_probes;
  uint64_t tt_hits;
  uint64_t tt_cutoffs;
};

/* Per calling thread, inherited by its helpers. NULL restores game_evaluate.
 * Each evaluator has a separate namespace in the transposition table. */
void search_set_evaluator(int (*fn)(struct game_t *));

/* Resolves a requested thread count. 0 means hardware concurrency (at least 1). */
int search_resolve_threads(int requested);

/* A finished game (including threefold repetition) returns no move, {-1,-1}. */
int think(struct game_t *game, struct move_t *best_move,
          const struct search_limits_t *limits, struct search_info_t *info);

int alpha_beta_search(struct game_t *game, int depth, int alpha, int beta,
                      struct move_t *best_move, int time_ms);

void record_hash(uint64_t hash, int value, int depth, enum hash_flag_t flag,
                 int ply, const struct move_t *best);

struct hash_entry_t *probe_hash(uint64_t hash);

bool tt_is_cutoff(const struct hash_entry_t *entry, int depth, int alpha,
                  int beta, int ply, int *out_value);

void clear_hash_table(void);

void tt_new_search(void);

void clear_killer_moves(void);

void search_reset_heuristics(void);

/* own_in_goal: how many of the mover's marbles sit in the target triangle.
 * Backward jumps are skipped even when the move is a transposition or killer
 * hit, except while entering or filling the camp. Returns true when the move
 * should be skipped. */
bool search_prune_backward(enum color_t color, int src, int dst, bool special,
                           int own_in_goal);

#endif  // _SEARCH_H
