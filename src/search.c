#include "search.h"
#include "endgame.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

#define TT_BITS 21
#define TT_SIZE (1 << TT_BITS)
#define TT_MASK (TT_SIZE - 1)
#define NULL_MOVE_R 3
#define MATE_BOUND (SCORE_WIN - MAX_PLY * 4)
#define MAX_SEARCH_THREADS 64
#define NODE_BATCH 64

struct tt_slot {
  _Atomic uint64_t key;
  _Atomic uint64_t data;
};

static struct tt_slot tt_table[TT_SIZE];
static atomic_int tt_generation = 0;

struct sctx {
  struct move_t moves[MAX_PLY][MAX_MOVES];
  int rank[MAX_PLY][MAX_MOVES];
  uint64_t path[MAX_PLY];
  const uint64_t *history;
  int history_len;
  uint64_t possible_repeats[16];
  uint64_t tt_salt;
  bool use_endgame;
  int (*eval)(struct game_t *);
  int64_t deadline_ms;
  const _Atomic(int64_t) *live_deadline_ms;
  uint64_t nodes;
  uint64_t max_nodes;
  int seldepth;
  int halt_reason;
  bool aborted;
  atomic_bool *cancel;
  uint64_t tt_probes;
  uint64_t tt_hits;
  uint64_t tt_cutoffs;
};

struct smp_shared {
  atomic_bool stop;
  atomic_bool found_mate;
  atomic_int main_depth;
  atomic_int last_score;
  _Atomic uint64_t nodes;
  int64_t deadline_ms;
  uint64_t max_nodes;
  int max_depth;
  atomic_bool *external_cancel;
  struct game_t root;
  pthread_mutex_t mu;
  int best_depth;
  int best_score;
  int best_id;
  struct move_t best_move;
  bool have_best;
};

struct worker {
  struct sctx ctx;
  struct search_progress *progress;
  struct move_t (*killers)[2];
  int (*history)[81][81];
  struct smp_shared *shared;
  int id;
  int diversity;
  uint64_t pending;
};

struct id_result {
  struct move_t move;
  int score;
  int depth;
  int timed_out;
  int partial;
  int have;
};

struct helper_bundle {
  struct worker w;
  struct move_t killers[MAX_PLY][2];
  int history[2][81][81];
  struct game_t game;
  struct smp_shared *shared;
  int seldepth;
  pthread_t thread;
  int started;
};

static _Thread_local struct move_t tls_killers[MAX_PLY][2];
static _Thread_local int tls_history[2][81][81];
static _Thread_local int tls_ready;

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static _Thread_local int (*eval_fn)(struct game_t *) = NULL;

void search_set_evaluator(int (*fn)(struct game_t *)) {
  eval_fn = fn;
}

static int hardware_threads(void) {
#if defined(_WIN32)
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  int n = (int)info.dwNumberOfProcessors;
#else
  long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
  if (n < 1) {
    n = 1;
  }
  if (n > MAX_SEARCH_THREADS) {
    n = MAX_SEARCH_THREADS;
  }
  return (int)n;
}

int search_resolve_threads(int requested) {
  if (requested < 0 || requested == 1) {
    return 1;
  }
  if (requested == 0) {
    return hardware_threads();
  }
  if (requested > MAX_SEARCH_THREADS) {
    return MAX_SEARCH_THREADS;
  }
  return requested;
}

static void ensure_tls(void) {
  if (tls_ready) {
    return;
  }
  for (int i = 0; i < MAX_PLY; i++) {
    tls_killers[i][0] = (struct move_t){-1, -1};
    tls_killers[i][1] = (struct move_t){-1, -1};
  }
  tls_ready = 1;
}

static void bind_tls(struct worker *w) {
  ensure_tls();
  w->killers = tls_killers;
  w->history = tls_history;
}

