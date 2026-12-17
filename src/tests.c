#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "baseline.h"
#include "checkers.h"
#include "search.h"

static int failures = 0;

#define EXPECT(cond)                                                                 \
  do {                                                                               \
    if (!(cond)) {                                                                   \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
      failures++;                                                                    \
    }                                                                                \
  } while (0)

static int popcount_u128(uint128_t u) {
  int n = 0;
  while (u) {
    u &= u - 1;
    n++;
  }
  return n;
}

static int brute_legal(struct game_t *game) {
  int n = 0;
  for (int src = 0; src < 81; src++) {
    for (int dst = 0; dst < 81; dst++) {
      struct move_t m = {(int8_t)src, (int8_t)dst};
      if (game_is_move_valid(game, &m)) {
        n++;
      }
    }
  }
  return n;
}

static void expect_gen_matches(struct game_t *game) {
  struct move_t buf[MAX_MOVES];
  uint128_t from = game->turn == PIECE_RED ? game->board.red : game->board.green;
  int n = gen_moves(&game->board, from, buf, MAX_MOVES);
  EXPECT(n > 0);
  EXPECT(n < MAX_MOVES);
  EXPECT(n == brute_legal(game));
  for (int i = 0; i < n; i++) {
    EXPECT(game_is_move_valid(game, &buf[i]));
    for (int j = i + 1; j < n; j++) {
      EXPECT(!(buf[i].src == buf[j].src && buf[i].dst == buf[j].dst));
    }
  }
}

static void test_geometry(void) {
  EXPECT(cc_goal_depth(PIECE_GREEN, 80) == 4);
  EXPECT(cc_goal_depth(PIECE_GREEN, 79) == 3);
  EXPECT(cc_goal_depth(PIECE_GREEN, 71) == 3);
  EXPECT(cc_goal_depth(PIECE_GREEN, 53) == 1);
  EXPECT(cc_goal_depth(PIECE_GREEN, 40) == 0);
  EXPECT(cc_goal_depth(PIECE_RED, 0) == 4);
  EXPECT(cc_goal_depth(PIECE_RED, 27) == 1);
  EXPECT(cc_goal_depth(PIECE_RED, 40) == 0);
  EXPECT(cc_dist_to_goal(PIECE_RED, 0) == 0);
  EXPECT(cc_dist_to_goal(PIECE_GREEN, 80) == 0);
  EXPECT(cc_dist_to_goal(PIECE_GREEN, 0) > 3);
  EXPECT(cc_dist_to_goal(PIECE_RED, 4) <= 3);
  EXPECT(cc_adjacent(0, 1));
  EXPECT(cc_adjacent(1, 0));
  EXPECT(cc_adjacent(80, 79));
  EXPECT(cc_adjacent(3, 4));
  EXPECT(!cc_adjacent(0, 80));
  EXPECT(cc_is_goal(PIECE_RED, 0));
  EXPECT(!cc_is_goal(PIECE_RED, 4));
  EXPECT(cc_is_goal(PIECE_GREEN, 80));
  EXPECT(!cc_is_goal(PIECE_GREEN, 4));
}

static void test_start_and_moves(void) {
  struct game_t game;
  init_game(&game);
  EXPECT(popcount_u128(game.board.red) == 10);
  EXPECT(popcount_u128(game.board.green) == 10);
  EXPECT(!is_game_over(&game));
  EXPECT(cc_goal_count(&game.board, PIECE_RED) == 0);
  EXPECT(cc_goal_count(&game.board, PIECE_GREEN) == 0);
  int eval = game_evaluate(&game);
  EXPECT(eval == 0);

  expect_gen_matches(&game);
  game.turn = PIECE_GREEN;
  game_hash(&game);
  expect_gen_matches(&game);
  game.turn = PIECE_RED;
  game_hash(&game);

  struct move_t bad = {0, 80};
  EXPECT(!game_is_move_valid(&game, &bad));
  struct move_t none = {-1, -1};
  EXPECT(!game_is_move_valid(&game, &none));
}

