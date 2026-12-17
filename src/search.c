#include "search.h"

#include <string.h>
#include <time.h>

#define TT_BITS 21
#define TT_SIZE (1 << TT_BITS)
#define TT_MASK (TT_SIZE - 1)
#define NULL_MOVE_R 3
#define REP_CAP (256 + MAX_PLY)
#define MATE_BOUND (SCORE_WIN - MAX_PLY * 4)

struct hash_entry_t _hash_table[TT_SIZE];
static uint8_t tt_generation = 0;
static struct move_t killers[MAX_PLY][2];
static int history_table[2][81][81];

struct sctx {
  struct move_t moves[MAX_PLY][MAX_MOVES];
  int rank[MAX_PLY][MAX_MOVES];
  uint64_t rep[REP_CAP];
  int rep_sp;
  int64_t deadline_ms;
  uint64_t nodes;
  uint64_t max_nodes;
  int seldepth;
  bool aborted;
  atomic_bool *cancel;
};

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int to_tt(int score, int ply) {
  /* Window sentinels are not mate scores. Adjusting them overflows int. */
  if (score >= MATE_BOUND && score < SCORE_MAX - MAX_PLY) {
    return score + ply;
  }
  if (score <= -MATE_BOUND && score > SCORE_MIN + MAX_PLY) {
    return score - ply;
  }
  return score;
}

static int from_tt(int score, int ply) {
  if (score >= MATE_BOUND && score < SCORE_MAX - MAX_PLY) {
    return score - ply;
  }
  if (score <= -MATE_BOUND && score > SCORE_MIN + MAX_PLY) {
    return score + ply;
  }
  return score;
}

static bool same_move(struct move_t a, struct move_t b) {
  return a.src == b.src && a.dst == b.dst;
}

static bool limits_hit(struct sctx *ctx) {
  if (ctx->aborted) {
    return true;
  }
  if (ctx->cancel != NULL && atomic_load_explicit(ctx->cancel, memory_order_relaxed)) {
    ctx->aborted = true;
    return true;
  }
  if (ctx->deadline_ms != 0 && now_ms() >= ctx->deadline_ms) {
    ctx->aborted = true;
    return true;
  }
  if (ctx->max_nodes != 0 && ctx->nodes >= ctx->max_nodes) {
    ctx->aborted = true;
    return true;
  }
  return false;
}

static bool begin_node(struct sctx *ctx) {
  ctx->nodes++;
  if (ctx->aborted) {
    return false;
  }
  if (ctx->max_nodes != 0 && ctx->nodes >= ctx->max_nodes) {
    ctx->aborted = true;
    return false;
  }
  if (ctx->cancel != NULL &&
      atomic_load_explicit(ctx->cancel, memory_order_relaxed)) {
    ctx->aborted = true;
    return false;
  }
  if ((ctx->nodes & 1023) == 0 && ctx->deadline_ms != 0 &&
      now_ms() >= ctx->deadline_ms) {
    ctx->aborted = true;
    return false;
  }
  return true;
}

static bool is_repetition(const struct sctx *ctx, uint64_t hash) {
  for (int i = ctx->rep_sp - 1; i >= 0; i--) {
    if (ctx->rep[i] == hash) {
      return true;
    }
  }
  return false;
}

static bool terminal_score(const struct game_t *game, int ply, int *out) {
  if (game->board.red == INITIAL_GREEN) {
    *out = game->turn == PIECE_RED ? (SCORE_WIN - ply) : (-SCORE_WIN + ply);
    return true;
  }
  if (game->board.green == INITIAL_RED) {
    *out = game->turn == PIECE_GREEN ? (SCORE_WIN - ply) : (-SCORE_WIN + ply);
    return true;
  }
  return false;
}

static int nearest_goal_dist(const struct game_t *game, enum color_t color) {
  uint128_t mine = color == PIECE_RED ? game->board.red : game->board.green;
  int best = 99;
  while (mine) {
    int p = 0;
    uint64_t lower = (uint64_t)mine;
    if (lower) {
      p = __builtin_ctzll(lower);
    } else {
      p = 64 + __builtin_ctzll((uint64_t)(mine >> 64));
    }
    mine ^= (uint128_t)1 << p;
    if (p >= 0 && p < 81) {
      int d = cc_dist_to_goal(color, p);
      if (d < best) {
        best = d;
      }
    }
  }
  return best;
}

