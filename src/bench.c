#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "baseline.h"
#include "checkers.h"
#include "search.h"

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int repetitions(const uint64_t *hist, int n, uint64_t hash) {
  int c = 0;
  for (int i = 0; i < n; i++) {
    if (hist[i] == hash) {
      c++;
    }
  }
  return c;
}

static void speed_one(const char *name, int use_baseline, int depth, int time_ms) {
  clear_hash_table();
  search_reset_heuristics();
  baseline_clear();
  struct game_t game;
  init_game(&game);
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.max_depth = depth;
  lim.time_ms = time_ms;
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  struct move_t best = {-1, -1};
  int64_t t0 = now_ms();
  int score = use_baseline ? baseline_think(&game, &best, &lim, &info)
                           : think(&game, &best, &lim, &info);
  int64_t dt = now_ms() - t0;
  if (dt < 1) {
    dt = 1;
  }
  double nps = (double)info.nodes * 1000.0 / (double)dt;
  printf("  %-8s depth %2d  score %7d  move %02d->%02d  nodes %10llu  time %5lld ms  nps %8.0f  reached %d%s\n",
         name, depth, score, best.src, best.dst, (unsigned long long)info.nodes,
         (long long)dt, nps, info.depth, info.timed_out ? "  (timed out)" : "");
  fflush(stdout);
}

static int play_game(enum color_t new_color, int opening_index, uint64_t node_budget,
                     int max_plies, int *plies_out, uint64_t *new_nodes, uint64_t *base_nodes,
                     int *new_depth_sum, int *base_depth_sum, int *new_moves, int *base_moves) {
  clear_hash_table();
  search_reset_heuristics();
  baseline_clear();
  struct game_t game;
  init_game(&game);

  if (opening_index >= 0) {
    struct move_t buf[MAX_MOVES];
    struct move_t fwd[MAX_MOVES];
    int n = gen_moves(&game.board, game.board.red, buf, MAX_MOVES);
    int nf = 0;
    for (int i = 0; i < n; i++) {
      if (forward_distance(PIECE_RED, buf[i].src, buf[i].dst) > 0) {
        fwd[nf++] = buf[i];
      }
    }
    if (nf > 0) {
      struct move_t book = fwd[opening_index % nf];
      game_apply_move(&game, &book);
    }
  }

  uint64_t hist[256];
  int hist_len = 0;
  int plies = 0;
  int result = 0; /* 1 new win, 0 draw, -1 new loss */

  while (plies < max_plies && !is_game_over(&game)) {
    if (repetitions(hist, hist_len, game.hash) >= 2) {
      result = 0;
      break;
    }
    struct search_limits_t lim;
    memset(&lim, 0, sizeof(lim));
    lim.max_nodes = node_budget;
    lim.max_depth = 24;
    lim.history = hist;
    lim.history_len = hist_len;
    struct search_info_t info;
    memset(&info, 0, sizeof(info));
    struct move_t best = {-1, -1};
    int new_side = game.turn == new_color;
    if (new_side) {
      think(&game, &best, &lim, &info);
      *new_nodes += info.nodes;
      *new_depth_sum += info.depth;
      (*new_moves)++;
    } else {
      baseline_think(&game, &best, &lim, &info);
      *base_nodes += info.nodes;
      *base_depth_sum += info.depth;
      (*base_moves)++;
    }
    if (!game_is_move_valid(&game, &best)) {
      result = new_side ? -1 : 1;
      break;
    }
    if (hist_len < 256) {
      hist[hist_len++] = game.hash;
    }
    game_apply_move(&game, &best);
    plies++;
  }

  if (is_game_over(&game)) {
    bool red_won = game.board.red == INITIAL_GREEN;
    bool new_won = red_won ? (new_color == PIECE_RED) : (new_color == PIECE_GREEN);
    result = new_won ? 1 : -1;
  }
  *plies_out = plies;
  return result;
}

int main(int argc, char **argv) {
  int games = 4;
  uint64_t nodes = 10000;
  int max_plies = 120;
  if (argc > 1) {
    games = atoi(argv[1]);
  }
  if (argc > 2) {
    nodes = (uint64_t)strtoull(argv[2], NULL, 10);
  }
  if (argc > 3) {
    max_plies = atoi(argv[3]);
  }
  if (games < 2) {
    games = 2;
  }
  if (nodes < 1000) {
    nodes = 1000;
  }
  if (max_plies < 20) {
    max_plies = 20;
  }

  init_zobrist();
  printf("Chinese Checkers bench\n");
  printf("Fixed depth 4, cold TT:\n");
  speed_one("new", 0, 4, 0);
  speed_one("baseline", 1, 4, 0);
  printf("Iterative deepening, 1000 ms:\n");
  speed_one("new", 0, 20, 1000);
  speed_one("baseline", 1, 20, 1000);

  printf("\nSelf-play: %d games, %llu nodes/move, max %d plies, colors swapped\n",
         games, (unsigned long long)nodes, max_plies);
  printf("Games 0..1 start from the initial position. Later games use a different red book move.\n");
  fflush(stdout);

  int wins = 0, draws = 0, losses = 0;
  int pure_w = 0, pure_d = 0, pure_l = 0;
  uint64_t new_nodes = 0, base_nodes = 0;
  int new_depth = 0, base_depth = 0, new_moves = 0, base_moves = 0;
  int64_t t0 = now_ms();

  for (int g = 0; g < games; g++) {
    enum color_t color = (g % 2 == 0) ? PIECE_RED : PIECE_GREEN;
    int opening = (g < 2) ? -1 : (g - 2);
    int plies = 0;
    int64_t gt = now_ms();
    int result = play_game(color, opening, nodes, max_plies, &plies, &new_nodes, &base_nodes,
                           &new_depth, &base_depth, &new_moves, &base_moves);
    const char *tag = result > 0 ? "win" : (result < 0 ? "loss" : "draw");
    printf("  game %d  new=%s  %-8s  plies %3d  %s  %lld ms\n", g,
           color == PIECE_RED ? "red  " : "green", tag, plies,
           opening < 0 ? "start" : "book", (long long)(now_ms() - gt));
    fflush(stdout);
    if (result > 0) {
      wins++;
    } else if (result < 0) {
      losses++;
    } else {
      draws++;
    }
    if (g < 2) {
      if (result > 0) {
        pure_w++;
      } else if (result < 0) {
        pure_l++;
      } else {
        pure_d++;
      }
    }
  }

  int64_t dt = now_ms() - t0;
  printf("\nStart position (2 games, colors swapped): %d win, %d draw, %d loss\n", pure_w,
         pure_d, pure_l);
  printf("All games: %d win, %d draw, %d loss for the new engine\n", wins, draws, losses);
  printf("New engine:     %d moves, avg depth %.2f, %llu nodes\n", new_moves,
         new_moves ? (double)new_depth / new_moves : 0.0, (unsigned long long)new_nodes);
  printf("Baseline:       %d moves, avg depth %.2f, %llu nodes\n", base_moves,
         base_moves ? (double)base_depth / base_moves : 0.0, (unsigned long long)base_nodes);
  printf("Self-play wall time: %lld ms\n", (long long)dt);
  return 0;
}