static int to_tt(int score, int ply) {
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

static bool mate_score(int score) {
  return score >= MATE_BOUND || score <= -MATE_BOUND;
}

static uint16_t pack_move(struct move_t m) {
  if (m.src < 0 || m.dst < 0 || m.src >= 81 || m.dst >= 81) {
    return 0;
  }
  return (uint16_t)((m.src + 1) * 82 + (m.dst + 1));
}

static struct move_t unpack_move(uint16_t packed) {
  if (packed == 0) {
    return (struct move_t){-1, -1};
  }
  int dst = (int)(packed % 82) - 1;
  int src = (int)(packed / 82) - 1;
  if (src < 0 || dst < 0 || src >= 81 || dst >= 81) {
    return (struct move_t){-1, -1};
  }
  return (struct move_t){(int8_t)src, (int8_t)dst};
}

static uint64_t pack_data(int value, int depth, int flag, int generation, struct move_t best) {
  if (depth < 0) {
    depth = 0;
  }
  if (depth > 255) {
    depth = 255;
  }
  uint64_t data = (uint32_t)value;
  data |= ((uint64_t)(depth & 255)) << 32;
  data |= ((uint64_t)(flag & 7)) << 40;
  data |= ((uint64_t)(generation & 255)) << 43;
  data |= ((uint64_t)pack_move(best) & 0x1fffULL) << 51;
  return data;
}

static void unpack_data(uint64_t data, struct hash_entry_t *out) {
  out->value = (int)(int32_t)(uint32_t)data;
  out->depth = (int)((data >> 32) & 255);
  out->flag = (int)((data >> 40) & 7);
  out->generation = (int)((data >> 43) & 255);
  out->best = unpack_move((uint16_t)((data >> 51) & 0x1fffULL));
}

static int slot_load(struct tt_slot *slot, struct hash_entry_t *out) {
  uint64_t key1 = atomic_load_explicit(&slot->key, memory_order_acquire);
  if (key1 == 0) {
    return 0;
  }
  uint64_t data = atomic_load_explicit(&slot->data, memory_order_relaxed);
  uint64_t key2 = atomic_load_explicit(&slot->key, memory_order_relaxed);
  if (key1 != key2) {
    return 0;
  }
  unpack_data(data, out);
  if (out->flag == HASH_EMPTY) {
    return 0;
  }
  out->key = key1 ^ data;
  return 1;
}

static void slot_store(struct tt_slot *slot, uint64_t hash, uint64_t data) {
  atomic_store_explicit(&slot->key, 0, memory_order_relaxed);
  atomic_store_explicit(&slot->data, data, memory_order_relaxed);
  atomic_store_explicit(&slot->key, hash ^ data, memory_order_release);
}

static int current_generation(void) {
  return atomic_load_explicit(&tt_generation, memory_order_relaxed) & 255;
}

void record_hash(uint64_t hash, int value, int depth, enum hash_flag_t flag, int ply,
                 const struct move_t *best) {
  if (value == SCORE_NAN || flag == HASH_EMPTY) {
    return;
  }
  struct tt_slot *slot = &tt_table[hash & TT_MASK];
  struct hash_entry_t cur;
  int have = slot_load(slot, &cur);
  int generation = current_generation();
  bool same = have && cur.key == hash;
  bool replace = !have || cur.generation != generation || depth >= cur.depth || !same;
  if (!replace) {
    return;
  }
  struct hash_entry_t again;
  if (slot_load(slot, &again) && again.key == hash && again.generation == generation &&
      again.depth > depth && (!have || again.depth >= cur.depth)) {
    return;
  }
  struct move_t stored = {-1, -1};
  if (best != NULL && best->src >= 0 && best->dst >= 0) {
    stored = *best;
  } else if (same && cur.best.src >= 0) {
    stored = cur.best;
  }
  slot_store(slot, hash, pack_data(to_tt(value, ply), depth, flag, generation, stored));
}

static _Thread_local struct hash_entry_t probe_tls;

struct hash_entry_t *probe_hash(uint64_t hash) {
  struct tt_slot *slot = &tt_table[hash & TT_MASK];
  if (!slot_load(slot, &probe_tls) || probe_tls.key != hash) {
    return NULL;
  }
  return &probe_tls;
}

static bool tt_read(uint64_t hash, struct hash_entry_t *out) {
  struct tt_slot *slot = &tt_table[hash & TT_MASK];
  if (!slot_load(slot, out) || out->key != hash) {
    return false;
  }
  return true;
}

bool tt_is_cutoff(const struct hash_entry_t *entry, int depth, int alpha, int beta, int ply,
                  int *out_value) {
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
  memset((void *)tt_table, 0, sizeof(tt_table));
}

void tt_new_search(void) {
  /* Generation is a replacement hint. Wrapping skips the table clear so a
   * concurrent search cannot race with a bulk write. Entries stay readable. */
  int generation = atomic_fetch_add_explicit(&tt_generation, 1, memory_order_relaxed) + 1;
  if ((generation & 255) == 0) {
    atomic_store_explicit(&tt_generation, 1, memory_order_relaxed);
  }
}

void clear_killer_moves(void) {
  ensure_tls();
  for (int i = 0; i < MAX_PLY; i++) {
    tls_killers[i][0] = (struct move_t){-1, -1};
    tls_killers[i][1] = (struct move_t){-1, -1};
  }
}

void search_reset_heuristics(void) {
  ensure_tls();
  memset(tls_history, 0, sizeof(tls_history));
  clear_killer_moves();
}

static void history_decay(void) {
  ensure_tls();
  for (int color = 0; color < 2; color++) {
    for (int src = 0; src < 81; src++) {
      for (int dst = 0; dst < 81; dst++) {
        tls_history[color][src][dst] >>= 3;
      }
    }
  }
}

static void flush_nodes(struct worker *w) {
  if (w->shared == NULL || w->pending == 0) {
    return;
  }
  atomic_fetch_add_explicit(&w->shared->nodes, w->pending, memory_order_relaxed);
  w->pending = 0;
}

static bool out_of_time(const struct sctx *ctx) {
  int64_t deadline = ctx->deadline_ms;
  if (ctx->live_deadline_ms) {
    int64_t live = atomic_load_explicit(ctx->live_deadline_ms, memory_order_relaxed);
    if (!deadline || (live && live < deadline)) deadline = live;
  }
  return deadline != 0 && now_ms() >= deadline;
}

static bool begin_node(struct worker *w) {
  struct sctx *ctx = &w->ctx;
  ctx->nodes++;
  if (w->shared != NULL) {
    w->pending++;
    if (w->pending >= NODE_BATCH) {
      uint64_t add = w->pending;
      w->pending = 0;
      uint64_t total =
          atomic_fetch_add_explicit(&w->shared->nodes, add, memory_order_relaxed) + add;
      if (ctx->max_nodes != 0 && total >= ctx->max_nodes) {
        ctx->aborted = true;
        atomic_store_explicit(&w->shared->stop, true, memory_order_relaxed);
      }
    }
  }
  if (ctx->aborted) {
    return false;
  }
  if (w->shared != NULL &&
      atomic_load_explicit(&w->shared->found_mate, memory_order_relaxed)) {
    ctx->halt_reason = 2;
    return false;
  }
  if (w->shared != NULL && atomic_load_explicit(&w->shared->stop, memory_order_relaxed)) {
    ctx->aborted = true;
    return false;
  }
  if (w->shared == NULL && ctx->max_nodes != 0 && ctx->nodes >= ctx->max_nodes) {
    ctx->aborted = true;
    return false;
  }
  if (ctx->cancel != NULL && atomic_load_explicit(ctx->cancel, memory_order_relaxed)) {
    ctx->aborted = true;
    if (w->shared != NULL) {
      atomic_store_explicit(&w->shared->stop, true, memory_order_relaxed);
    }
    return false;
  }
  if ((ctx->nodes & 1023) == 0 && out_of_time(ctx)) {
    ctx->aborted = true;
    if (w->shared != NULL) {
      atomic_store_explicit(&w->shared->stop, true, memory_order_relaxed);
    }
    return false;
  }
  return true;
}

static bool limits_hit(struct worker *w) {
  struct sctx *ctx = &w->ctx;
  if (ctx->aborted) {
    return true;
  }
  if (w->shared != NULL && atomic_load_explicit(&w->shared->stop, memory_order_relaxed)) {
    ctx->aborted = true;
    return true;
  }
  if (ctx->cancel != NULL && atomic_load_explicit(ctx->cancel, memory_order_relaxed)) {
    ctx->aborted = true;
    if (w->shared != NULL) {
      atomic_store_explicit(&w->shared->stop, true, memory_order_relaxed);
    }
    return true;
  }
  if (out_of_time(ctx)) {
    ctx->aborted = true;
    if (w->shared != NULL) {
      atomic_store_explicit(&w->shared->stop, true, memory_order_relaxed);
    }
    return true;
  }
  if (ctx->max_nodes != 0) {
    uint64_t seen = ctx->nodes;
    if (w->shared != NULL) {
      flush_nodes(w);
      seen = atomic_load_explicit(&w->shared->nodes, memory_order_relaxed);
    }
    if (seen >= ctx->max_nodes) {
      ctx->aborted = true;
      if (w->shared != NULL) {
        atomic_store_explicit(&w->shared->stop, true, memory_order_relaxed);
      }
      return true;
    }
  }
  return false;
}

static bool is_repetition(const struct sctx *ctx, uint64_t hash, int ply) {
  /* Break cycles in a variation. A historical position seen only once is
   * still playable. Check the full hashes on every filter hit. */
  for (int i = ply - 2; i >= 0; i -= 2) {
    if (ctx->path[i] == hash) {
      return true;
    }
  }
  uint64_t bit = UINT64_C(1) << (hash & 63);
  return (ctx->possible_repeats[(hash >> 6) & 15] & bit) &&
         game_threefold(ctx->history, ctx->history_len, hash);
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
      int dist = cc_dist_to_goal(color, p);
      if (dist < best) {
        best = dist;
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
  int nearest = nearest_goal_dist(game, me);
  if (nearest <= 2 && own_goal >= 2) {
    return true;
  }
  return false;
}

bool search_prune_backward(enum color_t color, int src, int dst, bool special, int own_in_goal) {
  (void)special;
  (void)own_in_goal;
  if (src < 0 || src >= 81 || dst < 0 || dst >= 81) {
    return true;
  }
  /* Same cutoff as the original search. Keeping long backward jumps, even
   * near the camp, widened the tree and lost the extra ply to the baseline. */
  return forward_distance(color, src, dst) < -1;
}

static int move_rank(struct worker *w, enum color_t color, struct move_t m, struct move_t tt,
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
    hist = w->history[color][m.src][m.dst];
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

static void diversify_root(struct worker *w, int n) {
  if (w->diversity == 0 || n < 2) {
    return;
  }
  struct move_t *moves = w->ctx.moves[0];
  int *rank = w->ctx.rank[0];
  if (w->diversity == 1) {
    struct move_t tmp = moves[0];
    moves[0] = moves[1];
    moves[1] = tmp;
    int rank_tmp = rank[0];
    rank[0] = rank[1];
    rank[1] = rank_tmp;
    return;
  }
  if (w->diversity == 2) {
    int span = n < 4 ? n : 4;
    struct move_t tmp = moves[0];
    int rank_tmp = rank[0];
    memmove(moves, moves + 1, (size_t)(span - 1) * sizeof(struct move_t));
    memmove(rank, rank + 1, (size_t)(span - 1) * sizeof(int));
    moves[span - 1] = tmp;
    rank[span - 1] = rank_tmp;
    return;
  }
  int index = 1 + (w->id % (n - 1));
  struct move_t tmp = moves[0];
  moves[0] = moves[index];
  moves[index] = tmp;
  int rank_tmp = rank[0];
  rank[0] = rank[index];
  rank[index] = rank_tmp;
}

static void remember_history(struct worker *w, enum color_t color, struct move_t m, int depth) {
  if (m.src < 0 || m.src >= 81 || m.dst < 0 || m.dst >= 81 || depth <= 0) {
    return;
  }
  int *slot = &w->history[color][m.src][m.dst];
  *slot += depth * depth;
  if (*slot > 1000000) {
    *slot = 1000000;
  }
}

static void remember_killer(struct worker *w, int ply, struct move_t m) {
  if (ply < 0 || ply >= MAX_PLY || m.src < 0) {
    return;
  }
  if (same_move(w->killers[ply][0], m)) {
    return;
  }
  w->killers[ply][1] = w->killers[ply][0];
  w->killers[ply][0] = m;
}

static bool tt_move_from(const struct hash_entry_t *entry, struct game_t *game, struct move_t *out) {
  if (entry == NULL || entry->best.src < 0 || entry->best.dst < 0) {
    return false;
  }
  struct move_t move = entry->best;
  if (!game_is_move_valid(game, &move)) {
    return false;
  }
  *out = move;
  return true;
}

/* Solo distances are exact only without the opponent. Use them to
 * guide the horizon and ordering, never to declare a two-player win. */
static int evaluate_leaf(const struct sctx *ctx, struct game_t *game) {
  int score = ctx->eval(game);
  if (!ctx->use_endgame || !cc_separated(&game->board)) {
    return score;
  }
  int red = cc_solo_distance(PIECE_RED, game->board.red, NULL);
  int green = cc_solo_distance(PIECE_GREEN, game->board.green, NULL);
  if (red < 0 && green < 0) {
    return score;
  }
  int r = red < 0 ? SOLO_MAX_MOVES + 1 : red;
  int g = green < 0 ? SOLO_MAX_MOVES + 1 : green;
  int lead = game->turn == PIECE_RED ? g - r : r - g;
  return score + 64 * lead + (red >= 0 && green >= 0 ? 24 : 0);
}

static int search_moves(struct worker *w, struct game_t *game, int depth, int alpha, int beta,
                        int ply, bool pv, bool do_null, struct move_t *pv_move,
                        struct move_t ttmove);

static int negamax(struct worker *w, struct game_t *game, int depth, int alpha, int beta, int ply,
                   bool pv, bool do_null, struct move_t *pv_move) {
  struct sctx *ctx = &w->ctx;
  if (pv_move != NULL) {
    *pv_move = (struct move_t){-1, -1};
  }
  if (!begin_node(w)) {
    return SCORE_NAN;
  }
  if (ply > ctx->seldepth) {
    ctx->seldepth = ply;
  }
  int terminal = 0;
  if (game_terminal_score(game, ply, &terminal)) {
    return terminal;
  }
  if (is_repetition(ctx, game->hash, ply)) {
    return 0;
  }
  if (ply >= MAX_PLY - 1) {
    return evaluate_leaf(ctx, game);
  }

  struct hash_entry_t entry;
  bool have_entry = tt_read(game->hash ^ ctx->tt_salt, &entry);
  ctx->tt_probes++;
  if (have_entry) {
    ctx->tt_hits++;
  }
  int cutoff = 0;
  if (have_entry && tt_is_cutoff(&entry, depth, alpha, beta, ply, &cutoff)) {
    ctx->tt_cutoffs++;
    if (pv_move != NULL) {
      tt_move_from(&entry, game, pv_move);
    }
    return cutoff;
  }
  if (depth <= 0) {
    return evaluate_leaf(ctx, game);
  }

  ctx->path[ply] = game->hash;
  struct move_t ttmove = have_entry ? entry.best : (struct move_t){-1, -1};
  return search_moves(w, game, depth, alpha, beta, ply, pv, do_null, pv_move, ttmove);
}

static int search_moves(struct worker *w, struct game_t *game, int depth, int alpha, int beta,
                        int ply, bool pv, bool do_null, struct move_t *pv_move,
                        struct move_t ttmove) {
  struct sctx *ctx = &w->ctx;
  enum color_t color = game->turn;
  int own_goal = cc_goal_count(&game->board, color);
  if (do_null && !pv && depth >= 4 && !zugzwang_risk(game)) {
    game_apply_null_move(game);
    int child = negamax(w, game, depth - 1 - NULL_MOVE_R, -beta, -beta + 1, ply + 1, false, false,
                        NULL);
    game_undo_null_move(game);
    if (child == SCORE_NAN || ctx->aborted || ctx->halt_reason != 0) {
      return SCORE_NAN;
    }
    int nscore = -child;
    if (nscore >= beta) {
      return beta;
    }
  }

  bool have_tt = ttmove.src >= 0;
  struct move_t k0 = w->killers[ply][0];
  struct move_t k1 = w->killers[ply][1];
  struct move_t *moves = ctx->moves[ply];
  int n = 0;
  bool skipped = false;
  /* At these depths a child cannot update our own history scores. The
   * remaining order is the same even if we defer generating it. */
  bool try_hints = !pv && depth <= 2;
  if (try_hints) {
    struct move_t hints[] = {ttmove, k0, k1};
    for (int j = 0; j < 3; ++j) {
      struct move_t m = hints[j];
      if (m.src < 0 || (j > 0 && same_move(m, ttmove)) || (j == 2 && same_move(m, k0)))
        continue;
      if (!game_is_move_valid(game, &m)) continue;
      if (search_prune_backward(color, m.src, m.dst, true, own_goal)) {
        skipped = true;
        continue;
      }
      moves[n++] = m;
    }
  }

  int alpha_orig = alpha;
  struct move_t best = {-1, -1};
  bool any = false;
  bool generated = false;
  for (int i = 0; ; ++i) {
    if (i == n) {
      if (generated) break;
      generated = true;
      uint128_t from = color == PIECE_RED ? game->board.red : game->board.green;
      int legal = gen_moves(&game->board, from, moves, MAX_MOVES);
      if (!legal) return -SCORE_WIN + ply;
      n = 0;
      for (int j = 0; j < legal; ++j) {
        struct move_t m = moves[j];
        bool special = same_move(m, ttmove) || same_move(m, k0) || same_move(m, k1);
        if (try_hints && special) continue;
        if (search_prune_backward(color, m.src, m.dst, special, own_goal)) {
          skipped = true;
          continue;
        }
        moves[n] = m;
        ctx->rank[ply][n++] = move_rank(w, color, m, ttmove, k0, k1);
      }
      if (!n) break;
      sort_moves(ctx, ply, n);
      i = 0;
    }
    if ((i & 3) == 0 && (limits_hit(w) || ctx->halt_reason != 0)) {
      return SCORE_NAN;
    }
    struct move_t move = moves[i];

    /* Late-move reductions lost full games against the unreduced baseline:
     * a reduced tactical reply was treated as refuted. Keep every move at
     * full depth until a reduction is shown to win matches. */
    int reduction = 0;

    game_apply_move(game, &move);
    int child;
    if (pv && !any) {
      child = negamax(w, game, depth - 1, -beta, -alpha, ply + 1, true, true, NULL);
    } else {
      child = negamax(w, game, depth - 1 - reduction, -alpha - 1, -alpha, ply + 1, false, true, NULL);
      if (child != SCORE_NAN && !ctx->aborted && ctx->halt_reason == 0 && reduction > 0 &&
          -child > alpha) {
        child = negamax(w, game, depth - 1, -alpha - 1, -alpha, ply + 1, false, true, NULL);
      }
      if (child != SCORE_NAN && !ctx->aborted && ctx->halt_reason == 0 && pv && -child > alpha &&
          -child < beta) {
        child = negamax(w, game, depth - 1, -beta, -alpha, ply + 1, true, true, NULL);
      }
    }
    game_undo_move(game, &move);
    if (child == SCORE_NAN || ctx->aborted || ctx->halt_reason != 0) {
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
        remember_killer(w, ply, move);
        remember_history(w, color, move, depth);
        if (!ctx->aborted) {
          record_hash(game->hash ^ ctx->tt_salt, beta, depth, HASH_BETA, ply, &move);
        }
        return beta;
      }
    }
  }

  if (ctx->aborted || ctx->halt_reason != 0) {
    return SCORE_NAN;
  }
  if (!skipped) {
    struct move_t store = best;
    const struct move_t *store_ptr = best.src >= 0 ? &store : (have_tt ? &ttmove : NULL);
    enum hash_flag_t flag = (best.src >= 0 && alpha > alpha_orig) ? HASH_EXACT : HASH_ALPHA;
    record_hash(game->hash ^ ctx->tt_salt, alpha, depth, flag, ply, store_ptr);
  }
  return alpha;
}

enum root_status_t {
  ROOT_OK = 0,
  ROOT_PARTIAL = 1,
  ROOT_ABORT = 2,
};

static int root_search(struct worker *w, struct game_t *game, int depth, int alpha, int beta,
                       struct move_t *best_move, int *status) {
  struct sctx *ctx = &w->ctx;
  *status = ROOT_ABORT;
  if (!begin_node(w)) {
    return SCORE_NAN;
  }
  int terminal = 0;
  if (game_terminal_score(game, 0, &terminal)) {
    *status = ROOT_OK;
    return terminal;
  }

  enum color_t color = game->turn;
  struct hash_entry_t entry;
  bool have_entry = tt_read(game->hash ^ ctx->tt_salt, &entry);
  struct move_t ttmove = {-1, -1};
  if (have_entry) {
    tt_move_from(&entry, game, &ttmove);
  }
  if (ttmove.src < 0 && ctx->use_endgame && cc_separated(&game->board)) {
    uint128_t mine = color == PIECE_RED ? game->board.red : game->board.green;
    cc_solo_distance(color, mine, &ttmove);
  }
  struct move_t k0 = w->killers[0][0];
  struct move_t k1 = w->killers[0][1];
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
    ctx->rank[0][i] = move_rank(w, color, ctx->moves[0][i], ttmove, k0, k1);
  }
  sort_moves(ctx, 0, n);
  diversify_root(w, n);
  *best_move = ctx->moves[0][0];

  if (limits_hit(w)) {
    *status = ROOT_ABORT;
    return 0;
  }

  ctx->path[0] = game->hash;

  int alpha_orig = alpha;
  int best_score = SCORE_MIN;
  struct move_t best = ctx->moves[0][0];
  int completed = 0;
  bool cut = false;
  struct search_progress *progress = w->progress;
  if (progress && progress->completed) {
    /* Keep the exact order of the root that was interrupted. Only its
     * unfinished child needs retrying, with the transposition table warm. */
    memcpy(ctx->moves[0], progress->order, n * sizeof(struct move_t));
    completed = progress->completed;
    *best_move = best = progress->partial_best;
    alpha = best_score = progress->partial_score;
  }

  for (int i = completed; i < n; i++) {
    if (limits_hit(w) || ctx->halt_reason != 0) {
      break;
    }
    struct move_t move = ctx->moves[0][i];
    game_apply_move(game, &move);
    int child;
    if (i == 0) {
      child = negamax(w, game, depth - 1, -beta, -alpha, 1, true, true, NULL);
    } else {
      child = negamax(w, game, depth - 1, -alpha - 1, -alpha, 1, false, true, NULL);
      if (child != SCORE_NAN && !ctx->aborted && ctx->halt_reason == 0 && -child > alpha &&
          -child < beta) {
        child = negamax(w, game, depth - 1, -beta, -alpha, 1, true, true, NULL);
      }
    }
    game_undo_move(game, &move);
    if (child == SCORE_NAN || ctx->aborted || ctx->halt_reason != 0) {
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
        remember_killer(w, 0, move);
        remember_history(w, color, move, depth);
        record_hash(game->hash ^ ctx->tt_salt, beta, depth, HASH_BETA, 0, &move);
        cut = true;
        break;
      }
    }
  }

  if (completed == 0) {
    *status = ROOT_ABORT;
    return SCORE_NAN;
  }
  if (cut || completed == n) {
    if (progress) progress->completed = 0;
    if (!cut && !ctx->aborted && ctx->halt_reason == 0) {
      enum hash_flag_t flag = (best_score > alpha_orig) ? HASH_EXACT : HASH_ALPHA;
      int store_score = (flag == HASH_EXACT) ? best_score : alpha_orig;
      record_hash(game->hash ^ ctx->tt_salt, store_score, depth, flag, 0, &best);
    }
    *status = ROOT_OK;
    return cut ? beta : best_score;
  }
  if (ctx->halt_reason == 2 && !ctx->aborted) {
    *status = ROOT_ABORT;
    return SCORE_NAN;
  }
  if (progress) {
    memcpy(progress->order, ctx->moves[0], n * sizeof(struct move_t));
    progress->completed = completed;
    progress->partial_best = best;
    progress->partial_score = best_score;
  }
  *status = ROOT_PARTIAL;
  return best_score;
}