static bool zugzwang_risk(const struct game_t *game) {
  enum color_t me = game->turn;
  enum color_t opp = me == PIECE_RED ? PIECE_GREEN : PIECE_RED;
  int own_goal = cc_goal_count(&game->board, me);
  int opp_goal = cc_goal_count(&game->board, opp);
  if (own_goal >= 5 || opp_goal >= 5) {
    return true;
  }
  int near = nearest_goal_dist(game, me);
  if (near <= 2 && own_goal >= 2) {
    return true;
  }
  return false;
}

bool search_prune_backward(enum color_t color, int src, int dst, bool special,
                           int own_in_goal) {
  if (special) {
    return false;
  }
  if (src < 0 || src >= 81 || dst < 0 || dst >= 81) {
    return true;
  }
  int fd = forward_distance(color, src, dst);
  if (fd >= -1) {
    return false;
  }
  /* Stepping into the camp, or backing into a hole from the doorway. */
  if (cc_is_goal(color, dst) || cc_dist_to_goal(color, src) <= 1) {
    return false;
  }
  /* Once most marbles are home, backward jumps are how the camp is filled. */
  if (own_in_goal >= 6 && !cc_adjacent(src, dst)) {
    return false;
  }
  return true;
}

static int move_rank(enum color_t color, struct move_t m, struct move_t tt,
                     struct move_t k0, struct move_t k1) {
  if (tt.src >= 0 && same_move(m, tt)) {
    return 10000000;
  }
  if (k0.src >= 0 && same_move(m, k0)) {
    return 8000000;
  }
  if (k1.src >= 0 && same_move(m, k1)) {
    return 7000000;
  }
  int hist = 0;
  if (m.src >= 0 && m.src < 81 && m.dst >= 0 && m.dst < 81) {
    hist = history_table[color][m.src][m.dst];
    if (hist > 1000000) {
      hist = 1000000;
    }
  }
  int score = hist;
  score += forward_distance(color, m.src, m.dst) * 64;
  if (!cc_adjacent(m.src, m.dst)) {
    score += 96;
  }
  if (cc_is_goal(color, m.dst) && !cc_is_goal(color, m.src)) {
    score += 400;
  }
  return score;
}

static void sort_moves(struct sctx *ctx, int ply, int n) {
  for (int i = 1; i < n; i++) {
    struct move_t key = ctx->moves[ply][i];
    int key_rank = ctx->rank[ply][i];
    int j = i - 1;
    while (j >= 0 && ctx->rank[ply][j] < key_rank) {
      ctx->moves[ply][j + 1] = ctx->moves[ply][j];
      ctx->rank[ply][j + 1] = ctx->rank[ply][j];
      j--;
    }
    ctx->moves[ply][j + 1] = key;
    ctx->rank[ply][j + 1] = key_rank;
  }
}

static void remember_history(enum color_t color, struct move_t m, int depth) {
  if (m.src < 0 || m.src >= 81 || m.dst < 0 || m.dst >= 81 || depth <= 0) {
    return;
  }
  int *slot = &history_table[color][m.src][m.dst];
  *slot += depth * depth;
  if (*slot > 1000000) {
    *slot = 1000000;
  }
}

static void remember_killer(int ply, struct move_t m) {
  if (ply < 0 || ply >= MAX_PLY || m.src < 0) {
    return;
  }
  if (same_move(killers[ply][0], m)) {
    return;
  }
  killers[ply][1] = killers[ply][0];
  killers[ply][0] = m;
}

static bool tt_move_from(const struct hash_entry_t *entry, struct game_t *game,
                         struct move_t *out) {
  if (entry == NULL || entry->best.src < 0 || entry->best.dst < 0) {
    return false;
  }
  struct move_t m = entry->best;
  if (!game_is_move_valid(game, &m)) {
    return false;
  }
  *out = m;
  return true;
}

