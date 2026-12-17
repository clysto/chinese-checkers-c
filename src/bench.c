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
  lim.threads = 1;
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
    lim.threads = 1;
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

struct engine_stats {
  int moves;
  int depth_sum;
  int depth_min;
  int depth_max;
  uint64_t nodes;
  int64_t millis;
};

static void stats_init(struct engine_stats *stats) {
  memset(stats, 0, sizeof(*stats));
  stats->depth_min = 1000;
}

static void stats_add(struct engine_stats *stats, const struct search_info_t *info, int64_t millis) {
  stats->moves++;
  stats->depth_sum += info->depth;
  if (info->depth < stats->depth_min) {
    stats->depth_min = info->depth;
  }
  if (info->depth > stats->depth_max) {
    stats->depth_max = info->depth;
  }
  stats->nodes += info->nodes;
  stats->millis += millis;
}

static void stats_print(const char *name, const struct engine_stats *stats) {
  double avg_depth = stats->moves ? (double)stats->depth_sum / stats->moves : 0.0;
  double avg_nodes = stats->moves ? (double)stats->nodes / stats->moves : 0.0;
  double nps = stats->millis > 0 ? (double)stats->nodes * 1000.0 / (double)stats->millis : 0.0;
  int dmin = stats->moves ? stats->depth_min : 0;
  printf("  %-14s moves %3d  depth avg %5.2f  min %2d  max %2d  nodes avg %10.0f  total %12llu  nps %8.0f\n",
         name, stats->moves, avg_depth, dmin, stats->depth_max, avg_nodes,
         (unsigned long long)stats->nodes, nps);
}

static void build_midgame(struct game_t *game) {
  init_game(game);
  for (int ply = 0; ply < 12 && !is_game_over(game); ply++) {
    struct move_t buf[MAX_MOVES];
    uint128_t from = game->turn == PIECE_RED ? game->board.red : game->board.green;
    int n = gen_moves(&game->board, from, buf, MAX_MOVES);
    if (n <= 0) {
      break;
    }
    int best = 0;
    int best_fd = forward_distance(game->turn, buf[0].src, buf[0].dst);
    int ties = 1;
    for (int i = 1; i < n; i++) {
      int fd = forward_distance(game->turn, buf[i].src, buf[i].dst);
      if (fd > best_fd) {
        best_fd = fd;
        best = i;
        ties = 1;
      } else if (fd == best_fd) {
        ties++;
        if ((ply % ties) == 0) {
          best = i;
        }
      }
    }
    game_apply_move(game, &buf[best]);
  }
}

static void scale_one(const char *position, struct game_t *start, int threads, int time_ms,
                      uint64_t *nodes_out, double *nps_out) {
  clear_hash_table();
  search_reset_heuristics();
  struct game_t game = *start;
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = time_ms;
  lim.max_depth = 32;
  lim.threads = threads;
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
  *nodes_out = info.nodes;
  *nps_out = nps;
  printf("  %-8s %7d  depth %2d  score %7d  move %02d->%02d  nodes %12llu  time %5lld ms  nps %10.0f\n",
         position, threads, info.depth, score, best.src, best.dst, (unsigned long long)info.nodes,
         (long long)dt, nps);
  fflush(stdout);
}

static void run_scaling(int time_ms) {
  int hw = search_resolve_threads(0);
  int counts[8];
  int ncounts = 0;
  int candidates[4] = {1, 2, 4, hw};
  for (int i = 0; i < 4; i++) {
    int threads = candidates[i];
    if (threads < 1) {
      continue;
    }
    if (threads > hw) {
      threads = hw;
    }
    int seen = 0;
    for (int j = 0; j < ncounts; j++) {
      if (counts[j] == threads) {
        seen = 1;
      }
    }
    if (!seen && ncounts < 8) {
      counts[ncounts++] = threads;
    }
  }

  struct game_t initial;
  struct game_t mid;
  init_game(&initial);
  build_midgame(&mid);
  printf("\nScaling benchmark, %d ms wall clock, hardware threads %d\n", time_ms, hw);
  printf("  position threads  (depth is the completed iteration that supplied the move)\n");
  struct game_t *positions[2] = {&initial, &mid};
  const char *names[2] = {"initial", "midgame"};
  for (int p = 0; p < 2; p++) {
    double base_nps = 0;
    for (int i = 0; i < ncounts; i++) {
      uint64_t nodes = 0;
      double nps = 0;
      scale_one(names[p], positions[p], counts[i], time_ms, &nodes, &nps);
      if (counts[i] == 1) {
        base_nps = nps;
      }
      double speedup = base_nps > 0 ? nps / base_nps : 0;
      printf("    speedup vs 1 thread: %.2fx\n", speedup);
      fflush(stdout);
    }
  }
}

