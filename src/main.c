#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "checkers.h"
#include "opening.h"
#include "search.h"

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv) {
  int ms = 1000;
  if (argc > 1) {
    ms = atoi(argv[1]);
    if (ms <= 0) {
      ms = 1000;
    }
  }
  init_zobrist();
  struct game_t game;
  init_game(&game);
  draw_board(&game.board);

  /* An explicit millisecond budget still benchmarks the search itself. */
  struct book_move entry;
  if (argc == 1 && opening_lookup(&game, NULL, 0, 0, &entry)) {
    printf("move %02d->%02d  book  score %d  depth %d\n",
           entry.move.src, entry.move.dst, entry.score, entry.depth);
    return 0;
  }

  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = ms;
  lim.max_depth = 20;
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  struct move_t best = {-1, -1};
  int64_t t0 = now_ms();
  int score = think(&game, &best, &lim, &info);
  int64_t dt = now_ms() - t0;
  if (dt < 1) {
    dt = 1;
  }
  double nps = (double)info.nodes * 1000.0 / (double)dt;
  printf("move %02d->%02d  score %d  depth %d  nodes %llu  time %lld ms  nps %.0f  threads %d\n",
         best.src, best.dst, score, info.depth, (unsigned long long)info.nodes,
         (long long)dt, nps, info.threads);
  return best.src < 0 ? 1 : 0;
}