static void test_apply_undo_hash(void) {
  struct game_t game;
  init_game(&game);
  struct move_t buf[MAX_MOVES];
  int n = gen_moves(&game.board, game.board.red, buf, MAX_MOVES);
  EXPECT(n > 0);
  uint64_t h0 = game.hash;
  struct board_t b0 = game.board;
  int round0 = game.round;
  enum color_t turn0 = game.turn;

  game_apply_move(&game, &buf[0]);
  EXPECT(game.hash != h0 || game.board.red != b0.red);
  uint64_t hin = game.hash;
  game_hash(&game);
  EXPECT(game.hash == hin);

  game_undo_move(&game, &buf[0]);
  EXPECT(game.hash == h0);
  EXPECT(game.board.red == b0.red);
  EXPECT(game.board.green == b0.green);
  EXPECT(game.round == round0);
  EXPECT(game.turn == turn0);

  uint64_t hn = game.hash;
  int rn = game.round;
  enum color_t tn = game.turn;
  game_apply_null_move(&game);
  game_undo_null_move(&game);
  EXPECT(game.hash == hn);
  EXPECT(game.round == rn);
  EXPECT(game.turn == tn);
}

static void test_random_walk(void) {
  srand(12345);
  for (int trial = 0; trial < 6; trial++) {
    struct game_t game;
    init_game(&game);
    for (int ply = 0; ply < 12 && !is_game_over(&game); ply++) {
      if (ply == 0 || ply == 5) {
        expect_gen_matches(&game);
      }
      struct move_t buf[MAX_MOVES];
      uint128_t from = game.turn == PIECE_RED ? game.board.red : game.board.green;
      int n = gen_moves(&game.board, from, buf, MAX_MOVES);
      EXPECT(n > 0 && n < MAX_MOVES);
      struct move_t mv = buf[rand() % n];
      struct game_t saved = game;
      game_apply_move(&game, &mv);
      uint64_t inc = game.hash;
      game_hash(&game);
      EXPECT(game.hash == inc);
      game_undo_move(&game, &mv);
      EXPECT(game.hash == saved.hash);
      EXPECT(game.board.red == saved.board.red);
      EXPECT(game.board.green == saved.board.green);
      EXPECT(game.turn == saved.turn);
      EXPECT(game.round == saved.round);
      game_apply_move(&game, &mv);
    }
  }
}

static void test_tt_safety(void) {
  clear_hash_table();
  tt_new_search();

  struct move_t mv = {1, 2};
  record_hash(0, 42, 3, HASH_EXACT, 0, &mv);
  struct hash_entry_t *e = probe_hash(0);
  EXPECT(e != NULL);
  EXPECT(e->value == 42);
  EXPECT(e->best.src == 1 && e->best.dst == 2);
  int out = 0;
  EXPECT(tt_is_cutoff(e, 3, SCORE_MIN, SCORE_MAX, 0, &out));
  EXPECT(out == 42);
  EXPECT(!tt_is_cutoff(e, 4, SCORE_MIN, SCORE_MAX, 0, &out));
  EXPECT(probe_hash(0) != NULL);

  clear_hash_table();
  EXPECT(probe_hash(0) == NULL);

  tt_new_search();
  record_hash(0x1111, 50, 4, HASH_ALPHA, 0, &mv);
  e = probe_hash(0x1111);
  EXPECT(e != NULL);
  EXPECT(e->best.src == 1);
  EXPECT(!tt_is_cutoff(e, 4, 0, 100, 0, &out));
  EXPECT(tt_is_cutoff(e, 4, 100, 200, 0, &out));
  EXPECT(out == 50);
  EXPECT(probe_hash(0x1111)->best.src == 1);

  record_hash(0x1111, 7, 2, HASH_EXACT, 0, &mv);
  e = probe_hash(0x1111);
  EXPECT(e->depth == 4);
  EXPECT(e->value == 50);

  tt_new_search();
  e = probe_hash(0x1111);
  EXPECT(e != NULL);
  EXPECT(e->depth == 4);
  EXPECT(e->key == 0x1111);

  struct game_t game;
  init_game(&game);
  clear_hash_table();
  tt_new_search();
  struct move_t best = {99, 99};
  int sc = alpha_beta_search(&game, 2, 50000, 50001, &best, 0);
  EXPECT(best.src != 99);
  EXPECT(best.src == -1 || game_is_move_valid(&game, &best));
  EXPECT(sc <= 50000);
  e = probe_hash(game.hash);
  if (e != NULL) {
    EXPECT(e->best.src == -1 ||
           (e->best.src >= 0 && e->best.src < 81 && game_is_move_valid(&game, &e->best)));
  }

  struct move_t illegal = {0, 80};
  record_hash(game.hash, 123, 8, HASH_EXACT, 0, &illegal);
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.max_depth = 1;
  lim.time_ms = 2000;
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  best = (struct move_t){99, 99};
  struct board_t board = game.board;
  uint64_t hash = game.hash;
  think(&game, &best, &lim, &info);
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(!(best.src == 0 && best.dst == 80));
  EXPECT(game.board.red == board.red);
  EXPECT(game.board.green == board.green);
  EXPECT(game.hash == hash);
}