static void prepare_context(struct sctx *ctx, const struct search_limits_t *limits) {
  ctx->live_deadline_ms = limits ? limits->live_deadline_ms : NULL;
  ctx->eval = eval_fn ? eval_fn : game_evaluate;
  ctx->tt_salt = limits ? limits->tt_salt : 0;
  ctx->use_endgame = !limits || !limits->disable_endgame;
  if (!ctx->use_endgame) {
    ctx->tt_salt ^= UINT64_C(0x3c6ef372fe94f82b);
  }
  if (ctx->eval == classic_evaluate) {
    ctx->tt_salt ^= UINT64_C(0x243f6a8885a308d3);
  } else if (ctx->eval != game_evaluate) {
    ctx->tt_salt ^= (uint64_t)(uintptr_t)ctx->eval * UINT64_C(0x9e3779b97f4a7c15);
  }
  if (!limits || !limits->history || limits->history_len <= 0) {
    return;
  }
  ctx->history = limits->history;
  ctx->history_len = limits->history_len;
  uint64_t seen[16] = {0};
  for (int i = 0; i < ctx->history_len; i++) {
    uint64_t h = ctx->history[i];
    unsigned slot = (h >> 6) & 15;
    uint64_t bit = UINT64_C(1) << (h & 63);
    /* A second occurrence changes the set of draws reachable from a
     * cached ancestor. Isolate its scores as well as checking the leaf. */
    if ((seen[slot] & bit) && game_threefold(ctx->history, i + 1, h)) {
      ctx->possible_repeats[slot] |= bit;
      ctx->tt_salt += (h ^ UINT64_C(0x6a09e667f3bcc909)) * UINT64_C(0x9e3779b97f4a7c15);
    }
    seen[slot] |= bit;
  }
}