static int play_timed(int red_threads, int green_threads, int time_ms, int max_plies,
                      struct engine_stats *red, struct engine_stats *green, int *plies_out) {
  clear_hash_table();
  search_reset_heuristics();
  struct game_t game;
  init_game(&game);
  uint64_t hist[256];
  int hist_len = 0;
  int plies = 0;
  int result = 0;
  while (plies < max_plies && !is_game_over(&game)) {
    if (repetitions(hist, hist_len, game.hash) >= 2) {
      result = 0;
      break;
    }
    int threads = game.turn == PIECE_RED ? red_threads : green_threads;
    struct engine_stats *side = game.turn == PIECE_RED ? red : green;
    struct search_limits_t lim;
    memset(&lim, 0, sizeof(lim));
    lim.time_ms = time_ms;
    lim.max_depth = 32;
    lim.threads = threads;
    lim.history = hist;
    lim.history_len = hist_len;
    struct search_info_t info;
    memset(&info, 0, sizeof(info));
    struct move_t best = {-1, -1};
    int64_t t0 = now_ms();
    think(&game, &best, &lim, &info);
    int64_t dt = now_ms() - t0;
    stats_add(side, &info, dt);
    if (!game_is_move_valid(&game, &best)) {
      result = game.turn == PIECE_RED ? -1 : 1;
      break;
    }
    if (hist_len < 256) {
      hist[hist_len++] = game.hash;
    }
    game_apply_move(&game, &best);
    plies++;
  }
  if (is_game_over(&game)) {
    result = (game.board.red == INITIAL_GREEN) ? 1 : -1;
  }
  *plies_out = plies;
  return result;
}

