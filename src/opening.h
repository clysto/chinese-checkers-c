#ifndef CHECKERS_OPENING_H
#define CHECKERS_OPENING_H

#include "checkers.h"

struct book_move {
  struct move_t move;
  int depth;
  int score;  /* From the side to move, like think(). */
};

/* History excludes the current position. Seed zero selects the primary move.
 * Reuse a nonzero game seed on undo. Repetitions always go to search. */
bool opening_lookup(struct game_t *game, const uint64_t *history, int ply,
                    uint32_t seed, struct book_move *out);

#endif
