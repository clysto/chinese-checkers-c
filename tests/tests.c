#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../tools/baseline.h"
#include "../src/checkers.h"
#include "../src/search.h"
#include "../src/endgame.h"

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
  struct game_t green_turn = game;
  green_turn.turn = PIECE_GREEN;
  game_hash(&green_turn);
  EXPECT(game_evaluate(&green_turn) == eval);
  EXPECT(classic_evaluate(&game) == 0);
  int weights_match = 1;
  for (int i = 0; i < EVAL_FEATURE_COUNT; i++) {
    if (EVAL_W_MG[i] != EVAL_W_MG_INIT[i] || EVAL_W_EG[i] != EVAL_W_EG_INIT[i]) {
      weights_match = 0;
    }
  }
  if (weights_match) {
    EXPECT(eval == 0);
  }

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

  struct move_t cycle[] = {{53, 52}, {3, 4}, {52, 53}, {4, 3}};
  uint64_t hist[8];
  lim = (struct search_limits_t){.threads = 1, .max_depth = 4};
  clear_hash_table();
  search_reset_heuristics();
  struct move_t fresh;
  int expected = think(&game, &fresh, &lim, NULL);
  for (int i = 0; i < 8; i++) {
    hist[i] = game.hash;
    EXPECT(game_is_move_valid(&game, &cycle[i % 4]));
    game_apply_move(&game, &cycle[i % 4]);
    if (i == 3) {
      EXPECT(game.hash == hash);
      EXPECT(!game_threefold(hist, 4, hash));
      lim.history = hist;
      lim.history_len = 4;
      clear_hash_table();
      search_reset_heuristics();
      EXPECT(think(&game, &best, &lim, &info) == expected);
      EXPECT(best.src == fresh.src && best.dst == fresh.dst);
      EXPECT(info.nodes > 4 && info.depth == 4);
    }
  }
  EXPECT(game_threefold(hist, 8, game.hash));
  lim.history_len = 8;
  for (int threads = 1; threads <= 4; threads *= 4) {
    lim.threads = threads;
    EXPECT(think(&game, &best, &lim, &info) == 0);
    EXPECT(info.depth == 0 && info.nodes == 0 && !info.timed_out);
    EXPECT(best.src == -1 && best.dst == -1);
  }
  EXPECT(game.hash == hash);
}

static int constant_score(struct game_t *game) {
  (void)game;
  return 1234;
}

