#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "baseline.h"
#include "../src/checkers.h"
#include "../src/search.h"

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Keep both engines warm across their own turns without letting either
 * side use the other side's scores. Include the opening in the history. */
static uint64_t side_salt(enum color_t turn) {
  return turn == PIECE_RED ? 0 : UINT64_C(0x517cc1b727220a95);
}

static uint64_t *alloc_history(int max_plies) {
  uint64_t *history = calloc((size_t)max_plies + 2, sizeof(*history));
  if (!history) {
    fprintf(stderr, "cannot allocate game history\n");
    exit(EXIT_FAILURE);
  }
  return history;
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

  uint64_t *hist = alloc_history(max_plies);
  int hist_len = 0;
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
      hist[hist_len++] = game.hash;
      game_apply_move(&game, &book);
    }
  }

  int plies = 0;
  int result = 0; /* 1 new win, 0 draw, -1 new loss */

  while (plies < max_plies && !is_game_over(&game)) {
    if (game_threefold(hist, hist_len, game.hash)) {
      result = 0;
      break;
    }
    struct search_limits_t lim;
    memset(&lim, 0, sizeof(lim));
    lim.max_nodes = node_budget;
    lim.max_depth = 24;
    lim.threads = 1;
    lim.tt_salt = side_salt(game.turn);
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
    hist[hist_len++] = game.hash;
    game_apply_move(&game, &best);
    plies++;
  }

  if (is_game_over(&game)) {
    bool red_won = game.board.red == INITIAL_GREEN;
    bool new_won = red_won ? (new_color == PIECE_RED) : (new_color == PIECE_GREEN);
    result = new_won ? 1 : -1;
  }
  free(hist);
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
  uint64_t tt_probes;
  uint64_t tt_hits;
  uint64_t tt_cutoffs;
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
  stats->tt_probes += info->tt_probes;
  stats->tt_hits += info->tt_hits;
  stats->tt_cutoffs += info->tt_cutoffs;
}

