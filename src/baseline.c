#include "baseline.h"

#include <string.h>
#include <time.h>

#define BTT_BITS 18
#define BTT_SIZE (1 << BTT_BITS)
#define BTT_MASK (BTT_SIZE - 1)

struct bentry {
  uint64_t key;
  int value;
  int depth;
  int flag;
  int8_t src;
  int8_t dst;
};

static struct bentry btable[BTT_SIZE];

struct bctx {
  struct move_t killers[MAX_PLY][2];
  uint64_t nodes;
  uint64_t max_nodes;
  int64_t deadline_ms;
  bool aborted;
  atomic_bool *cancel;
};

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool bstop(struct bctx *ctx) {
  ctx->nodes++;
  if (ctx->aborted) {
    return true;
  }
  if (ctx->max_nodes != 0 && ctx->nodes >= ctx->max_nodes) {
    ctx->aborted = true;
    return true;
  }
  if (ctx->cancel != NULL &&
      atomic_load_explicit(ctx->cancel, memory_order_relaxed)) {
    ctx->aborted = true;
    return true;
  }
  if ((ctx->nodes & 1023) == 0 && ctx->deadline_ms != 0 &&
      now_ms() >= ctx->deadline_ms) {
    ctx->aborted = true;
    return true;
  }
  return false;
}

static bool bexpired(struct bctx *ctx) {
  if (ctx->aborted) {
    return true;
  }
  if (ctx->max_nodes != 0 && ctx->nodes >= ctx->max_nodes) {
    ctx->aborted = true;
    return true;
  }
  if (ctx->cancel != NULL &&
      atomic_load_explicit(ctx->cancel, memory_order_relaxed)) {
    ctx->aborted = true;
    return true;
  }
  if (ctx->deadline_ms != 0 && now_ms() >= ctx->deadline_ms) {
    ctx->aborted = true;
    return true;
  }
  return false;
}

void baseline_clear(void) {
  memset(btable, 0, sizeof(btable));
}

int baseline_evaluate(struct game_t *game) {
  if (game->board.red == INITIAL_GREEN) {
    return game->turn == PIECE_RED ? SCORE_WIN : -SCORE_WIN;
  }
  if (game->board.green == INITIAL_RED) {
    return game->turn == PIECE_GREEN ? SCORE_WIN : -SCORE_WIN;
  }

  struct move_t buf[MAX_MOVES];
  int red_moves = 0;
  int green_moves = 0;
  int nr = gen_moves(&game->board, game->board.red, buf, MAX_MOVES);
  for (int i = 0; i < nr; i++) {
    if (forward_distance(PIECE_RED, buf[i].src, buf[i].dst) > 0) {
      red_moves++;
    }
  }
  int ng = gen_moves(&game->board, game->board.green, buf, MAX_MOVES);
  for (int i = 0; i < ng; i++) {
    if (forward_distance(PIECE_GREEN, buf[i].src, buf[i].dst) > 0) {
      green_moves++;
    }
  }

  int red_score = 0;
  int green_score = 0;
  uint128_t red = game->board.red;
  uint128_t green = game->board.green;
  while (red) {
    int p = __builtin_ctzll((uint64_t)red ? (uint64_t)red
                                          : (uint64_t)(red >> 64)) +
            ((uint64_t)red ? 0 : 64);
    red ^= (uint128_t)1 << p;
    if (p >= 0 && p < 81) {
      red_score += cc_square_score(PIECE_RED, p);
    }
  }
  while (green) {
    int p = __builtin_ctzll((uint64_t)green ? (uint64_t)green
                                            : (uint64_t)(green >> 64)) +
            ((uint64_t)green ? 0 : 64);
    green ^= (uint128_t)1 << p;
    if (p >= 0 && p < 81) {
      green_score += cc_square_score(PIECE_GREEN, p);
    }
  }

  red_score = 3 * red_score + red_moves;
  green_score = 3 * green_score + green_moves;
  return game->turn == PIECE_RED ? red_score - green_score : green_score - red_score;
}

static void brecord(uint64_t key, int value, int depth, int flag, struct move_t best) {
  if (value == SCORE_NAN) {
    return;
  }
  struct bentry *e = &btable[key & BTT_MASK];
  bool same = e->flag != HASH_EMPTY && e->key == key;
  if (same && e->depth > depth) {
    return;
  }
  e->key = key;
  e->value = value;
  e->depth = depth;
  e->flag = flag;
  if (best.src >= 0) {
    e->src = best.src;
    e->dst = best.dst;
  } else if (!same) {
    e->src = -1;
    e->dst = -1;
  }
}