void record_hash(uint64_t hash, int value, int depth, enum hash_flag_t flag,
                 int ply, const struct move_t *best) {
  if (value == SCORE_NAN || flag == HASH_EMPTY) {
    return;
  }
  struct hash_entry_t *entry = &_hash_table[hash & TT_MASK];
  bool empty = entry->flag == HASH_EMPTY;
  bool same = !empty && entry->key == hash;
  bool replace = empty || entry->generation != tt_generation || depth >= entry->depth ||
                 !same;
  if (!replace) {
    return;
  }
  struct move_t kept = {-1, -1};
  if (same) {
    kept = entry->best;
  }
  entry->key = hash;
  entry->value = to_tt(value, ply);
  entry->depth = depth;
  entry->flag = flag;
  entry->generation = tt_generation;
  if (best != NULL && best->src >= 0 && best->dst >= 0) {
    entry->best = *best;
  } else if (same && kept.src >= 0) {
    entry->best = kept;
  } else {
    entry->best = (struct move_t){-1, -1};
  }
}

struct hash_entry_t *probe_hash(uint64_t hash) {
  struct hash_entry_t *entry = &_hash_table[hash & TT_MASK];
  if (entry->flag == HASH_EMPTY || entry->key != hash) {
    return NULL;
  }
  return entry;
}

bool tt_is_cutoff(const struct hash_entry_t *entry, int depth, int alpha, int beta,
                  int ply, int *out_value) {
  if (entry == NULL || entry->depth < depth || entry->flag == HASH_EMPTY) {
    return false;
  }
  int value = from_tt(entry->value, ply);
  if (entry->flag == HASH_EXACT) {
    *out_value = value;
    return true;
  }
  if (entry->flag == HASH_ALPHA && value <= alpha) {
    *out_value = value;
    return true;
  }
  if (entry->flag == HASH_BETA && value >= beta) {
    *out_value = value;
    return true;
  }
  return false;
}

void clear_hash_table(void) {
  memset(_hash_table, 0, sizeof(_hash_table));
}

void tt_new_search(void) {
  tt_generation++;
  if (tt_generation == 0) {
    clear_hash_table();
    tt_generation = 1;
  }
}

void clear_killer_moves(void) {
  struct move_t none = {-1, -1};
  for (int i = 0; i < MAX_PLY; i++) {
    killers[i][0] = none;
    killers[i][1] = none;
  }
}

void search_reset_heuristics(void) {
  memset(history_table, 0, sizeof(history_table));
  clear_killer_moves();
}

static void history_decay(void) {
  for (int c = 0; c < 2; c++) {
    for (int s = 0; s < 81; s++) {
      for (int d = 0; d < 81; d++) {
        history_table[c][s][d] >>= 3;
      }
    }
  }
}

static int search_moves(struct sctx *ctx, struct game_t *game, int depth, int alpha,
                        int beta, int ply, bool pv, bool do_null, struct move_t *pv_move);

static int negamax(struct sctx *ctx, struct game_t *game, int depth, int alpha, int beta,
                   int ply, bool pv, bool do_null, struct move_t *pv_move) {
  if (pv_move != NULL) {
    *pv_move = (struct move_t){-1, -1};
  }
  if (!begin_node(ctx)) {
    return SCORE_NAN;
  }
  if (ply > ctx->seldepth) {
    ctx->seldepth = ply;
  }
  if (ply >= MAX_PLY - 1) {
    return game_evaluate(game);
  }
  if (is_repetition(ctx, game->hash)) {
    return 0;
  }
  int tscore = 0;
  if (terminal_score(game, ply, &tscore)) {
    return tscore;
  }

  struct hash_entry_t *entry = probe_hash(game->hash);
  struct move_t ttmove = {-1, -1};
  bool have_tt = tt_move_from(entry, game, &ttmove);
  int cutoff = 0;
  if (tt_is_cutoff(entry, depth, alpha, beta, ply, &cutoff)) {
    if (pv_move != NULL && have_tt) {
      *pv_move = ttmove;
    }
    return cutoff;
  }
  if (depth <= 0) {
    return game_evaluate(game);
  }

  bool pushed = false;
  if (ctx->rep_sp < REP_CAP) {
    ctx->rep[ctx->rep_sp++] = game->hash;
    pushed = true;
  }
  int score = search_moves(ctx, game, depth, alpha, beta, ply, pv, do_null, pv_move);
  if (pushed) {
    ctx->rep_sp--;
  }
  return score;
}