static void prepare_worker(struct worker *w, const struct search_limits_t *limits) {
  memset(w, 0, sizeof(*w));
  bind_tls(w);
  prepare_context(&w->ctx, limits);
  if (limits != NULL) {
    if (limits->time_ms < 0) {
      w->ctx.deadline_ms = 1;
    } else if (limits->time_ms > 0) {
      w->ctx.deadline_ms = now_ms() + limits->time_ms;
    }
    w->ctx.max_nodes = limits->max_nodes;
    w->ctx.cancel = limits->cancel;
  }
  if (!limits || !limits->progress || !limits->progress->depth) clear_killer_moves();
}

static bool most_forward(struct game_t *game, struct move_t *out) {
  struct move_t tmp[MAX_MOVES];
  uint128_t from = game->turn == PIECE_RED ? game->board.red : game->board.green;
  int n = gen_moves(&game->board, from, tmp, MAX_MOVES);
  if (n <= 0) {
    return false;
  }
  *out = tmp[0];
  int best_fd = forward_distance(game->turn, tmp[0].src, tmp[0].dst);
  for (int i = 1; i < n; i++) {
    int fd = forward_distance(game->turn, tmp[i].src, tmp[i].dst);
    if (fd > best_fd) {
      best_fd = fd;
      *out = tmp[i];
    }
  }
  return game_is_move_valid(game, out);
}

