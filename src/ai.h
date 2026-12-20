#ifndef CHECKERS_AI_H
#define CHECKERS_AI_H

#include "search.h"

enum move_source { MOVE_SEARCH, MOVE_BOOK, MOVE_PONDER };

struct ai_reply {
  struct move_t move;
  struct search_info_t info;
  int64_t elapsed_ms;
  enum move_source source;
};

/* One caller owns this handle. The worker gets a private position
 * and history. Zero ponder_ms disables speculative searches. */
struct ai_player {
  int threads;
  int move_ms;
  int ponder_ms;
  bool use_book;
  uint32_t book_seed;  /* Zero for fixed play. Keep unchanged on undo. */
  struct ai_job *job;
};

void ai_stop(struct ai_player *ai);
bool ai_position(struct ai_player *ai, struct game_t *game,
                 const uint64_t *history, int ply, bool human_turn);
#ifdef CHECKERS_COOPERATIVE
/* Returns true while more work is pending. Depth is zero while pondering. */
bool ai_step(struct ai_player *ai, int slice_ms, int *depth);
#endif
bool ai_pondering(const struct ai_player *ai);
bool ai_prediction(const struct ai_player *ai, struct move_t *move);
bool ai_poll(struct ai_player *ai, struct ai_reply *reply);

#endif