static int search_moves(struct sctx *ctx, struct game_t *game, int depth, int alpha,
                        int beta, int ply, bool pv, bool do_null, struct move_t *pv_move) {
  enum color_t color = game->turn;
  int own_goal = cc_goal_count(&game->board, color);
  bool risky = zugzwang_risk(game);

  int static_eval = 0;
  bool have_static = false;
  if (!pv && depth <= 5) {
    static_eval = game_evaluate(game);
    have_static = true;
  }
  if (have_static && !risky && depth >= 1 && depth <= 4 && static_eval < 90000 &&
      static_eval > -90000) {
    int margin = 180 * depth;
    if (static_eval - margin >= beta) {
      return beta;
    }
  }

  if (do_null && !pv && !risky && depth >= 4) {
    game_apply_null_move(game);
    int child = negamax(ctx, game, depth - 1 - NULL_MOVE_R, -beta, -beta + 1, ply + 1,
                        false, false, NULL);
    game_undo_null_move(game);
    if (child == SCORE_NAN || ctx->aborted) {
      return SCORE_NAN;
    }
    int nscore = -child;
    if (nscore >= beta) {
      if (depth <= 7 || own_goal >= 3) {
        /* Confirm the fail-high without another null move. Hide this node in
         * the repetition stack so the verification is not an instant draw. */
        int saved_sp = ctx->rep_sp;
        if (saved_sp > 0) {
          ctx->rep_sp--;
        }
        int verified = negamax(ctx, game, depth - 1 - NULL_MOVE_R, beta - 1, beta, ply,
                               false, false, NULL);
        ctx->rep_sp = saved_sp;
        if (verified == SCORE_NAN || ctx->aborted) {
          return SCORE_NAN;
        }
        if (verified >= beta) {
          return beta;
        }
      } else {
        return beta;
      }
    }
  }

  struct hash_entry_t *entry = probe_hash(game->hash);
  struct move_t ttmove = {-1, -1};
  bool have_tt = tt_move_from(entry, game, &ttmove);
  struct move_t k0 = (ply >= 0 && ply < MAX_PLY) ? killers[ply][0] : (struct move_t){-1, -1};
  struct move_t k1 = (ply >= 0 && ply < MAX_PLY) ? killers[ply][1] : (struct move_t){-1, -1};
  if (k0.src >= 0 && !game_is_move_valid(game, &k0)) {
    k0 = (struct move_t){-1, -1};
  }
  if (k1.src >= 0 && !game_is_move_valid(game, &k1)) {
    k1 = (struct move_t){-1, -1};
  }

  uint128_t from = color == PIECE_RED ? game->board.red : game->board.green;
  int n = gen_moves(&game->board, from, ctx->moves[ply], MAX_MOVES);
  for (int i = 0; i < n; i++) {
    ctx->rank[ply][i] = move_rank(color, ctx->moves[ply][i], ttmove, k0, k1);
  }
  sort_moves(ctx, ply, n);

  if (n == 0) {
    return -SCORE_WIN + ply;
  }

  int alpha_orig = alpha;
  struct move_t best = {-1, -1};
  bool any = false;
  bool skipped = false;

  for (int i = 0; i < n; i++) {
    if ((i & 3) == 0 && limits_hit(ctx)) {
      return SCORE_NAN;
    }
    struct move_t move = ctx->moves[ply][i];
    bool special = (have_tt && same_move(move, ttmove)) || same_move(move, k0) ||
                   same_move(move, k1);
    int fd = forward_distance(color, move.src, move.dst);
    if (search_prune_backward(color, move.src, move.dst, special, own_goal)) {
      skipped = true;
      continue;
    }
    if (!pv && have_static && depth <= 2 && i >= 2 && !special && static_eval < 90000 &&
        static_eval > -90000 && fd <= 1 && !cc_is_goal(color, move.dst)) {
      int margin = 160 * depth + 100;
      if (static_eval + margin <= alpha) {
        skipped = true;
        continue;
      }
    }

    int reduction = 0;
    if (!pv && i >= 3 && depth >= 3 && !special && fd < 2 &&
        !cc_is_goal(color, move.dst)) {
      reduction = 1;
      if (i >= 8 && depth >= 6) {
        reduction = 2;
      }
      if (fd <= -1) {
        reduction++;
      }
      if (reduction > depth - 2) {
        reduction = depth - 2;
      }
      if (reduction < 0) {
        reduction = 0;
      }
    }

    game_apply_move(game, &move);
    int child;
    if (pv && !any) {
      child = negamax(ctx, game, depth - 1, -beta, -alpha, ply + 1, true, true, NULL);
    } else {
      child = negamax(ctx, game, depth - 1 - reduction, -alpha - 1, -alpha, ply + 1, false,
                      true, NULL);
      if (child != SCORE_NAN && !ctx->aborted && reduction > 0 && -child > alpha) {
        child = negamax(ctx, game, depth - 1, -alpha - 1, -alpha, ply + 1, false, true, NULL);
      }
      if (child != SCORE_NAN && !ctx->aborted && pv && -child > alpha && -child < beta) {
        child = negamax(ctx, game, depth - 1, -beta, -alpha, ply + 1, true, true, NULL);
      }
    }
    game_undo_move(game, &move);
    if (child == SCORE_NAN || ctx->aborted) {
      return SCORE_NAN;
    }
    int score = -child;
    any = true;
    if (score > alpha) {
      alpha = score;
      best = move;
      if (pv_move != NULL) {
        *pv_move = move;
      }
      if (score >= beta) {
        remember_killer(ply, move);
        remember_history(color, move, depth);
        if (!ctx->aborted) {
          record_hash(game->hash, beta, depth, HASH_BETA, ply, &move);
        }
        return beta;
      }
    }
  }

  if (ctx->aborted) {
    return SCORE_NAN;
  }
  /* Skipped moves were not proved, so a fail-low / exact store would be a lie.
   * Beta cutoffs already stored the move that refuted the node. */
  if (!skipped) {
    struct move_t store = best;
    const struct move_t *store_ptr = best.src >= 0 ? &store : (have_tt ? &ttmove : NULL);
    enum hash_flag_t flag = (best.src >= 0 && alpha > alpha_orig) ? HASH_EXACT : HASH_ALPHA;
    record_hash(game->hash, alpha, depth, flag, ply, store_ptr);
  }
  return alpha;
}