static void run_equal_time(int multi_threads, int time_ms, int games, int max_plies) {
  if (multi_threads <= 0) {
    multi_threads = search_resolve_threads(0);
  }
  if (games < 2) {
    games = 2;
  }
  if (max_plies < 2) {
    max_plies = 2;
  }
  printf("\nEqual-time self-play: %d threads vs 1 thread, %d ms/move, %d games, max %d plies\n",
         multi_threads, time_ms, games, max_plies);
  printf("Games still going at the ply cap count as draws.\n");
  struct engine_stats multi;
  struct engine_stats single;
  stats_init(&multi);
  stats_init(&single);
  int wins = 0, draws = 0, losses = 0;
  for (int g = 0; g < games; g++) {
    int multi_red = (g % 2) == 0;
    struct engine_stats red;
    struct engine_stats green;
    stats_init(&red);
    stats_init(&green);
    int plies = 0;
    int64_t t0 = now_ms();
    int result = play_timed(multi_red ? multi_threads : 1, multi_red ? 1 : multi_threads, time_ms,
                            max_plies, &red, &green, &plies);
    int multi_result = multi_red ? result : -result;
    const char *tag = multi_result > 0 ? "win" : (multi_result < 0 ? "loss" : "draw");
    printf("  game %d  multi=%s  %-5s  plies %3d  %lld ms\n", g, multi_red ? "red  " : "green", tag,
           plies, (long long)(now_ms() - t0));
    fflush(stdout);
    if (multi_result > 0) {
      wins++;
    } else if (multi_result < 0) {
      losses++;
    } else {
      draws++;
    }
    if (multi_red) {
      multi.moves += red.moves;
      multi.depth_sum += red.depth_sum;
      multi.nodes += red.nodes;
      multi.millis += red.millis;
      if (red.moves && red.depth_min < multi.depth_min) {
        multi.depth_min = red.depth_min;
      }
      if (red.depth_max > multi.depth_max) {
        multi.depth_max = red.depth_max;
      }
      single.moves += green.moves;
      single.depth_sum += green.depth_sum;
      single.nodes += green.nodes;
      single.millis += green.millis;
      if (green.moves && green.depth_min < single.depth_min) {
        single.depth_min = green.depth_min;
      }
      if (green.depth_max > single.depth_max) {
        single.depth_max = green.depth_max;
      }
    } else {
      multi.moves += green.moves;
      multi.depth_sum += green.depth_sum;
      multi.nodes += green.nodes;
      multi.millis += green.millis;
      if (green.moves && green.depth_min < multi.depth_min) {
        multi.depth_min = green.depth_min;
      }
      if (green.depth_max > multi.depth_max) {
        multi.depth_max = green.depth_max;
      }
      single.moves += red.moves;
      single.depth_sum += red.depth_sum;
      single.nodes += red.nodes;
      single.millis += red.millis;
      if (red.moves && red.depth_min < single.depth_min) {
        single.depth_min = red.depth_min;
      }
      if (red.depth_max > single.depth_max) {
        single.depth_max = red.depth_max;
      }
    }
  }
  printf("Result for %d threads vs 1 thread: %d win, %d draw, %d loss\n", multi_threads, wins, draws,
         losses);
  char multi_name[32];
  snprintf(multi_name, sizeof(multi_name), "%d-thread", multi_threads);
  stats_print(multi_name, &multi);
  stats_print("1-thread", &single);
  fflush(stdout);
}

static void run_match10(int games, int time_ms, int max_plies, int multi_threads) {
  if (games < 1) {
    games = 2;
  }
  if (time_ms < 1) {
    time_ms = 10000;
  }
  if (max_plies < 2) {
    max_plies = 20;
  }
  if (multi_threads <= 0) {
    multi_threads = search_resolve_threads(0);
  }
  printf("10s/move head-to-head (multi-thread vs single-thread)\n");
  printf("Reproduce: ./checkers_bench match10 %d %d %d %d\n", games, time_ms, max_plies,
         multi_threads);
  printf("  %d games, %d ms/move, max %d plies, %d threads vs 1 thread, colors swapped\n", games,
         time_ms, max_plies, multi_threads);
  run_equal_time(multi_threads, time_ms, games, max_plies);
}

int main(int argc, char **argv) {
  init_zobrist();
  if (argc > 1 && strcmp(argv[1], "smp") == 0) {
    int time_ms = argc > 2 ? atoi(argv[2]) : 1000;
    int games = argc > 3 ? atoi(argv[3]) : 2;
    int plies = argc > 4 ? atoi(argv[4]) : 16;
    if (time_ms < 50) {
      time_ms = 1000;
    }
    printf("Chinese Checkers SMP bench\n");
    printf("Reproduce scaling + equal-time: ./checkers_bench smp %d %d %d\n", time_ms, games, plies);
    run_scaling(time_ms);
    run_equal_time(4, time_ms, games, plies);
    return 0;
  }
  if (argc > 1 && strcmp(argv[1], "match10") == 0) {
    int games = argc > 2 ? atoi(argv[2]) : 2;
    int time_ms = argc > 3 ? atoi(argv[3]) : 10000;
    int plies = argc > 4 ? atoi(argv[4]) : 20;
    int multi = argc > 5 ? atoi(argv[5]) : 0;
    run_match10(games, time_ms, plies, multi);
    return 0;
  }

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
  run_scaling(1000);
  run_equal_time(4, 1000, 2, 16);
  printf("\n10-second head-to-head (not part of the default run):\n");
  printf("  ./checkers_bench match10 2 10000 20\n");
  return 0;
}