static int bsearch(struct bctx *ctx, struct game_t *game, int depth, int alpha, int beta,
                   int ply, struct move_t *pv) {
  if (pv != NULL) {
    *pv = (struct move_t){-1, -1};
  }
  if (bstop(ctx)) {
    return SCORE_NAN;
  }
  if (ply >= MAX_PLY - 1 || depth <= 0) {
    return baseline_evaluate(game);
  }
  if (is_game_over(game)) {
    if (game->board.red == INITIAL_GREEN) {
      return game->turn == PIECE_RED ? SCORE_WIN : -SCORE_WIN;
    }
    return game->turn == PIECE_GREEN ? SCORE_WIN : -SCORE_WIN;
  }

  struct bentry *e = &btable[game->hash & BTT_MASK];
  struct move_t hash_move = {-1, -1};
  if (e->flag != HASH_EMPTY && e->key == game->hash) {
    if (e->depth >= depth) {
      if (e->flag == HASH_EXACT ||
          (e->flag == HASH_ALPHA && e->value <= alpha) ||
          (e->flag == HASH_BETA && e->value >= beta)) {
        if (pv != NULL && e->src >= 0) {
          struct move_t m = {e->src, e->dst};
          if (game_is_move_valid(game, &m)) {
            *pv = m;
          }
        }
        return e->value;
      }
    }
    if ((e->flag == HASH_EXACT || e->flag == HASH_BETA) && e->src >= 0) {
      struct move_t m = {e->src, e->dst};
      if (game_is_move_valid(game, &m) &&
          forward_distance(game->turn, m.src, m.dst) >= -1) {
        hash_move = m;
      }
    }
  }

  /* Unconditional null-move, matching the original search. */
  if (depth - 1 - 3 >= 0) {
    game_apply_null_move(game);
    int child = bsearch(ctx, game, depth - 1 - 3, -beta, -beta + 1, ply + 1, NULL);
    game_undo_null_move(game);
    if (child == SCORE_NAN || ctx->aborted) {
      return SCORE_NAN;
    }
    if (-child >= beta) {
      return beta;
    }
  }

  struct move_t moves[MAX_MOVES];
  uint128_t from = game->turn == PIECE_RED ? game->board.red : game->board.green;
  int n = gen_moves(&game->board, from, moves, MAX_MOVES);
  for (int i = 1; i < n; i++) {
    struct move_t key = moves[i];
    int key_fd = forward_distance(game->turn, key.src, key.dst);
    int j = i - 1;
    while (j >= 0 &&
           forward_distance(game->turn, moves[j].src, moves[j].dst) < key_fd) {
      moves[j + 1] = moves[j];
      j--;
    }
    moves[j + 1] = key;
  }

  int order_n = 0;
  struct move_t ordered[MAX_MOVES + 2];
  if (hash_move.src >= 0) {
    ordered[order_n++] = hash_move;
  }
  if (ply < MAX_PLY) {
    for (int k = 0; k < 2; k++) {
      struct move_t km = ctx->killers[ply][k];
      if (km.src < 0 || !game_is_move_valid(game, &km)) {
        continue;
      }
      if (forward_distance(game->turn, km.src, km.dst) < -1) {
        continue;
      }
      if (hash_move.src >= 0 && km.src == hash_move.src && km.dst == hash_move.dst) {
        continue;
      }
      ordered[order_n++] = km;
    }
  }
  for (int i = 0; i < n && order_n < MAX_MOVES + 2; i++) {
    if (forward_distance(game->turn, moves[i].src, moves[i].dst) < -1) {
      continue;
    }
    bool dup = false;
    for (int j = 0; j < order_n; j++) {
      if (ordered[j].src == moves[i].src && ordered[j].dst == moves[i].dst) {
        dup = true;
        break;
      }
    }
    if (!dup) {
      ordered[order_n++] = moves[i];
    }
  }

  if (order_n == 0) {
    return alpha;
  }

  int flag = HASH_ALPHA;
  struct move_t best = {-1, -1};
  bool found_pv = false;
  for (int i = 0; i < order_n; i++) {
    if ((i & 3) == 0 && bexpired(ctx)) {
      return SCORE_NAN;
    }
    struct move_t move = ordered[i];
    game_apply_move(game, &move);
    int child;
    if (found_pv) {
      child = bsearch(ctx, game, depth - 1, -alpha - 1, -alpha, ply + 1, NULL);
      if (child != SCORE_NAN && !ctx->aborted && -child > alpha && -child < beta) {
        child = bsearch(ctx, game, depth - 1, -beta, -alpha, ply + 1, NULL);
      }
    } else {
      child = bsearch(ctx, game, depth - 1, -beta, -alpha, ply + 1, NULL);
    }
    game_undo_move(game, &move);
    if (child == SCORE_NAN || ctx->aborted) {
      return SCORE_NAN;
    }
    int score = -child;
    if (score >= beta) {
      if (ply < MAX_PLY) {
        ctx->killers[ply][1] = ctx->killers[ply][0];
        ctx->killers[ply][0] = move;
      }
      brecord(game->hash, beta, depth, HASH_BETA, move);
      return beta;
    }
    if (score > alpha) {
      alpha = score;
      best = move;
      flag = HASH_EXACT;
      found_pv = true;
      if (pv != NULL) {
        *pv = move;
      }
    }
  }

  if (ctx->aborted) {
    return SCORE_NAN;
  }
  brecord(game->hash, alpha, depth, flag, best);
  return alpha;
}

