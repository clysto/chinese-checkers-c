#ifndef CHECKERS_MATCH_H
#define CHECKERS_MATCH_H

#include "checkers.h"

/* Match rules sit outside the alternating-turn search tree. Plies count
 * actual moves only, never a skipped turn. first_at is zero until a finish. */
struct match_t {
  enum color_t player;
  int handicap;
  int first_at;
  enum color_t first_side;
};

void match_start(struct match_t *match, struct game_t *game, int player, int handicap);
int match_opening_turns(const struct match_t *match, int ply);
/* Both move functions take the one-based index of the move made or undone. */
void match_play(struct match_t *match, struct game_t *game, struct move_t move, int ply);
void match_undo(struct match_t *match, struct game_t *game, struct move_t move, int ply);
/* Only moves after the last complete round count towards the margin. */
int match_gap(const struct match_t *match, int ply);
/* 0/1 = side to move, 2/3 = winner after both finish, 4 = draw
 * (same round when first_at is set, otherwise repetition). */
int match_status(const struct match_t *match, const struct game_t *game,
                 const uint64_t *history, int ply);
bool match_finish_move(struct game_t *game, struct move_t *move);

#endif