static void publish_result(struct worker *w, int depth, int score, struct move_t move) {
  /* Helpers fill the shared table. Only the main thread chooses a normal
   * move. A proven mate is an exception: the helper that finds it has to
   * publish before the other workers stop. */
  if (w->shared == NULL || move.src < 0 || !game_is_move_valid(&w->shared->root, &move)) {
    return;
  }
  if (w->id != 0 && !mate_score(score)) {
    return;
  }
  struct smp_shared *shared = w->shared;
  pthread_mutex_lock(&shared->mu);
  bool take = false;
  if (!shared->have_best) {
    take = true;
  } else if (mate_score(score) &&
             (!mate_score(shared->best_score) || score > shared->best_score)) {
    take = true;
  } else if (mate_score(shared->best_score) && !mate_score(score)) {
    take = false;
  } else if (depth > shared->best_depth) {
    take = true;
  } else if (depth == shared->best_depth && w->id <= shared->best_id) {
    take = true;
  }
  if (take) {
    shared->have_best = true;
    shared->best_depth = depth;
    shared->best_score = score;
    shared->best_id = w->id;
    shared->best_move = move;
  }
  pthread_mutex_unlock(&shared->mu);
}

static void note_completed_depth(struct smp_shared *shared, int depth) {
  int cur = atomic_load_explicit(&shared->main_depth, memory_order_relaxed);
  while (depth > cur) {
    if (atomic_compare_exchange_weak_explicit(&shared->main_depth, &cur, depth, memory_order_relaxed,
                                              memory_order_relaxed)) {
      break;
    }
  }
}