static void test_eval_isolation(void) {
  struct game_t game;
  init_game(&game);
  struct move_t best;
  struct search_info_t info;
  struct search_limits_t lim = {.max_depth = 4, .threads = 1};
  clear_hash_table();
  int tuned = think(&game, &best, &lim, &info);
  EXPECT(tuned != 1234);
  search_set_evaluator(constant_score);
  EXPECT(alpha_beta_search(&game, 4, SCORE_MIN, SCORE_MAX, &best, 0) == 1234);
  struct hash_entry_t *saved = probe_hash(game.hash);
  EXPECT(saved && saved->value == tuned);
  lim.threads = 4;
  lim.max_depth = 3;
  clear_hash_table();
  EXPECT(think(&game, &best, &lim, &info) == -1234);
  EXPECT(probe_hash(game.hash) == NULL);

  /* A previous occurrence in a child is live. A third is a draw,
   * preferable to every other move with this synthetic evaluator. */
  struct move_t repeat = {53, 52};
  struct game_t child = game;
  game_apply_move(&child, &repeat);
  uint64_t history[] = {child.hash, child.hash};
  lim = (struct search_limits_t){.max_depth = 1, .threads = 1,
                                 .history = history, .history_len = 1};
  clear_hash_table();
  EXPECT(think(&game, &best, &lim, &info) == -1234);
  lim.history_len = 2;
  EXPECT(think(&game, &best, &lim, &info) == 0);
  EXPECT(best.src == repeat.src && best.dst == repeat.dst);
  search_set_evaluator(NULL);
  clear_hash_table();
  search_reset_heuristics();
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

static void test_equalizing_jump(void) {
  struct game_t g;
  setup_mate_in_one(&g);
  g.board.green = INITIAL_RED ^ MASK_AT(70) ^ MASK_AT(68);
  game_hash(&g);
  struct move_t red = {4, 3}, reply;
  game_apply_move(&g, &red);
  EXPECT(cc_finish_in_one(&g, &reply));
  EXPECT(reply.src == 68 && reply.dst == 70 && game_is_move_valid(&g, &reply));
  EXPECT(game_evaluate(&g) == 0 && classic_evaluate(&g) == 0);
  EXPECT(think(&g, NULL, NULL, NULL) == 0);

  /* A missing bridge turns the same relative positions into a Red win. */
  g.board.green = INITIAL_RED ^ MASK_AT(53) ^ MASK_AT(51);
  game_hash(&g);
  EXPECT(!cc_finish_in_one(&g, NULL));
  EXPECT(game_evaluate(&g) == -SCORE_WIN);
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

static uint128_t map_bits(uint128_t bits, int (*map)(int)) {
  uint128_t out = 0;
  for (int p = 0; p < 81; p++) {
    if ((bits >> p) & 1) {
      out |= MASK_AT(map(p));
    }
  }
  return out;
}

static int diag_sq(int p) {
  return (p % 9) * 9 + (p / 9);
}

static int rot_sq(int p) {
  return 80 - p;
}

static uint64_t splitmix(uint64_t *state) {
  uint64_t x = *state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  *state = x ? x : 0x9E3779B97F4A7C15ULL;
  return *state;
}

static void test_eval_features(void) {
  int seen[EVAL_PST_COUNT];
  memset(seen, 0, sizeof(seen));
  for (int p = 0; p < 81; p++) {
    int id = cc_sym_id(p);
    EXPECT(id >= 0 && id < EVAL_PST_COUNT);
    EXPECT(cc_sym_id(diag_sq(p)) == id);
    seen[id] = 1;
  }
  int unique = 0;
  for (int i = 0; i < EVAL_PST_COUNT; i++) {
    unique += seen[i];
  }
  EXPECT(unique == EVAL_PST_COUNT);
  EXPECT(cc_sym_id(-1) == -1);
  EXPECT(cc_sym_id(81) == -1);

  struct game_t game;
  init_game(&game);
  int green[EVAL_FEATURE_COUNT];
  int red[EVAL_FEATURE_COUNT];
  int green_prog = 0;
  int red_prog = 0;
  cc_eval_features(&game.board, PIECE_GREEN, green, &green_prog);
  cc_eval_features(&game.board, PIECE_RED, red, &red_prog);
  EXPECT(green_prog == 20);
  EXPECT(red_prog == 20);
  EXPECT(green[EVAL_FT_PROG] == 20);
  EXPECT(red[EVAL_FT_PROG] == 20);
  EXPECT(green[EVAL_FT_HOME] == 10);
  EXPECT(red[EVAL_FT_HOME] == 10);
  EXPECT(green[EVAL_FT_GOAL] == 0);
  EXPECT(red[EVAL_FT_GOAL] == 0);
  EXPECT(green[EVAL_FT_MOBILITY] > 0);
  EXPECT(green[EVAL_FT_MOBILITY] == red[EVAL_FT_MOBILITY]);
  EXPECT(green[EVAL_FT_LAG1] == red[EVAL_FT_LAG1]);
  EXPECT(green[EVAL_FT_LAG1] >= green[EVAL_FT_LAG2]);

  int diff[EVAL_FEATURE_COUNT];
  int phase = -1;
  cc_eval_diff(&game, diff, &phase);
  EXPECT(phase == 0);
  EXPECT(diff[EVAL_FT_TEMPO] == 1);
  for (int i = 0; i < EVAL_FT_TEMPO; i++) {
    EXPECT(diff[i] == 0);
  }

  uint64_t rng = 0x123456789ULL;
  for (int step = 0; step < 24 && !is_game_over(&game); step++) {
    if (step == 0 || step == 8 || step == 16) {
      struct game_t diagonal = game;
      diagonal.board.red = map_bits(game.board.red, diag_sq);
      diagonal.board.green = map_bits(game.board.green, diag_sq);
      game_hash(&diagonal);
      EXPECT(game_evaluate(&diagonal) == game_evaluate(&game));
      EXPECT(classic_evaluate(&diagonal) == classic_evaluate(&game));

      struct game_t rotated;
      memset(&rotated, 0, sizeof(rotated));
      rotated.board.red = map_bits(game.board.green, rot_sq);
      rotated.board.green = map_bits(game.board.red, rot_sq);
      rotated.turn = game.turn == PIECE_RED ? PIECE_GREEN : PIECE_RED;
      rotated.round = game.round;
      game_hash(&rotated);
      EXPECT(game_evaluate(&rotated) == game_evaluate(&game));
      EXPECT(classic_evaluate(&rotated) == classic_evaluate(&game));
    }

    int local_diff[EVAL_FEATURE_COUNT];
    int local_phase = 0;
    cc_eval_diff(&game, local_diff, &local_phase);
    local_diff[EVAL_FT_TEMPO] = 0;
    int linear = cc_eval_combine(local_diff, local_phase, EVAL_W_MG_INIT, EVAL_W_EG_INIT);
    int classic = classic_evaluate(&game);
    int classic_red = game.turn == PIECE_RED ? classic : -classic;
    EXPECT(linear == classic_red);
    EXPECT(classic == baseline_evaluate(&game));

    cc_eval_diff(&game, local_diff, &local_phase);
    int red_rel = cc_eval_combine(local_diff, local_phase, NULL, NULL);
    int stm = game.turn == PIECE_RED ? red_rel : -red_rel;
    if (stm > 20000) {
      stm = 20000;
    }
    if (stm < -20000) {
      stm = -20000;
    }
    int tuned_a = game_evaluate(&game);
    int classic_a = classic_evaluate(&game);
    EXPECT(tuned_a == stm);
    EXPECT(game_evaluate(&game) == tuned_a);
    EXPECT(classic_evaluate(&game) == classic_a);

    struct move_t buf[MAX_MOVES];
    uint128_t from = game.turn == PIECE_RED ? game.board.red : game.board.green;
    int n = gen_moves(&game.board, from, buf, MAX_MOVES);
    EXPECT(n > 0);
    if (n <= 0) {
      break;
    }
    game_apply_move(&game, &buf[splitmix(&rng) % (uint64_t)n]);
  }
}

/* Independent coordinate walk: gen_moves and game_is_move_valid share
 * their bitboard implementation and can otherwise agree on the same bug. */
static uint128_t reference_destinations(uint128_t occupied, int src) {
  static const int dr[6] = {1, 0, -1, 0, 1, -1};
  static const int dc[6] = {0, 1, 0, -1, -1, 1};
  int queue[81] = {src};
  int count = 1;
  uint128_t reached = MASK_AT(src);
  uint128_t steps = 0;
  occupied &= ~MASK_AT(src);
  for (int i = 0; i < count; i++) {
    for (int k = 0; k < 6; k++) {
      int r = queue[i] / 9 + dr[k], c = queue[i] % 9 + dc[k];
      if (r < 0 || r > 8 || c < 0 || c > 8) {
        continue;
      }
      if (!(occupied & MASK_AT(9 * r + c))) {
        if (i == 0) {
          steps |= MASK_AT(9 * r + c);
        }
        continue;
      }
      r += dr[k];
      c += dc[k];
      if (r < 0 || r > 8 || c < 0 || c > 8) {
        continue;
      }
      int to = 9 * r + c;
      if (!((occupied | reached) & MASK_AT(to))) {
        queue[count++] = to;
        reached |= MASK_AT(to);
      }
    }
  }
  return (steps | reached) & ~MASK_AT(src);
}

static void test_jump_cache(void) {
  /* 36 -> 38 -> 40 -> 42. The far bridge and landing are both beyond
   * the first hop. Change them without moving the source marble. */
  struct board_t b = {.red = MASK_AT(36), .green = MASK_AT(37) | MASK_AT(39)};
  const int toggle[] = {80, 41, 42, 42, 39, 39, 41, 80};
  struct move_t moves[MAX_MOVES];
  for (int i = 0; i <= 8; i++) {
    if (i) b.green ^= MASK_AT(toggle[i - 1]);
    int n = gen_moves(&b, b.red, moves, MAX_MOVES);
    uint128_t targets = 0;
    for (int j = 0; j < n; ++j) targets |= MASK_AT(moves[j].dst);
    EXPECT(targets == reference_destinations(b.red | b.green, 36));
    EXPECT(!!(targets & MASK_AT(42)) == (i == 2 || i == 4 || i == 6));
  }
}

static void test_fast_features(void) {
  uint64_t rng = 20261219;
  for (int trial = 0; trial < 2000; trial++) {
    struct game_t game = {.turn = trial % 2};
    for (int i = 0; i < 20; i++) {
      int p;
      do {
        p = (int)(splitmix(&rng) % 81);
      } while ((game.board.red | game.board.green) & MASK_AT(p));
      if (i < 10) {
        game.board.red |= MASK_AT(p);
      } else {
        game.board.green |= MASK_AT(p);
      }
    }
    game_hash(&game);
    for (int c = 0; c < 2; c++) {
      int f[EVAL_FEATURE_COUNT];
      cc_eval_features(&game.board, c, f, NULL);
      uint128_t mine = c == PIECE_RED ? game.board.red : game.board.green;
      struct move_t moves[MAX_MOVES];
      int n = gen_moves(&game.board, mine, moves, MAX_MOVES);
      int mobility = 0, advance = 0, trail = 0;
      uint128_t entries = 0;
      uint128_t generated[81] = {0};
      for (int j = 0; j < n; j++) {
        int from = moves[j].src, to = moves[j].dst;
        generated[from] |= MASK_AT(to);
        int delta = forward_distance(c, from, to);
        if (delta > 0) {
          mobility++;
          advance += delta;
          if (!cc_is_goal(c, from) && cc_is_goal(c, to)) {
            entries |= MASK_AT(to);
          }
          if (cc_dist_to_goal(c, from) == f[EVAL_FT_LAG1] && !cc_adjacent(from, to) &&
              delta > trail) {
            trail = delta;
          }
        }
      }
      for (int p = 0; p < 81; p++) {
        if (mine & MASK_AT(p)) {
          EXPECT(generated[p] == reference_destinations(game.board.red | game.board.green, p));
        }
      }
      EXPECT(f[EVAL_FT_MOBILITY] == mobility);
      EXPECT(f[EVAL_FT_ADVANCE] == advance);
      EXPECT(f[EVAL_FT_TRAIL_JUMP] == trail);
      EXPECT(f[EVAL_FT_ENTRIES] == popcount_u128(entries));
    }
    int diff[EVAL_FEATURE_COUNT], phase;
    cc_eval_diff(&game, diff, &phase);
    int full = cc_eval_combine(diff, phase, NULL, NULL);
    EXPECT(game_evaluate(&game) == (game.turn == PIECE_RED ? full : -full));
  }
}

static void check_solo_path(const int start[10], int distance) {
  struct game_t game;
  init_game(&game);
  struct move_t m;
  uint128_t red = 0;
  for (int i = 0; i < 10; i++) {
    red |= MASK_AT(start[i]);
  }
  for (int d = distance; d > 0; d--) {
    struct move_t green;
    EXPECT(cc_solo_distance(PIECE_RED, red, &m) == d);
    EXPECT(cc_solo_distance(PIECE_GREEN, map_bits(red, rot_sq), &green) == d);
    EXPECT(m.src == 80 - green.src && m.dst == 80 - green.dst);
    game.board = (struct board_t){.red = red};
    EXPECT(game_is_move_valid(&game, &m));
    if (!game_is_move_valid(&game, &m)) {
      return;
    }
    red ^= MASK_AT(m.src) ^ MASK_AT(m.dst);
  }
  EXPECT(red == INITIAL_GREEN);
  EXPECT(cc_solo_distance(PIECE_RED, red, &m) == 0 && m.src == -1);
}

static int green_solutions(uint128_t pieces, int left) {
  if (!left) return pieces == INITIAL_RED;
  struct board_t board = {.green = pieces};
  struct move_t moves[MAX_MOVES];
  int n = gen_moves(&board, pieces, moves, MAX_MOVES);
  int count = 0;
  for (int i = 0; i < n; ++i) {
    uint128_t next = pieces ^ MASK_AT(moves[i].src) ^ MASK_AT(moves[i].dst);
    if (cc_solo_distance(PIECE_GREEN, next, NULL) == left - 1)
      count += green_solutions(next, left - 1);
  }
  return count;
}

static void test_solo_puzzles(void) {
  int single = 0, paired = 0;
  for (uint32_t i = 0; i < 64; ++i) {
    uint32_t seed = i * 0x9e3779b9u;
    int depth = 4 + i % 3;
    uint128_t pieces = cc_solo_puzzle(seed, depth);
    EXPECT(popcount_u128(pieces) == 10);
    EXPECT(cc_solo_distance(PIECE_GREEN, pieces, NULL) == depth);
    EXPECT(cc_solo_puzzle(seed, depth) == pieces);
    int plans = green_solutions(pieces, depth);
    EXPECT(plans == 1 || plans == 2);
    single += plans == 1;
    paired += plans == 2;
  }
  EXPECT(single && paired);
  EXPECT(!cc_solo_puzzle(0, 0));
  EXPECT(!cc_solo_puzzle(0, SOLO_MAX_MOVES + 1));
}

static void test_solo_table(void) {
  struct game_t game;
  init_game(&game);
  struct move_t m;
  EXPECT(!cc_separated(&game.board));
  EXPECT(cc_solo_distance(PIECE_RED, INITIAL_RED, &m) == -1);
  EXPECT(m.src == -1 && m.dst == -1);
  EXPECT(cc_solo_distance(PIECE_GREEN, INITIAL_RED, NULL) == 0);
  check_solo_path((int[]){0, 1, 3, 10, 11, 13, 18, 21, 28, 36}, 5);
  /* Six marbles outside camp, each can enter in one move. */
  check_solo_path((int[]){0, 1, 4, 9, 10, 12, 20, 21, 28, 36}, 6);

  /* Same last marble, different hole. Green can finish next turn. */
  game.board.green = (INITIAL_RED ^ MASK_AT(77)) | MASK_AT(76);
  for (int hole = 10; hole <= 27; hole += 17) {
    game.board.red = (INITIAL_GREEN ^ MASK_AT(hole)) | MASK_AT(12);
    game_hash(&game);
    EXPECT(cc_separated(&game.board));
    EXPECT(cc_solo_distance(PIECE_RED, game.board.red, NULL) == (hole == 10 ? 1 : 2));
    int f[EVAL_FEATURE_COUNT];
    cc_eval_features(&game.board, PIECE_RED, f, NULL);
    EXPECT(f[EVAL_FT_ENTRIES] == (hole == 10));
    EXPECT(f[EVAL_FT_PARITY] == (hole == 27));
    EXPECT(f[EVAL_FT_DETOUR] == (hole == 10 ? 0 : 2));
    int leaf = alpha_beta_search(&game, 0, SCORE_MIN, SCORE_MAX, NULL, 0);
    EXPECT(abs(leaf) < SCORE_WIN - MAX_PLY);
    EXPECT(hole == 10 ? leaf > 0 : leaf < 0);
    struct search_limits_t lim = {.threads = 1, .max_depth = 2};
    int score = think(&game, &m, &lim, NULL);
    /* Red can only draw if Green finishes on the same round. */
    EXPECT(score == (hole == 10 ? 0 : -SCORE_WIN + 2));
    EXPECT(game_is_move_valid(&game, &m));
  }
  setup_mate_in_one(&game);
  EXPECT(!cc_separated(&game.board));
  EXPECT(alpha_beta_search(&game, 0, SCORE_MIN, SCORE_MAX, NULL, 0) == game_evaluate(&game));
}

static int side_score_gap(const struct game_t *game) {
  int red = 0;
  int green = 0;
  cc_eval_side_scores(game, &red, &green);
  int diff[EVAL_FEATURE_COUNT];
  int phase = 0;
  cc_eval_diff(game, diff, &phase);
  int combined = cc_eval_combine(diff, phase, NULL, NULL);
  return (red - green) - combined;
}

static void test_side_scores(void) {
  struct game_t game;
  init_game(&game);

  int red = 1;
  int green = 1;
  cc_eval_side_scores(NULL, &red, &green);
  EXPECT(red == 0);
  EXPECT(green == 0);
  cc_eval_side_scores(&game, NULL, NULL);
  cc_eval_side_scores(&game, &red, NULL);
  cc_eval_side_scores(&game, NULL, &green);

  cc_eval_side_scores(&game, &red, &green);
  int diff[EVAL_FEATURE_COUNT];
  int phase = -1;
  cc_eval_diff(&game, diff, &phase);
  int combined = cc_eval_combine(diff, phase, NULL, NULL);
  EXPECT(phase == 0);
  EXPECT(diff[EVAL_FT_TEMPO] == 1);
  /* Phase 0 divides an exact multiple, so the split matches the combine. */
  EXPECT(side_score_gap(&game) == 0);
  EXPECT(red - green == combined);
  EXPECT(red > green);

  int red_only = 0;
  cc_eval_side_scores(&game, &red_only, NULL);
  EXPECT(red_only == red);

  /* Tempo follows the side to move. The opening is symmetric, so handing
   * tempo to green swaps the two scores. */
  game.turn = PIECE_GREEN;
  int red_g = 0;
  int green_g = 0;
  cc_eval_side_scores(&game, &red_g, &green_g);
  EXPECT(red_g == green);
  EXPECT(green_g == red);
  EXPECT(side_score_gap(&game) == 0);
  int green_diff[EVAL_FEATURE_COUNT];
  int green_phase = -1;
  cc_eval_diff(&game, green_diff, &green_phase);
  EXPECT(green_diff[EVAL_FT_TEMPO] == -1);
  EXPECT(cc_eval_combine(green_diff, green_phase, NULL, NULL) == red_g - green_g);

  init_game(&game);
  uint64_t rng = 0x51DE5C07EULL;
  for (int step = 0; step < 16 && !is_game_over(&game); step++) {
    int gap = side_score_gap(&game);
    EXPECT(gap >= -1 && gap <= 1);
    struct move_t buf[MAX_MOVES];
    uint128_t from = game.turn == PIECE_RED ? game.board.red : game.board.green;
    int n = gen_moves(&game.board, from, buf, MAX_MOVES);
    EXPECT(n > 0);
    if (n <= 0) {
      break;
    }
    game_apply_move(&game, &buf[splitmix(&rng) % (uint64_t)n]);
  }
  EXPECT(side_score_gap(&game) >= -1 && side_score_gap(&game) <= 1);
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
  test_eval_isolation();
  test_prune_policy();
  test_endgame_win();
  test_equalizing_jump();
  test_tt_persists_across_moves();
  test_threads_one_deterministic();
  test_mate_thread_counts();
  test_tight_timeout();
  test_repeated_start_cancel();
  test_concurrent_searches();
  test_cancel_during_search();
  test_lockless_tt_hammer();
  test_parallel_node_gain();
  test_eval_features();
  test_jump_cache();
  test_fast_features();
  test_solo_table();
  test_solo_puzzles();
  test_side_scores();
  test_baseline_legal();
  if (failures == 0) {
    printf("ok\n");
    return 0;
  }
  printf("%d failure(s)\n", failures);
  return 1;
}
