#ifndef _BASELINE_H
#define _BASELINE_H

#include "../src/search.h"

/* Original evaluation and search heuristics, kept for self-play comparison.
 * Move generation is shared; search shape matches the pre-upgrade engine:
 * no aspiration, history, LMR, futility, repetition, or ply-adjusted mates,
 * backward moves with forward_distance < -1 are pruned (including TT/killers),
 * null-move is unguarded, and the transposition table is cleared every move.
 * Timeout still stops without storing a partial node or returning an
 * uninitialized move, so benchmark games can finish. */

int baseline_evaluate(struct game_t *game);

int baseline_think(struct game_t *game, struct move_t *best_move,
                   const struct search_limits_t *limits,
                   struct search_info_t *info);

void baseline_clear(void);

#endif  // _BASELINE_H