static void id_loop(struct worker *w, struct game_t *game, int max_depth, struct id_result *out) {
  memset(out, 0, sizeof(*out));
  out->move = (struct move_t){-1, -1};
  if (w->progress && w->progress->depth) {
    out->move = w->progress->best;
    out->score = w->progress->score;
    out->depth = w->progress->depth;
    out->have = 1;
  } else if (most_forward(game, &out->move)) {
    out->have = 1;
  }

  int window = 50;
  int prev = 0;
  int depth = out->depth + 1;
  while (depth <= max_depth) {
    if (w->shared != NULL &&
        atomic_load_explicit(&w->shared->found_mate, memory_order_relaxed)) {
      break;
    }
    if (limits_hit(w)) {
      out->timed_out = 1;
      break;
    }
    if (w->shared != NULL && w->id > 0) {
      /* Jump to the deepest finished iteration. Most helpers search the next
       * depth; every third helper is one ply further ahead. */
      int done = atomic_load_explicit(&w->shared->main_depth, memory_order_relaxed);
      int frontier = done + 1;
      if ((w->id % 3) == 0 && done + 2 <= max_depth) {
        frontier = done + 2;
      }
      if (frontier > max_depth) {
        break;
      }
      if (depth < frontier) {
        depth = frontier;
      }
    }

    /* Full-window iterations. A narrow aspiration window was spending the
     * time budget on re-searches, so the completed depth fell behind the
     * baseline and the match result went with it. */
    int alpha = SCORE_MIN;
    int beta = SCORE_MAX;
    (void)prev;
    (void)window;
    int attempts = 0;
    while (attempts < 4) {
      attempts++;
      bool full = alpha <= SCORE_MIN + 1 && beta >= SCORE_MAX - 1;
      struct move_t iter = {-1, -1};
      int status = ROOT_ABORT;
      int score = root_search(w, game, depth, alpha, beta, &iter, &status);
      bool legal = iter.src >= 0 && game_is_move_valid(game, &iter);

      if (status == ROOT_ABORT) {
        if (w->ctx.halt_reason == 2 && !w->ctx.aborted) {
          goto finish;
        }
        out->timed_out = 1;
        goto finish;
      }
      if (status == ROOT_PARTIAL) {
        /* An unfinished root keeps the last completed iteration. Taking the
         * best move seen so far replaces a finished search with a prefix of
         * the next one. */
        out->timed_out = 1;
        out->partial = 1;
        (void)legal;
        (void)full;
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
          out->move = iter;
          out->score = score;
          out->have = 1;
          prev = score;
          publish_result(w, depth, score, iter);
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
        out->move = iter;
        out->score = score;
        out->have = 1;
        prev = score;
        publish_result(w, depth, score, iter);
      }
      out->depth = depth;
      window = 50;
      if (w->shared != NULL && w->id == 0) {
        note_completed_depth(w->shared, depth);
        atomic_store_explicit(&w->shared->last_score, score, memory_order_relaxed);
      }
      if (score >= SCORE_WIN - MAX_PLY || score <= -(SCORE_WIN - MAX_PLY)) {
        if (w->shared != NULL) {
          atomic_store_explicit(&w->shared->found_mate, true, memory_order_relaxed);
        }
        goto finish;
      }
      break;
    }
    depth++;
  }

finish:
  flush_nodes(w);
}