static void test_timeout_and_repetition(void) {
  clear_hash_table();
  tt_new_search();
  struct move_t sentinel = {3, 4};
  record_hash(0xabc123, 777, 6, HASH_EXACT, 0, &sentinel);

  struct game_t game;
  init_game(&game);
  EXPECT(game.hash != 0xabc123);

  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = -1;
  lim.max_depth = 12;
  struct move_t best = {99, 99};
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  uint64_t hash = game.hash;
  struct board_t board = game.board;
  think(&game, &best, &lim, &info);
  EXPECT(info.timed_out);
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(game.hash == hash);
  EXPECT(game.board.red == board.red);
  struct hash_entry_t *e = probe_hash(0xabc123);
  EXPECT(e != NULL && e->value == 777 && e->best.src == 3 && e->best.dst == 4);

  memset(&lim, 0, sizeof(lim));
  lim.time_ms = 40;
  lim.max_depth = 16;
  lim.max_nodes = 4000;
  best = (struct move_t){-1, -1};
  think(&game, &best, &lim, &info);
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(game.board.red == board.red);
  EXPECT(game.hash == hash);

  uint64_t h = game.hash;
  memset(&lim, 0, sizeof(lim));
  lim.history = &h;
  lim.history_len = 1;
  lim.max_depth = 3;
  lim.time_ms = 1000;
  int sc = think(&game, &best, &lim, &info);
  EXPECT(sc == 0);
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(game.hash == hash);
}

static void test_prune_policy(void) {
  int fd = forward_distance(PIECE_RED, 53, 80);
  EXPECT(fd <= -2);
  EXPECT(search_prune_backward(PIECE_RED, 53, 80, false, 0));
  EXPECT(search_prune_backward(PIECE_RED, 53, 80, true, 0));
  EXPECT(search_prune_backward(PIECE_RED, 53, 80, false, 8));
  EXPECT(cc_dist_to_goal(PIECE_RED, 4) <= 3);
  EXPECT(search_prune_backward(PIECE_RED, 4, 40, false, 0) ==
         (forward_distance(PIECE_RED, 4, 40) < -1));
  EXPECT(forward_distance(PIECE_RED, 80, 71) >= -1);
  EXPECT(!search_prune_backward(PIECE_RED, 80, 71, false, 0));
}

static void setup_mate_in_one(struct game_t *game) {
  memset(game, 0, sizeof(*game));
  int reds[10] = {0, 1, 2, 9, 10, 11, 18, 19, 27, 4};
  int greens[10] = {8, 17, 26, 35, 44, 52, 60, 68, 76, 7};
  for (int i = 0; i < 10; i++) {
    game->board.red |= MASK_AT(reds[i]);
    game->board.green |= MASK_AT(greens[i]);
  }
  game->turn = PIECE_RED;
  game->round = 40;
  game_hash(game);
}