static double approx_ebf(uint64_t nodes, double depth) {
  if (depth < 1.0 || nodes < 2) {
    return 0.0;
  }
  int di = (int)(depth + 0.5);
  if (di < 1) {
    di = 1;
  }
  double lo = 1.0;
  double hi = 64.0;
  for (int i = 0; i < 28; i++) {
    double mid = (lo + hi) * 0.5;
    double value = 1.0;
    for (int k = 0; k < di; k++) {
      value *= mid;
      if (value > 1.0e18) {
        break;
      }
    }
    if (value < (double)nodes) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return (lo + hi) * 0.5;
}

static void stats_print(const char *name, const struct engine_stats *stats);

static void stats_print_search(const char *name, const struct engine_stats *stats) {
  stats_print(name, stats);
  double hit = stats->tt_probes ? (100.0 * (double)stats->tt_hits / (double)stats->tt_probes) : 0.0;
  double cut = stats->tt_probes ? (100.0 * (double)stats->tt_cutoffs / (double)stats->tt_probes) : 0.0;
  double depth = stats->moves ? (double)stats->depth_sum / (double)stats->moves : 0.0;
  double avg_nodes = stats->moves ? (double)stats->nodes / (double)stats->moves : 0.0;
  printf("    tt hit %5.1f%%  cutoff %5.1f%%  ebf %.2f  (from avg nodes and avg depth)\n", hit, cut,
         approx_ebf((uint64_t)avg_nodes, depth));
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
  printf("  %-16s %7d  depth %2d  score %7d  move %02d->%02d  nodes %12llu  time %5lld ms  nps %10.0f\n",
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
  uint64_t *hist = alloc_history(max_plies);
  int hist_len = 0;
  int plies = 0;
  int result = 0;
  while (plies < max_plies && !is_game_over(&game)) {
    if (game_threefold(hist, hist_len, game.hash)) {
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
    lim.tt_salt = side_salt(game.turn);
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
    hist[hist_len++] = game.hash;
    game_apply_move(&game, &best);
    plies++;
  }
  if (is_game_over(&game)) {
    result = (game.board.red == INITIAL_GREEN) ? 1 : -1;
  }
  free(hist);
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

enum { ENG_NEW = 0, ENG_BASE = 1, ENG_OLD_EVAL = 2, ENG_NO_ENDGAME = 3 };

struct side_spec {
  int kind;
  int threads;
  int time_ms;
  uint64_t max_nodes;
  const char *name;
};

static void apply_opening(struct game_t *game, int index, uint64_t *hist, int *hist_len) {
  struct move_t buf[MAX_MOVES];
  struct move_t fwd[64];
  int n = gen_moves(&game->board, game->board.red, buf, MAX_MOVES);
  int nf = 0;
  for (int i = 0; i < n && nf < 64; i++) {
    if (forward_distance(PIECE_RED, buf[i].src, buf[i].dst) > 0) {
      fwd[nf++] = buf[i];
    }
  }
  if (nf <= 0) {
    return;
  }
  hist[(*hist_len)++] = game->hash;
  game_apply_move(game, &fwd[index % nf]);
  n = gen_moves(&game->board, game->board.green, buf, MAX_MOVES);
  nf = 0;
  for (int i = 0; i < n && nf < 64; i++) {
    if (forward_distance(PIECE_GREEN, buf[i].src, buf[i].dst) > 0) {
      fwd[nf++] = buf[i];
    }
  }
  if (nf <= 0) {
    return;
  }
  hist[(*hist_len)++] = game->hash;
  game_apply_move(game, &fwd[(index / 3) % nf]);
}

static void merge_stats(struct engine_stats *dst, const struct engine_stats *src) {
  dst->moves += src->moves;
  dst->depth_sum += src->depth_sum;
  dst->nodes += src->nodes;
  dst->millis += src->millis;
  dst->tt_probes += src->tt_probes;
  dst->tt_hits += src->tt_hits;
  dst->tt_cutoffs += src->tt_cutoffs;
  if (src->moves && src->depth_min < dst->depth_min) {
    dst->depth_min = src->depth_min;
  }
  if (src->depth_max > dst->depth_max) {
    dst->depth_max = src->depth_max;
  }
}

static int think_side(struct side_spec *side, struct game_t *game, struct move_t *best,
                      struct search_info_t *info, const uint64_t *hist, int hist_len) {
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = side->time_ms;
  lim.max_nodes = side->max_nodes;
  lim.max_depth = 32;
  lim.threads = side->threads;
  lim.disable_endgame = side->kind == ENG_NO_ENDGAME;
  lim.tt_salt = side_salt(game->turn);
  lim.history = hist;
  lim.history_len = hist_len;
  if (side->kind == ENG_BASE) {
    return baseline_think(game, best, &lim, info);
  }
  if (side->kind == ENG_OLD_EVAL) {
    search_set_evaluator(classic_evaluate);
  } else {
    search_set_evaluator(NULL);
  }
  int score = think(game, best, &lim, info);
  search_set_evaluator(NULL);
  return score;
}

static int play_specs(struct side_spec *red, struct side_spec *green, int max_plies, int opening,
                      struct engine_stats *red_stats, struct engine_stats *green_stats, int *plies_out) {
  clear_hash_table();
  search_reset_heuristics();
  baseline_clear();
  struct game_t game;
  init_game(&game);
  uint64_t *hist = alloc_history(max_plies);
  int hist_len = 0;
  if (opening >= 0) {
    apply_opening(&game, opening, hist, &hist_len);
  }
  int plies = 0;
  int result = 0;
  while (plies < max_plies && !is_game_over(&game)) {
    if (game_threefold(hist, hist_len, game.hash)) {
      break;
    }
    struct side_spec *side = game.turn == PIECE_RED ? red : green;
    struct engine_stats *acc = game.turn == PIECE_RED ? red_stats : green_stats;
    struct search_info_t info;
    memset(&info, 0, sizeof(info));
    struct move_t best = {-1, -1};
    int64_t t0 = now_ms();
    think_side(side, &game, &best, &info, hist, hist_len);
    stats_add(acc, &info, now_ms() - t0);
    if (!game_is_move_valid(&game, &best)) {
      result = game.turn == PIECE_RED ? -1 : 1;
      break;
    }
    hist[hist_len++] = game.hash;
    game_apply_move(&game, &best);
    plies++;
  }
  if (result == 0 && is_game_over(&game)) {
    result = (game.board.red == INITIAL_GREEN) ? 1 : -1;
  }
  free(hist);
  *plies_out = plies;
  return result;
}

static void run_match(const char *title, struct side_spec a, struct side_spec b, int games, int max_plies) {
  if (games < 2) {
    games = 2;
  }
  if (max_plies < 20) {
    max_plies = 20;
  }
  printf("\n%s\n", title);
  printf("  %s vs %s, %d games, max %d plies, colors swapped, paired openings\n", a.name, b.name,
         games, max_plies);
  struct engine_stats as;
  struct engine_stats bs;
  stats_init(&as);
  stats_init(&bs);
  int wins = 0, draws = 0, losses = 0;
  int finished = 0;
  for (int g = 0; g < games; g++) {
    int a_red = (g % 2) == 0;
    int opening = g / 2;
    struct side_spec red = a_red ? a : b;
    struct side_spec green = a_red ? b : a;
    struct engine_stats red_stats;
    struct engine_stats green_stats;
    stats_init(&red_stats);
    stats_init(&green_stats);
    int plies = 0;
    int64_t t0 = now_ms();
    int result = play_specs(&red, &green, max_plies, opening, &red_stats, &green_stats, &plies);
    int a_result = a_red ? result : -result;
    const char *tag = a_result > 0 ? "win" : (a_result < 0 ? "loss" : "draw");
    const char *why = "cap";
    if (a_result != 0 || plies < max_plies) {
      why = a_result == 0 ? "rep" : "end";
      if (a_result != 0) {
        finished++;
      }
    }
    printf("  game %2d  %-12s  %-5s  plies %3d  %-3s  opening %2d  %lld ms\n", g,
           a_red ? "A=red" : "A=green", tag, plies, why, opening, (long long)(now_ms() - t0));
    fflush(stdout);
    if (a_result > 0) {
      wins++;
    } else if (a_result < 0) {
      losses++;
    } else {
      draws++;
    }
    merge_stats(&as, a_red ? &red_stats : &green_stats);
    merge_stats(&bs, a_red ? &green_stats : &red_stats);
  }
  printf("Result for %s: %d win, %d draw, %d loss  (terminal games %d)\n", a.name, wins, draws,
         losses, finished);
  stats_print_search(a.name, &as);
  stats_print_search(b.name, &bs);
  fflush(stdout);
}

static struct side_spec spec_new(const char *name, int threads, int time_ms, uint64_t nodes) {
  struct side_spec s;
  s.kind = ENG_NEW;
  s.threads = threads;
  s.time_ms = time_ms;
  s.max_nodes = nodes;
  s.name = name;
  return s;
}

static struct side_spec spec_kind(int kind, const char *name, int threads, int time_ms, uint64_t nodes) {
  struct side_spec s = spec_new(name, threads, time_ms, nodes);
  s.kind = kind;
  return s;
}

static void run_ablate(int argc, char **argv) {
  const char *which = argc > 2 ? argv[2] : "threads";
  int games = argc > 3 ? atoi(argv[3]) : 20;
  int budget = argc > 4 ? atoi(argv[4]) : 200;
  int plies = argc > 5 ? atoi(argv[5]) : 160;
  if (games < 2) {
    games = 2;
  }
  if (budget < 1) {
    budget = 200;
  }
  if (plies < 40) {
    plies = 160;
  }
  printf("Full-game ablation\n");
  printf("Reproduce: ./checkers_bench ablate %s %d %d %d\n", which, games, budget, plies);
  if (strcmp(which, "threads") == 0) {
    run_match("Ablation 1: 4-thread vs 1-thread, equal wall time",
              spec_new("4-thread", 4, budget, 0), spec_new("1-thread", 1, budget, 0), games, plies);
  } else if (strcmp(which, "endgame") == 0) {
    run_match("Solo table vs same engine without the table, equal nodes",
              spec_new("table", 1, 0, (uint64_t)budget),
              spec_kind(ENG_NO_ENDGAME, "no-table", 1, 0, (uint64_t)budget), games, plies);
  } else if (strcmp(which, "eval-time") == 0) {
    run_match("Equal-time ablation: tuned eval vs classic eval, 1 thread",
              spec_new("tuned", 1, budget, 0),
              spec_kind(ENG_OLD_EVAL, "classic", 1, budget, 0), games, plies);
  } else if (strcmp(which, "eval-time4") == 0) {
    run_match("Equal-time ablation: tuned eval vs classic eval, 4 threads",
              spec_new("tuned-4", 4, budget, 0),
              spec_kind(ENG_OLD_EVAL, "classic-4", 4, budget, 0), games, plies);
  } else if (strcmp(which, "eval-nodes") == 0) {
    uint64_t nodes = (uint64_t)budget;
    run_match("Equal-node ablation: tuned eval vs classic eval, 1 thread",
              spec_new("tuned", 1, 0, nodes),
              spec_kind(ENG_OLD_EVAL, "classic", 1, 0, nodes), games, plies);
  } else if (strcmp(which, "search") == 0) {
    run_match("New search + old eval vs baseline, equal wall time",
              spec_kind(ENG_OLD_EVAL, "new-search", 1, budget, 0),
              spec_kind(ENG_BASE, "baseline", 1, budget, 0), games, plies);
  } else if (strcmp(which, "base1") == 0) {
    run_match("Ablation 3: new 1-thread vs baseline, equal wall time",
              spec_new("new-1", 1, budget, 0), spec_kind(ENG_BASE, "baseline", 1, budget, 0), games,
              plies);
  } else if (strcmp(which, "base4") == 0) {
    run_match("End-to-end: tuned 4-thread vs original baseline, equal wall time",
              spec_new("tuned-4", 4, budget, 0), spec_kind(ENG_BASE, "baseline", 1, budget, 0), games,
              plies);
  } else if (strcmp(which, "cache") == 0) {
    printf("Eval-cache comparison, %d ms, initial position\n", budget);
    for (int local = 0; local <= 1; local++) {
      game_set_local_eval_cache(local);
      for (int threads = 1; threads <= 4; threads *= 2) {
        uint64_t nodes = 0;
        double nps = 0;
        struct game_t game;
        init_game(&game);
        char label[32];
        snprintf(label, sizeof(label), local ? "local" : "shared");
        scale_one(label, &game, threads, budget, &nodes, &nps);
      }
    }
    game_set_local_eval_cache(0);
  } else {
    printf("Unknown ablation '%s'\n", which);
    printf("Use threads, endgame, eval-time, eval-time4, eval-nodes, base1, base4, or cache\n");
  }
}

static void run_eval_nps(int time_ms) {
  if (time_ms < 20) {
    time_ms = 200;
  }
  printf("Eval speed, %d ms, cold TT. Tuned uses game_evaluate; classic uses classic_evaluate.\n",
         time_ms);
  printf("Reproduce: ./checkers_bench nps %d\n", time_ms);
  struct game_t initial;
  struct game_t mid;
  init_game(&initial);
  build_midgame(&mid);
  struct game_t *positions[2] = {&initial, &mid};
  const char *names[2] = {"initial", "midgame"};
  int threads[2] = {1, 4};
  for (int p = 0; p < 2; p++) {
    for (int t = 0; t < 2; t++) {
      uint64_t nodes = 0;
      double nps = 0;
      search_set_evaluator(NULL);
      char tuned[32];
      snprintf(tuned, sizeof(tuned), "%s/tuned", names[p]);
      scale_one(tuned, positions[p], threads[t], time_ms, &nodes, &nps);
      search_set_evaluator(classic_evaluate);
      char classic[32];
      snprintf(classic, sizeof(classic), "%s/classic", names[p]);
      scale_one(classic, positions[p], threads[t], time_ms, &nodes, &nps);
    }
  }
  search_set_evaluator(NULL);
}

int main(int argc, char **argv) {
  init_zobrist();
  if (argc > 1 && strcmp(argv[1], "ablate") == 0) {
    run_ablate(argc, argv);
    return 0;
  }
  if (argc > 1 && strcmp(argv[1], "nps") == 0) {
    int time_ms = argc > 2 ? atoi(argv[2]) : 200;
    run_eval_nps(time_ms);
    return 0;
  }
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
  printf("Games 0..1 start from the initial position. Later pairs share a red book move.\n");
  fflush(stdout);

  int wins = 0, draws = 0, losses = 0;
  int pure_w = 0, pure_d = 0, pure_l = 0;
  uint64_t new_nodes = 0, base_nodes = 0;
  int new_depth = 0, base_depth = 0, new_moves = 0, base_moves = 0;
  int64_t t0 = now_ms();

  for (int g = 0; g < games; g++) {
    enum color_t color = (g % 2 == 0) ? PIECE_RED : PIECE_GREEN;
    int opening = (g < 2) ? -1 : (g - 2) / 2;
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
