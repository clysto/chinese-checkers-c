#ifndef CHECKERS_ENDGAME_H
#define CHECKERS_ENDGAME_H

#include "checkers.h"

#define SOLO_MAX_MOVES 6

/* Called once by init_zobrist before starting search threads. */
void cc_init_endgame(void);

/* Minimum moves for one side alone, on an otherwise empty board.
 * Returns -1 outside the table. A nonempty plan includes its first move. */
int cc_solo_distance(enum color_t color, uint128_t pieces, struct move_t *first);

/* Green to finish in exactly 'moves' turns, with one or two shortest
 * sequences. Reuse seed and moves to restart the same puzzle. */
uint128_t cc_solo_puzzle(uint32_t seed, int moves);

/* Conservative gate for using the solo table as a two-player heuristic. */
bool cc_separated(const struct board_t *board);

#endif
