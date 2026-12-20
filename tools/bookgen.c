/* One process per analysis keeps the transposition table and heuristics private.
 * See generate_book.py for the tree policy and the portable output format. */
#include <stdio.h>
#include <stdlib.h>

#include "../src/search.h"

int main(int argc, char **argv) {
  if (argc < 2 || argc - 2 > MAX_PLY) {
    fprintf(stderr, "usage: checkers_bookgen nodes|dDEPTH [src-dst ...]\n");
    return 2;
  }
  char *end;
  bool fixed_depth = argv[1][0] == 'd';
  const char *number = argv[1] + fixed_depth;
  uint64_t limit = strtoull(number, &end, 10);
  if (*end || *number < '0' || *number > '9' ||
      (fixed_depth && (limit == 0 || limit > 24))) return 2;
  init_zobrist();
  struct game_t g;
  init_game(&g);
  uint64_t history[MAX_PLY];
  for (int i = 2; i < argc; ++i) {
    int src, dst;
    char extra;
    if (sscanf(argv[i], "%d-%d%c", &src, &dst, &extra) != 2 ||
        (unsigned)src >= 81 || (unsigned)dst >= 81) return 2;
    struct move_t move = {src, dst};
    if (!game_is_move_valid(&g, &move) || is_game_over(&g) ||
        game_threefold(history, i - 2, g.hash)) return 2;
    history[i - 2] = g.hash;
    game_apply_move(&g, &move);
  }
  if (is_game_over(&g) || game_threefold(history, argc - 2, g.hash)) return 2;
  struct move_t moves[MAX_MOVES];
  uint128_t from = g.turn == PIECE_RED ? g.board.red : g.board.green;
  int n = gen_moves(&g.board, from, moves, MAX_MOVES);
  for (int i = 0; i < n; i++) {
    printf("%d-%d%c", moves[i].src, moves[i].dst, i == n - 1 ? '\n' : ' ');
  }
  if (!limit) return 0;
  struct search_limits_t lim = {
    .threads = 1, .max_depth = fixed_depth ? (int)limit : 24,
    .max_nodes = fixed_depth ? 0 : limit,
    .history = history, .history_len = argc - 2,
  };
  struct search_info_t info;
  struct move_t best;
  think(&g, &best, &lim, &info);
  if (!game_is_move_valid(&g, &best) || info.depth < 1) return 1;
  printf("%d-%d %d %d %llu\n", best.src, best.dst, info.depth, info.score,
         (unsigned long long)info.nodes);
  return 0;
}