static int clamp_depth(const struct search_limits_t *limits) {
  int max_depth = 16;
  if (limits != NULL && limits->max_depth > 0) {
    max_depth = limits->max_depth;
  }
  if (max_depth > MAX_PLY - 2) {
    max_depth = MAX_PLY - 2;
  }
  if (max_depth < 1) {
    max_depth = 1;
  }
  return max_depth;
}

static void fill_info(struct search_info_t *info, const struct id_result *result, int seldepth,
                      uint64_t nodes, int threads, uint64_t probes, uint64_t hits,
                      uint64_t cutoffs) {
  if (info == NULL) {
    return;
  }
  info->score = result->score;
  info->depth = result->depth;
  info->seldepth = seldepth;
  info->nodes = nodes;
  info->timed_out = result->timed_out;
  info->partial = result->partial;
  info->threads = threads;
  info->tt_probes = probes;
  info->tt_hits = hits;
  info->tt_cutoffs = cutoffs;
}

static int think_single(struct game_t *game, struct move_t *best_move,
                        const struct search_limits_t *limits, struct search_info_t *info) {
  struct worker worker;
  prepare_worker(&worker, limits);
  worker.progress = limits ? limits->progress : NULL;
  if (!worker.progress || !worker.progress->depth) {
    tt_new_search();
    history_decay();
  }
  struct id_result result;
  id_loop(&worker, game, clamp_depth(limits), &result);
  if (worker.progress) {
    worker.progress->depth = result.depth;
    worker.progress->score = result.score;
    worker.progress->best = result.move;
  }
  if (best_move != NULL) {
    if (result.have) {
      *best_move = result.move;
    } else {
      *best_move = (struct move_t){-1, -1};
    }
  }
  fill_info(info, &result, worker.ctx.seldepth, worker.ctx.nodes, 1, worker.ctx.tt_probes,
            worker.ctx.tt_hits, worker.ctx.tt_cutoffs);
  return result.score;
}

static void *helper_entry(void *arg) {
  struct helper_bundle *bundle = arg;
  struct id_result result;
  id_loop(&bundle->w, &bundle->game, bundle->shared->max_depth, &result);
  bundle->seldepth = bundle->w.ctx.seldepth;
  return NULL;
}