int baseline_think(struct game_t *game, struct move_t *best_move,
                   const struct search_limits_t *limits, struct search_info_t *info) {
  struct bctx ctx;
  memset(&ctx, 0, sizeof(ctx));
  for (int i = 0; i < MAX_PLY; i++) {
    ctx.killers[i][0] = (struct move_t){-1, -1};
    ctx.killers[i][1] = (struct move_t){-1, -1};
  }
  if (limits != NULL) {
    ctx.max_nodes = limits->max_nodes;
    ctx.cancel = limits->cancel;
    if (limits->time_ms < 0) {
      ctx.deadline_ms = 1;
    } else if (limits->time_ms > 0) {
      ctx.deadline_ms = now_ms() + limits->time_ms;
    }
  }

  /* Original GUI cleared the table once per move. */
  baseline_clear();

  struct move_t fallback = {-1, -1};
  struct move_t buf[MAX_MOVES];
  uint128_t from = game->turn == PIECE_RED ? game->board.red : game->board.green;
  int n = gen_moves(&game->board, from, buf, MAX_MOVES);
  if (n > 0) {
    fallback = buf[0];
    int best_fd = forward_distance(game->turn, buf[0].src, buf[0].dst);
    for (int i = 1; i < n; i++) {
      int fd = forward_distance(game->turn, buf[i].src, buf[i].dst);
      if (fd > best_fd) {
        best_fd = fd;
        fallback = buf[i];
      }
    }
  }

  int max_depth = 12;
  if (limits != NULL && limits->max_depth > 0) {
    max_depth = limits->max_depth;
  }
  if (max_depth > MAX_PLY - 2) {
    max_depth = MAX_PLY - 2;
  }

  struct move_t committed = fallback;
  int committed_score = 0;
  int completed_depth = 0;
  bool timed_out = false;
  bool partial = false;

  for (int depth = 1; depth <= max_depth; depth++) {
    if (bexpired(&ctx)) {
      timed_out = true;
      break;
    }
    for (int i = 0; i < MAX_PLY; i++) {
      ctx.killers[i][0] = (struct move_t){-1, -1};
      ctx.killers[i][1] = (struct move_t){-1, -1};
    }
    struct move_t iter = {-1, -1};
    int score = bsearch(&ctx, game, depth, SCORE_MIN, SCORE_MAX, 0, &iter);
    if (score == SCORE_NAN || ctx.aborted) {
      timed_out = true;
      if (iter.src >= 0 && game_is_move_valid(game, &iter)) {
        /* The move is only known when a child fully raised alpha. Keep the
         * last completed iteration unless this one already proved a move. */
        partial = true;
      }
      break;
    }
    if (iter.src >= 0 && game_is_move_valid(game, &iter)) {
      committed = iter;
      committed_score = score;
      completed_depth = depth;
    } else if (fallback.src >= 0 && completed_depth == 0) {
      committed = fallback;
    }
    if (score >= SCORE_WIN - 1 || score <= -SCORE_WIN + 1) {
      break;
    }
  }

  if (committed.src < 0) {
    committed = fallback;
  }
  if (best_move != NULL) {
    *best_move = committed;
  }
  if (info != NULL) {
    info->score = committed_score;
    info->depth = completed_depth;
    info->seldepth = completed_depth;
    info->nodes = ctx.nodes;
    info->timed_out = timed_out;
    info->partial = partial;
  }
  return committed_score;
}