enum root_status_t {
  ROOT_OK = 0,
  ROOT_PARTIAL = 1,
  ROOT_ABORT = 2,
};

static int root_search(struct sctx *ctx, struct game_t *game, int depth, int alpha, int beta,
                       struct move_t *best_move, int *status) {
  *status = ROOT_ABORT;
  if (!begin_node(ctx)) {
    return SCORE_NAN;
  }
  if (is_repetition(ctx, game->hash)) {
    *status = ROOT_OK;
    return 0;
  }
  int tscore = 0;
  if (terminal_score(game, 0, &tscore)) {
    *status = ROOT_OK;
    return tscore;
  }

  enum color_t color = game->turn;
  struct hash_entry_t *entry = probe_hash(game->hash);
  struct move_t ttmove = {-1, -1};
  tt_move_from(entry, game, &ttmove);
  struct move_t k0 = killers[0][0];
  struct move_t k1 = killers[0][1];
  if (k0.src >= 0 && !game_is_move_valid(game, &k0)) {
    k0 = (struct move_t){-1, -1};
  }
  if (k1.src >= 0 && !game_is_move_valid(game, &k1)) {
    k1 = (struct move_t){-1, -1};
  }

  uint128_t from = color == PIECE_RED ? game->board.red : game->board.green;
  int n = gen_moves(&game->board, from, ctx->moves[0], MAX_MOVES);
  if (n <= 0) {
    *best_move = (struct move_t){-1, -1};
    *status = ROOT_OK;
    return -SCORE_WIN;
  }
  for (int i = 0; i < n; i++) {
    ctx->rank[0][i] = move_rank(color, ctx->moves[0][i], ttmove, k0, k1);
  }
  sort_moves(ctx, 0, n);
  *best_move = ctx->moves[0][0];

  if (limits_hit(ctx)) {
    *status = ROOT_ABORT;
    return 0;
  }

  bool pushed = false;
  if (ctx->rep_sp < REP_CAP) {
    ctx->rep[ctx->rep_sp++] = game->hash;
    pushed = true;
  }

  int alpha_orig = alpha;
  int best_score = SCORE_MIN;
  struct move_t best = ctx->moves[0][0];
  int completed = 0;
  bool cut = false;

  for (int i = 0; i < n; i++) {
    if (limits_hit(ctx)) {
      break;
    }
    struct move_t move = ctx->moves[0][i];
    game_apply_move(game, &move);
    int child;
    if (i == 0) {
      child = negamax(ctx, game, depth - 1, -beta, -alpha, 1, true, true, NULL);
    } else {
      child = negamax(ctx, game, depth - 1, -alpha - 1, -alpha, 1, false, true, NULL);
      if (child != SCORE_NAN && !ctx->aborted && -child > alpha && -child < beta) {
        child = negamax(ctx, game, depth - 1, -beta, -alpha, 1, true, true, NULL);
      }
    }
    game_undo_move(game, &move);
    if (child == SCORE_NAN || ctx->aborted) {
      break;
    }
    int score = -child;
    completed++;
    if (score > best_score) {
      best_score = score;
      best = move;
      *best_move = move;
    }
    if (score > alpha) {
      alpha = score;
      if (score >= beta) {
        remember_killer(0, move);
        remember_history(color, move, depth);
        record_hash(game->hash, beta, depth, HASH_BETA, 0, &move);
        cut = true;
        break;
      }
    }
  }

  if (pushed) {
    ctx->rep_sp--;
  }

  if (completed == 0) {
    *status = ROOT_ABORT;
    return SCORE_NAN;
  }
  if (cut || completed == n) {
    if (!cut) {
      enum hash_flag_t flag =
          (best_score > alpha_orig) ? HASH_EXACT : HASH_ALPHA;
      int store_score = (flag == HASH_EXACT) ? best_score : alpha_orig;
      record_hash(game->hash, store_score, depth, flag, 0, &best);
    }
    *status = ROOT_OK;
    return cut ? beta : best_score;
  }
  *status = ROOT_PARTIAL;
  return best_score;
}