static int think_smp(struct game_t *game, struct move_t *best_move, const struct search_limits_t *limits,
                     struct search_info_t *info, int nthreads) {
  history_decay();
  tt_new_search();

  struct smp_shared shared;
  memset(&shared, 0, sizeof(shared));
  atomic_store_explicit(&shared.stop, false, memory_order_relaxed);
  atomic_store_explicit(&shared.found_mate, false, memory_order_relaxed);
  atomic_store_explicit(&shared.main_depth, 0, memory_order_relaxed);
  atomic_store_explicit(&shared.last_score, SCORE_NAN, memory_order_relaxed);
  atomic_store_explicit(&shared.nodes, 0, memory_order_relaxed);
  shared.root = *game;
  shared.max_depth = clamp_depth(limits);
  if (limits != NULL) {
    if (limits->time_ms < 0) {
      shared.deadline_ms = 1;
    } else if (limits->time_ms > 0) {
      shared.deadline_ms = now_ms() + limits->time_ms;
    }
    shared.max_nodes = limits->max_nodes;
    shared.external_cancel = limits->cancel;
  }
  if (pthread_mutex_init(&shared.mu, NULL) != 0) {
    return think_single(game, best_move, limits, info);
  }

  int helpers = nthreads - 1;
  struct helper_bundle *bundles = NULL;
  if (helpers > 0) {
    bundles = calloc((size_t)helpers, sizeof(*bundles));
    if (bundles == NULL) {
      helpers = 0;
    }
  }

  for (int i = 0; i < helpers; i++) {
    struct helper_bundle *bundle = &bundles[i];
    bundle->shared = &shared;
    bundle->game = *game;
    bundle->w.shared = &shared;
    bundle->w.id = i + 1;
    bundle->w.diversity = (bundle->w.id % 3) + 1;
    bundle->w.killers = bundle->killers;
    bundle->w.history = bundle->history;
    for (int ply = 0; ply < MAX_PLY; ply++) {
      bundle->killers[ply][0] = (struct move_t){-1, -1};
      bundle->killers[ply][1] = (struct move_t){-1, -1};
    }
    memcpy(bundle->history, tls_history, sizeof(bundle->history));
    bundle->w.ctx.deadline_ms = shared.deadline_ms;
    bundle->w.ctx.max_nodes = shared.max_nodes;
    bundle->w.ctx.cancel = shared.external_cancel;
    prepare_context(&bundle->w.ctx, limits);
    if (pthread_create(&bundle->thread, NULL, helper_entry, bundle) == 0) {
      bundle->started = 1;
    }
  }

  struct worker main_worker;
  prepare_worker(&main_worker, limits);
  main_worker.shared = &shared;
  main_worker.ctx.deadline_ms = shared.deadline_ms;
  main_worker.ctx.max_nodes = shared.max_nodes;
  main_worker.ctx.cancel = shared.external_cancel;
  struct game_t local = *game;
  struct id_result result;
  id_loop(&main_worker, &local, shared.max_depth, &result);

  int seldepth = main_worker.ctx.seldepth;
  uint64_t probes = main_worker.ctx.tt_probes;
  uint64_t hits = main_worker.ctx.tt_hits;
  uint64_t cutoffs = main_worker.ctx.tt_cutoffs;
  for (int i = 0; i < helpers; i++) {
    if (!bundles[i].started) {
      continue;
    }
    pthread_join(bundles[i].thread, NULL);
    if (bundles[i].seldepth > seldepth) {
      seldepth = bundles[i].seldepth;
    }
    probes += bundles[i].w.ctx.tt_probes;
    hits += bundles[i].w.ctx.tt_hits;
    cutoffs += bundles[i].w.ctx.tt_cutoffs;
  }
  flush_nodes(&main_worker);
  uint64_t nodes = atomic_load_explicit(&shared.nodes, memory_order_relaxed);

  struct move_t chosen = {-1, -1};
  int have = 0;
  pthread_mutex_lock(&shared.mu);
  if (shared.have_best && game_is_move_valid(game, &shared.best_move)) {
    chosen = shared.best_move;
    result.score = shared.best_score;
    result.depth = shared.best_depth;
    have = 1;
  }
  pthread_mutex_unlock(&shared.mu);
  if (!have) {
    struct move_t fallback;
    if (most_forward(game, &fallback)) {
      chosen = fallback;
      have = 1;
    } else {
      chosen = (struct move_t){-1, -1};
    }
    result.depth = 0;
  }
  if (best_move != NULL) {
    *best_move = have ? chosen : (struct move_t){-1, -1};
  }
  fill_info(info, &result, seldepth, nodes, nthreads, probes, hits, cutoffs);
  free(bundles);
  pthread_mutex_destroy(&shared.mu);
  return result.score;
}

int think(struct game_t *game, struct move_t *best_move, const struct search_limits_t *limits,
          struct search_info_t *info) {
  int terminal = 0;
  if (game_terminal_score(game, 0, &terminal) ||
      (limits && game_threefold(limits->history, limits->history_len, game->hash))) {
    if (best_move) {
      *best_move = (struct move_t){-1, -1};
    }
    if (info) {
      *info = (struct search_info_t){.score = terminal};
    }
    return terminal;
  }
  int requested = limits != NULL ? limits->threads : 0;
  int nthreads = search_resolve_threads(requested);
  if (nthreads <= 1) {
    return think_single(game, best_move, limits, info);
  }
  return think_smp(game, best_move, limits, info, nthreads);
}

int alpha_beta_search(struct game_t *game, int depth, int alpha, int beta, struct move_t *best_move,
                      int time_ms) {
  if (best_move != NULL) {
    *best_move = (struct move_t){-1, -1};
  }
  struct worker worker;
  struct search_limits_t limits;
  memset(&limits, 0, sizeof(limits));
  limits.time_ms = time_ms;
  limits.max_depth = depth;
  limits.threads = 1;
  prepare_worker(&worker, &limits);
  if (depth < 1) {
    int terminal;
    return game_terminal_score(game, 0, &terminal) ? terminal : evaluate_leaf(&worker.ctx, game);
  }
  struct move_t pv = {-1, -1};
  int score = negamax(&worker, game, depth, alpha, beta, 0, true, true, &pv);
  if (best_move != NULL && pv.src >= 0 && score != SCORE_NAN) {
    *best_move = pv;
  }
  return score;
}