static void test_endgame_win(void) {
  struct game_t game;
  setup_mate_in_one(&game);
  struct move_t win = {4, 3};
  EXPECT(game_is_move_valid(&game, &win));
  EXPECT(!is_game_over(&game));

  struct game_t after = game;
  game_apply_move(&after, &win);
  EXPECT(after.board.red == INITIAL_GREEN);
  EXPECT(is_game_over(&after));
  EXPECT(game_evaluate(&after) < 0);

  game.turn = PIECE_RED;
  game_hash(&game);
  clear_hash_table();
  search_reset_heuristics();
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.max_depth = 2;
  lim.time_ms = 2000;
  struct move_t best = {-1, -1};
  struct search_info_t info;
  int sc = think(&game, &best, &lim, &info);
  EXPECT(best.src == 4 && best.dst == 3);
  EXPECT(sc >= SCORE_WIN - 4);
  EXPECT(info.depth >= 1);

  struct game_t won = after;
  won.turn = PIECE_GREEN;
  game_hash(&won);
  EXPECT(is_game_over(&won));
  int term = game_evaluate(&won);
  EXPECT(term <= -SCORE_WIN + 1);
}

static void test_tt_persists_across_moves(void) {
  clear_hash_table();
  search_reset_heuristics();
  struct game_t game;
  init_game(&game);
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.max_depth = 3;
  lim.time_ms = 3000;
  struct move_t best;
  struct search_info_t info;
  think(&game, &best, &lim, &info);
  struct hash_entry_t *e = probe_hash(game.hash);
  EXPECT(e != NULL);
  EXPECT(e->depth >= 1);
  int depth = e->depth;
  uint64_t key = e->key;
  tt_new_search();
  e = probe_hash(game.hash);
  EXPECT(e != NULL);
  EXPECT(e->key == key);
  EXPECT(e->depth >= depth);
  EXPECT(game_is_move_valid(&game, &best));
}

static int64_t test_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void test_threads_one_deterministic(void) {
  clear_hash_table();
  search_reset_heuristics();
  struct game_t game;
  init_game(&game);
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.max_depth = 2;
  lim.time_ms = 5000;
  lim.threads = 1;
  struct move_t a = {-1, -1};
  struct move_t b = {-1, -1};
  struct search_info_t ia;
  struct search_info_t ib;
  memset(&ia, 0, sizeof(ia));
  memset(&ib, 0, sizeof(ib));
  int sa = think(&game, &a, &lim, &ia);
  clear_hash_table();
  search_reset_heuristics();
  int sb = think(&game, &b, &lim, &ib);
  EXPECT(sa == sb);
  EXPECT(a.src == b.src && a.dst == b.dst);
  EXPECT(game_is_move_valid(&game, &a));
  EXPECT(ia.threads == 1 && ib.threads == 1);
  EXPECT(ia.depth == ib.depth);
  EXPECT(game.board.red == INITIAL_RED);
  EXPECT(game.board.green == INITIAL_GREEN);
}

static void test_mate_thread_counts(void) {
  int counts[2] = {1, 4};
  for (int i = 0; i < 2; i++) {
    struct game_t game;
    setup_mate_in_one(&game);
    clear_hash_table();
    search_reset_heuristics();
    struct search_limits_t lim;
    memset(&lim, 0, sizeof(lim));
    lim.max_depth = 2;
    lim.time_ms = 2000;
    lim.threads = counts[i];
    struct move_t best = {-1, -1};
    struct search_info_t info;
    memset(&info, 0, sizeof(info));
    int sc = think(&game, &best, &lim, &info);
    EXPECT(best.src == 4 && best.dst == 3);
    EXPECT(sc >= SCORE_WIN - 4);
    EXPECT(info.threads == counts[i]);
    EXPECT(game.board.red != INITIAL_GREEN);
  }
}

static void test_tight_timeout(void) {
  struct game_t game;
  init_game(&game);
  uint64_t hash = game.hash;
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = 1;
  lim.max_depth = 20;
  lim.threads = 4;
  struct move_t best = {-1, -1};
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  int64_t t0 = test_now_ms();
  think(&game, &best, &lim, &info);
  int64_t dt = test_now_ms() - t0;
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(dt < 1000);
  EXPECT(info.timed_out);
  EXPECT(info.threads == 4);
  EXPECT(game.hash == hash);
  EXPECT(game.board.red == INITIAL_RED);
}