static void load_history(struct sctx *ctx, const struct search_limits_t *limits) {
  ctx->rep_sp = 0;
  if (limits == NULL || limits->history == NULL || limits->history_len <= 0) {
    return;
  }
  int n = limits->history_len;
  if (n > 256) {
    n = 256;
  }
  for (int i = 0; i < n; i++) {
    ctx->rep[ctx->rep_sp++] = limits->history[i];
  }
}

static void prepare_ctx(struct sctx *ctx, const struct search_limits_t *limits) {
  memset(ctx, 0, sizeof(*ctx));
  ctx->deadline_ms = 0;
  if (limits != NULL) {
    if (limits->time_ms < 0) {
      ctx->deadline_ms = 1;
    } else if (limits->time_ms > 0) {
      ctx->deadline_ms = now_ms() + limits->time_ms;
    }
    ctx->max_nodes = limits->max_nodes;
    ctx->cancel = limits->cancel;
    load_history(ctx, limits);
  }
  clear_killer_moves();
}

int think(struct game_t *game, struct move_t *best_move,
          const struct search_limits_t *limits, struct search_info_t *info) {
  struct sctx ctx;
  prepare_ctx(&ctx, limits);
  tt_new_search();
  history_decay();

  int max_depth = 16;
  if (limits != NULL && limits->max_depth > 0) {
    max_depth = limits->max_depth;
  }
  if (max_depth > MAX_PLY - 2) {
    max_depth = MAX_PLY - 2;
  }

  struct move_t committed = {-1, -1};
  bool have_commit = false;
  int committed_score = 0;
  int completed_depth = 0;
  bool timed_out = false;
  bool partial = false;
  int window = 50;
  int prev = 0;

  /* Legal fallback even if the first iteration never starts. */
  {
    struct move_t tmp[MAX_MOVES];
    uint128_t from = game->turn == PIECE_RED ? game->board.red : game->board.green;
    int n = gen_moves(&game->board, from, tmp, MAX_MOVES);
    if (n > 0) {
      committed = tmp[0];
      int best_fd = forward_distance(game->turn, tmp[0].src, tmp[0].dst);
      for (int i = 1; i < n; i++) {
        int fd = forward_distance(game->turn, tmp[i].src, tmp[i].dst);
        if (fd > best_fd) {
          best_fd = fd;
          committed = tmp[i];
        }
      }
      have_commit = game_is_move_valid(game, &committed);
    }
  }

  for (int depth = 1; depth <= max_depth; depth++) {
    if (limits_hit(&ctx)) {
      timed_out = true;
      break;
    }
    int alpha = SCORE_MIN;
    int beta = SCORE_MAX;
    if (depth >= 4) {
      alpha = prev - window;
      beta = prev + window;
      if (alpha < SCORE_MIN) {
        alpha = SCORE_MIN;
      }
      if (beta > SCORE_MAX) {
        beta = SCORE_MAX;
      }
    }
    int attempts = 0;
    while (attempts < 4) {
      attempts++;
      bool full = alpha <= SCORE_MIN + 1 && beta >= SCORE_MAX - 1;
      struct move_t iter = {-1, -1};
      int status = ROOT_ABORT;
      int score = root_search(&ctx, game, depth, alpha, beta, &iter, &status);
      bool legal = iter.src >= 0 && game_is_move_valid(game, &iter);

      if (status == ROOT_ABORT) {
        timed_out = true;
        goto finish;
      }
      if (status == ROOT_PARTIAL) {
        timed_out = true;
        partial = true;
        if (legal && full) {
          committed = iter;
          committed_score = score;
          have_commit = true;
        }
        goto finish;
      }

      if (!full && score <= alpha) {
        window *= 2;
        if (window > 4000 || attempts >= 3) {
          alpha = SCORE_MIN;
          beta = SCORE_MAX;
        } else {
          alpha = prev - window;
          if (alpha < SCORE_MIN) {
            alpha = SCORE_MIN;
          }
        }
        continue;
      }
      if (!full && score >= beta) {
        if (legal) {
          committed = iter;
          committed_score = score;
          have_commit = true;
          prev = score;
        }
        window *= 2;
        if (window > 4000 || attempts >= 3) {
          alpha = SCORE_MIN;
          beta = SCORE_MAX;
        } else {
          beta = prev + window;
          if (beta > SCORE_MAX) {
            beta = SCORE_MAX;
          }
        }
        continue;
      }

      if (legal) {
        committed = iter;
        committed_score = score;
        have_commit = true;
        prev = score;
      }
      completed_depth = depth;
      window = 50;
      if (score >= SCORE_WIN - MAX_PLY || score <= -(SCORE_WIN - MAX_PLY)) {
        goto finish;
      }
      break;
    }
  }

finish:
  if (best_move != NULL) {
    if (have_commit) {
      *best_move = committed;
    } else {
      *best_move = (struct move_t){-1, -1};
    }
  }
  if (info != NULL) {
    info->score = committed_score;
    info->depth = completed_depth;
    info->seldepth = ctx.seldepth;
    info->nodes = ctx.nodes;
    info->timed_out = timed_out || ctx.aborted;
    info->partial = partial;
  }
  return committed_score;
}

int alpha_beta_search(struct game_t *game, int depth, int alpha, int beta,
                      struct move_t *best_move, int time_ms) {
  if (best_move != NULL) {
    *best_move = (struct move_t){-1, -1};
  }
  struct sctx ctx;
  struct search_limits_t limits;
  memset(&limits, 0, sizeof(limits));
  limits.time_ms = time_ms;
  limits.max_depth = depth;
  prepare_ctx(&ctx, &limits);
  if (depth < 1) {
    return game_evaluate(game);
  }
  struct move_t pv = {-1, -1};
  int score = negamax(&ctx, game, depth, alpha, beta, 0, true, true, &pv);
  if (best_move != NULL && pv.src >= 0 && score != SCORE_NAN) {
    *best_move = pv;
  }
  return score;
}