static void test_repeated_start_cancel(void) {
  struct game_t game;
  init_game(&game);
  uint64_t hash = game.hash;
  for (int i = 0; i < 8; i++) {
    atomic_bool cancel = false;
    struct search_limits_t lim;
    memset(&lim, 0, sizeof(lim));
    lim.max_depth = 14;
    lim.threads = (i % 2 == 0) ? 1 : 4;
    lim.time_ms = (i % 2 == 0) ? 8 : 1500;
    lim.cancel = &cancel;
    if (i % 3 == 0) {
      atomic_store(&cancel, true);
    }
    struct move_t best = {-1, -1};
    struct search_info_t info;
    memset(&info, 0, sizeof(info));
    think(&game, &best, &lim, &info);
    EXPECT(game_is_move_valid(&game, &best));
    EXPECT(game.hash == hash);
    EXPECT(game.board.red == INITIAL_RED);
  }
}

struct stress_arg {
  atomic_int *bad;
};

static void *stress_fn(void *arg) {
  struct stress_arg *job = arg;
  struct game_t game;
  init_game(&game);
  uint64_t hash = game.hash;
  uint128_t red = game.board.red;
  for (int k = 0; k < 3; k++) {
    atomic_bool cancel = false;
    struct search_limits_t lim;
    memset(&lim, 0, sizeof(lim));
    lim.time_ms = 30;
    lim.max_depth = 8;
    lim.threads = 2;
    lim.max_nodes = 30000;
    lim.cancel = &cancel;
    if (k == 2) {
      atomic_store(&cancel, true);
    }
    struct move_t best = {-1, -1};
    struct search_info_t info;
    memset(&info, 0, sizeof(info));
    think(&game, &best, &lim, &info);
    if (!game_is_move_valid(&game, &best) || game.hash != hash || game.board.red != red) {
      atomic_fetch_add(job->bad, 1);
    }
  }
  return NULL;
}

static void test_concurrent_searches(void) {
  atomic_int bad = 0;
  game_set_local_eval_cache(0);
  struct stress_arg args[4];
  pthread_t threads[4];
  for (int i = 0; i < 4; i++) {
    args[i].bad = &bad;
    if (pthread_create(&threads[i], NULL, stress_fn, &args[i]) != 0) {
      EXPECT(0);
      return;
    }
  }
  for (int i = 0; i < 4; i++) {
    pthread_join(threads[i], NULL);
  }
  game_set_local_eval_cache(1);
  EXPECT(atomic_load(&bad) == 0);
}

struct cancel_later {
  atomic_bool *flag;
};

static void *cancel_later_fn(void *arg) {
  struct cancel_later *job = arg;
  struct timespec ts;
  ts.tv_sec = 0;
  ts.tv_nsec = 40 * 1000 * 1000;
  nanosleep(&ts, NULL);
  atomic_store(job->flag, true);
  return NULL;
}

static void test_cancel_during_search(void) {
  atomic_bool cancel = false;
  struct cancel_later job;
  job.flag = &cancel;
  pthread_t thread;
  EXPECT(pthread_create(&thread, NULL, cancel_later_fn, &job) == 0);
  struct game_t game;
  init_game(&game);
  uint64_t hash = game.hash;
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = 4000;
  lim.max_depth = 24;
  lim.threads = 4;
  lim.cancel = &cancel;
  struct move_t best = {-1, -1};
  struct search_info_t info;
  memset(&info, 0, sizeof(info));
  int64_t t0 = test_now_ms();
  think(&game, &best, &lim, &info);
  int64_t dt = test_now_ms() - t0;
  pthread_join(thread, NULL);
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(dt < 2000);
  EXPECT(game.hash == hash);
  EXPECT(info.threads == 4);
}

static void *tt_hammer(void *arg) {
  atomic_int *bad = arg;
  unsigned seed = (unsigned)(uintptr_t)pthread_self();
  for (int i = 0; i < 2000; i++) {
    seed = seed * 1103515245u + 12345u;
    uint64_t key = ((uint64_t)seed << 1) ^ 0x9e3779b97f4a7c15ULL;
    struct move_t mv;
    mv.src = (int8_t)(seed % 81);
    mv.dst = (int8_t)((seed / 81) % 81);
    int flag = (int)(seed % 3) + 1;
    record_hash(key, (int)(seed % 400) - 200, (int)(seed % 6) + 1, (enum hash_flag_t)flag, 0, &mv);
    struct hash_entry_t *entry = probe_hash(key);
    if (entry != NULL) {
      if (entry->flag < HASH_EXACT || entry->flag > HASH_BETA || entry->best.src < -1 ||
          entry->best.src >= 81 || entry->best.dst < -1 || entry->best.dst >= 81 ||
          entry->depth < 0 || entry->depth > 64) {
        atomic_fetch_add(bad, 1);
      }
    }
  }
  return NULL;
}

static void test_lockless_tt_hammer(void) {
  atomic_int bad = 0;
  pthread_t threads[4];
  for (int i = 0; i < 4; i++) {
    EXPECT(pthread_create(&threads[i], NULL, tt_hammer, &bad) == 0);
  }
  for (int i = 0; i < 4; i++) {
    pthread_join(threads[i], NULL);
  }
  EXPECT(atomic_load(&bad) == 0);
  clear_hash_table();
  tt_new_search();
  struct move_t mv = {6, 7};
  record_hash(0x55aa, 11, 3, HASH_EXACT, 0, &mv);
  struct hash_entry_t *entry = probe_hash(0x55aa);
  EXPECT(entry != NULL);
  EXPECT(entry->value == 11);
  EXPECT(entry->depth == 3);
  EXPECT(entry->best.src == 6 && entry->best.dst == 7);
}

static void test_parallel_node_gain(void) {
  struct game_t game;
  init_game(&game);
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.time_ms = 400;
  lim.max_depth = 20;
  lim.threads = 1;
  struct move_t best = {-1, -1};
  struct search_info_t one;
  struct search_info_t many;
  memset(&one, 0, sizeof(one));
  memset(&many, 0, sizeof(many));
  clear_hash_table();
  search_reset_heuristics();
  think(&game, &best, &lim, &one);
  EXPECT(game_is_move_valid(&game, &best));
  lim.threads = 4;
  clear_hash_table();
  search_reset_heuristics();
  think(&game, &best, &lim, &many);
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(one.nodes > 1000);
  EXPECT(many.nodes > one.nodes);
  EXPECT(many.threads == 4);
  EXPECT(game.board.red == INITIAL_RED);
}

static void test_baseline_legal(void) {
  struct game_t game;
  init_game(&game);
  int base = baseline_evaluate(&game);
  EXPECT(base == 0);
  struct search_limits_t lim;
  memset(&lim, 0, sizeof(lim));
  lim.max_depth = 2;
  lim.max_nodes = 20000;
  lim.time_ms = 2000;
  struct move_t best = {-1, -1};
  struct search_info_t info;
  baseline_think(&game, &best, &lim, &info);
  EXPECT(game_is_move_valid(&game, &best));
  EXPECT(game.board.red == INITIAL_RED);
}

int main(void) {
  init_zobrist();
  test_geometry();
  test_start_and_moves();
  test_apply_undo_hash();
  test_random_walk();
  test_tt_safety();
  test_timeout_and_repetition();
  test_prune_policy();
  test_endgame_win();
  test_tt_persists_across_moves();
  test_threads_one_deterministic();
  test_mate_thread_counts();
  test_tight_timeout();
  test_repeated_start_cancel();
  test_concurrent_searches();
  test_cancel_during_search();
  test_lockless_tt_hammer();
  test_parallel_node_gain();
  test_baseline_legal();
  if (failures == 0) {
    printf("ok\n");
    return 0;
  }
  printf("%d failure(s)\n", failures);
  return 1;
}
