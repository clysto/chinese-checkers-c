#include "checkers.h"

#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "constants.h"
#include "endgame.h"

uint64_t _zobrist[81][3];
uint64_t _zobrist_color;

static inline int lsb_u128(uint128_t u) {
  if (u == 0) {
    return -1;
  }
  uint64_t lower = (uint64_t)u;
  uint64_t upper = (uint64_t)(u >> 64);
  if (lower) {
    return __builtin_ctzll(lower);
  }
  return 64 + __builtin_ctzll(upper);
}

static inline int popcount_u128(uint128_t u) {
  return __builtin_popcountll((uint64_t)u) +
         __builtin_popcountll((uint64_t)(u >> 64));
}

static inline int pop_lsb(uint128_t *u) {
  int i = lsb_u128(*u);
  if (i >= 0) {
    *u &= *u - 1;
  }
  return i;
}

const int BOARD_DISTANCES[81] = {
    0, 1, 2,  3,  4,  5,  6,  7,  8,   // 0
    1, 2, 3,  4,  5,  6,  7,  8,  9,   // 1
    2, 3, 4,  5,  6,  7,  8,  9,  10,  // 2
    3, 4, 5,  6,  7,  8,  9,  10, 11,  // 3
    4, 5, 6,  7,  8,  9,  10, 11, 12,  // 4
    5, 6, 7,  8,  9,  10, 11, 12, 13,  // 5
    6, 7, 8,  9,  10, 11, 12, 13, 14,  // 6
    7, 8, 9,  10, 11, 12, 13, 14, 15,  // 7
    8, 9, 10, 11, 12, 13, 14, 15, 16,  // 8
};

const int SCORE_TABLE[81] = {
    0,  2,  2,  6,  0,  0,  10, 10, 10,  // 0
    2,  12, 13, 16, 20, 21, 14, 11, 10,  // 1
    2,  13, 13, 21, 22, 24, 23, 20, 12,  // 2
    6,  16, 21, 23, 25, 26, 28, 27, 20,  // 3
    0,  20, 22, 25, 27, 29, 30, 32, 31,  // 4
    0,  21, 24, 26, 29, 31, 33, 34, 36,  // 5
    10, 14, 23, 28, 30, 33, 35, 36, 38,  // 6
    10, 11, 20, 27, 32, 34, 36, 38, 40,  // 7
    10, 10, 12, 20, 31, 36, 38, 40, 42,  // 8
};

static uint128_t forward_mask[2][81];
static uint128_t parity_mask[4];
static int goal_parity[2][4];
static int neigh[81][8];
static int neigh_n[81];
static int hex_dist[81][81];
static int dist_goal[2][81];
static int goal_depth_tbl[2][81];
static uint128_t goal_masks[2];
static int8_t goal_layers[2][4][4];
static int goal_layer_n[2][4];
static int8_t goal_order[2][10];
static atomic_int geometry_state = 0;

static void init_geometry_tables(void) {
  for (int s = 0; s < 81; s++) {
    parity_mask[2 * ((s / 9) & 1) + ((s % 9) & 1)] |= MASK_AT(s);
    for (int dst = 0; dst < 81; dst++) {
      for (int c = 0; c < 2; c++) {
        if (forward_distance(c, s, dst) > 0) {
          forward_mask[c][s] |= MASK_AT(dst);
        }
      }
    }
    uint128_t adj = ADJ_POSITIONS[s];
    neigh_n[s] = 0;
    while (adj && neigh_n[s] < 8) {
      int dst = pop_lsb(&adj);
      if (dst >= 0 && dst < 81) {
        neigh[s][neigh_n[s]++] = dst;
      }
    }
  }

  for (int s = 0; s < 81; s++) {
    int queue[81];
    int qh = 0;
    int qt = 0;
    for (int i = 0; i < 81; i++) {
      hex_dist[s][i] = 127;
    }
    hex_dist[s][s] = 0;
    queue[qt++] = s;
    while (qh < qt) {
      int u = queue[qh++];
      for (int k = 0; k < neigh_n[u]; k++) {
        int v = neigh[u][k];
        if (hex_dist[s][v] > hex_dist[s][u] + 1) {
          hex_dist[s][v] = hex_dist[s][u] + 1;
          queue[qt++] = v;
        }
      }
    }
  }

  goal_masks[PIECE_RED] = INITIAL_GREEN;
  goal_masks[PIECE_GREEN] = INITIAL_RED;

  static const int8_t green_order[10] = {80, 79, 71, 78, 70, 62, 77, 69, 61, 53};
  static const int8_t red_order[10] = {0, 1, 9, 2, 10, 18, 3, 11, 19, 27};
  for (int i = 0; i < 10; i++) {
    goal_order[PIECE_GREEN][i] = green_order[i];
    goal_order[PIECE_RED][i] = red_order[i];
  }

  for (int c = 0; c < 2; c++) {
    for (int d = 0; d < 4; d++) {
      goal_parity[c][d] = popcount_u128(goal_masks[c] & parity_mask[d]);
      goal_layer_n[c][d] = 0;
    }
    for (int p = 0; p < 81; p++) {
      goal_depth_tbl[c][p] = 0;
      int best = 127;
      for (int g = 0; g < 81; g++) {
        if (((goal_masks[c] >> g) & 1) && hex_dist[p][g] < best) {
          best = hex_dist[p][g];
        }
      }
      dist_goal[c][p] = best;
      if ((goal_masks[c] >> p) & 1) {
        int depth = (c == PIECE_GREEN) ? (BOARD_DISTANCES[p] - 12)
                                       : (4 - BOARD_DISTANCES[p]);
        if (depth < 1) {
          depth = 1;
        }
        if (depth > 4) {
          depth = 4;
        }
        goal_depth_tbl[c][p] = depth;
        int layer = depth - 1;
        if (goal_layer_n[c][layer] < 4) {
          goal_layers[c][layer][goal_layer_n[c][layer]++] = (int8_t)p;
        }
      }
    }
  }
}

static void init_geometry(void) {
  int state = atomic_load_explicit(&geometry_state, memory_order_acquire);
  if (state == 2) {
    return;
  }
  int expected = 0;
  if (atomic_compare_exchange_strong_explicit(&geometry_state, &expected, 1,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
    init_geometry_tables();
    atomic_store_explicit(&geometry_state, 2, memory_order_release);
    return;
  }
  while (atomic_load_explicit(&geometry_state, memory_order_acquire) != 2) {
    sched_yield();
  }
}

static uint64_t rand64(void) {
  return (uint64_t)rand() ^ ((uint64_t)rand() << 15) ^ ((uint64_t)rand() << 30) ^
         ((uint64_t)rand() << 45) ^ ((uint64_t)rand() << 60);
}

void init_zobrist(void) {
  static atomic_int ready = 0;
  int state = atomic_load_explicit(&ready, memory_order_acquire);
  if (state == 2) {
    return;
  }
  int expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&ready, &expected, 1,
                                               memory_order_acq_rel,
                                               memory_order_acquire)) {
    while (atomic_load_explicit(&ready, memory_order_acquire) != 2) {
      sched_yield();
    }
    return;
  }
  srand(0xC0FFEE);
  _zobrist_color = rand64();
  for (int i = 0; i < 81; i++) {
    _zobrist[i][0] = rand64();
    _zobrist[i][1] = rand64();
    _zobrist[i][2] = rand64();
  }
  init_geometry();
  cc_init_endgame();
  atomic_store_explicit(&ready, 2, memory_order_release);
}

uint64_t game_hash(struct game_t *game) {
  uint64_t hash = 0;
  uint128_t red = game->board.red;
  uint128_t green = game->board.green;
  while (red) {
    int p = pop_lsb(&red);
    if (p >= 0 && p < 81) {
      hash ^= _zobrist[p][0];
    }
  }
  while (green) {
    int p = pop_lsb(&green);
    if (p >= 0 && p < 81) {
      hash ^= _zobrist[p][1];
    }
  }
  if (game->turn == PIECE_GREEN) {
    hash ^= _zobrist_color;
  }
  game->hash = hash;
  return hash;
}

/* Align the six neighbors at bits 0, 1, 8, 10, 17 and 18 before packing
 * the index used by JUMP_POSITIONS. Mask first to exclude wraparound. */
static inline uint128_t step_jumps(uint128_t all, int p) {
  uint128_t adj = all & ADJ_POSITIONS[p];
  unsigned w = (unsigned)((adj << 9) >> p);
  unsigned index = (w & 3u) | ((w >> 6) & 4u) | ((w >> 7) & 8u) | ((w >> 13) & 48u);
  return JUMP_POSITIONS[p][index];
}

struct destination_cache {
  uint128_t relevant, occupied, targets;
};
static _Thread_local struct destination_cache last_destinations[81];

static inline uint128_t destinations(uint128_t all, int src) {
  struct destination_cache *cache = &last_destinations[src];
  if (cache->relevant && (all & cache->relevant) == cache->occupied) {
    return cache->targets;
  }

  /* A jump preserves both coordinate parities, so the source can never be
   * a bridge. Mark landings when queued and expand each only once. */
  uint128_t blocked = all | MASK_AT(src);
  uint128_t candidates = step_jumps(all, src);
  uint128_t relevant = ADJ_POSITIONS[src] | candidates | MASK_AT(src);
  uint128_t todo = candidates & ~blocked;
  uint128_t reached = todo;
  while (todo) {
    int p = pop_lsb(&todo);
    candidates = step_jumps(all, p);
    /* Include empty bridge squares and occupied landing squares too. A
     * change to either can open a route that was previously impossible. */
    relevant |= ADJ_POSITIONS[p] | candidates;
    uint128_t next = candidates & ~(blocked | reached);
    reached |= next;
    todo |= next;
  }
  uint128_t targets = reached | (ADJ_POSITIONS[src] & ~blocked);
  *cache = (struct destination_cache){relevant, all & relevant, targets};
  return targets;
}

bool cc_finish_in_one(const struct game_t *game, struct move_t *out) {
  uint128_t mine = game->turn == PIECE_RED ? game->board.red : game->board.green;
  uint128_t goal = game->turn == PIECE_RED ? INITIAL_GREEN : INITIAL_RED;
  uint128_t outside = mine & ~goal, hole = goal & ~mine;
  if (!outside || (outside & (outside - 1)) || !hole || (hole & (hole - 1))) return false;
  int src = lsb_u128(outside);
  if (!(destinations(game->board.red | game->board.green, src) & hole)) return false;
  if (out) *out = (struct move_t){src, lsb_u128(hole)};
  return true;
}

int gen_moves(const struct board_t *board, uint128_t from, struct move_t *moves,
              int max_moves) {
  int len = 0;
  uint128_t all = board->red | board->green;
  uint128_t pcs = from & BOARD_MASK;
  while (pcs && len < max_moves) {
    int src = pop_lsb(&pcs);
    if (src < 0 || src >= 81) {
      continue;
    }

    uint128_t to = destinations(all, src);
    while (to && len < max_moves) {
      int dst = pop_lsb(&to);
      if (dst < 0 || dst >= 81) {
        continue;
      }
      moves[len].src = (int8_t)src;
      moves[len].dst = (int8_t)dst;
      len++;
    }
  }
  return len;
}

bool game_is_move_valid(struct game_t *game, struct move_t *move) {
  if (move == NULL || move->src < 0 || move->src >= 81 || move->dst < 0 ||
      move->dst >= 81 || move->src == move->dst) {
    return false;
  }
  uint128_t all = game->board.red | game->board.green;
  if (((all >> move->dst) & 1) || !((all >> move->src) & 1)) {
    return false;
  }
  if (MASK_AT(move->src) &
      (game->turn == PIECE_RED ? game->board.green : game->board.red)) {
    return false;
  }
  if (ADJ_POSITIONS[move->src] & MASK_AT(move->dst)) {
    return true;
  }

  return (destinations(all, move->src) & MASK_AT(move->dst)) != 0;
}

void game_apply_move(struct game_t *game, struct move_t *move) {
  game->hash ^= _zobrist[move->src][game->turn];
  game->hash ^= _zobrist[move->dst][game->turn];
  game->hash ^= _zobrist_color;
  if (game->turn == PIECE_RED) {
    game->board.red &= ~MASK_AT(move->src);
    game->board.red |= MASK_AT(move->dst);
    game->turn = PIECE_GREEN;
  } else {
    game->board.green &= ~MASK_AT(move->src);
    game->board.green |= MASK_AT(move->dst);
    game->turn = PIECE_RED;
    game->round++;
  }
}

void game_undo_move(struct game_t *game, struct move_t *move) {
  if (game->turn == PIECE_GREEN) {
    game->board.red &= ~MASK_AT(move->dst);
    game->board.red |= MASK_AT(move->src);
    game->turn = PIECE_RED;
  } else {
    game->board.green &= ~MASK_AT(move->dst);
    game->board.green |= MASK_AT(move->src);
    game->turn = PIECE_GREEN;
    game->round--;
  }
  game->hash ^= _zobrist[move->src][game->turn];
  game->hash ^= _zobrist[move->dst][game->turn];
  game->hash ^= _zobrist_color;
}

void game_apply_null_move(struct game_t *game) {
  game->hash ^= _zobrist_color;
  game->turn = game->turn == PIECE_RED ? PIECE_GREEN : PIECE_RED;
  if (game->turn == PIECE_RED) {
    game->round++;
  }
}

void game_undo_null_move(struct game_t *game) {
  game->turn = game->turn == PIECE_RED ? PIECE_GREEN : PIECE_RED;
  if (game->turn == PIECE_GREEN) {
    game->round--;
  }
  game->hash ^= _zobrist_color;
}

void init_game(struct game_t *game) {
  game->board.red = INITIAL_RED;
  game->board.green = INITIAL_GREEN;
  game->turn = PIECE_RED;
  game->round = 1;
  game_hash(game);
}

void draw_board(struct board_t *board) {
  int p = 0;
  for (int i = 0; i < 9; i++) {
    for (int j = 0; j < 8 - i; j++) {
      printf("  ");
    }
    p = 9 * i;
    for (int j = 0; j < i + 1; j++) {
      if ((board->red >> p) & 1) {
        printf("\033[91m%02d\033[0m  ", p);
      } else if ((board->green >> p) & 1) {
        printf("\033[92m%02d\033[0m  ", p);
      } else {
        printf("\033[90m%02d\033[0m  ", p);
      }
      p -= 8;
    }
    printf("\n");
  }
  for (int i = 0; i < 8; i++) {
    for (int j = 0; j < i + 1; j++) {
      printf("  ");
    }
    p = 73 + i;
    for (int j = 0; j < 8 - i; j++) {
      if ((board->red >> p) & 1) {
        printf("\033[91m%02d\033[0m  ", p);
      } else if ((board->green >> p) & 1) {
        printf("\033[92m%02d\033[0m  ", p);
      } else {
        printf("\033[90m%02d\033[0m  ", p);
      }
      p -= 8;
    }
    printf("\n");
  }
}

const int EVAL_W_MG[EVAL_FEATURE_COUNT] = {EVAL_W_MG_LIST};
const int EVAL_W_EG[EVAL_FEATURE_COUNT] = {EVAL_W_EG_LIST};
const int EVAL_W_MG_INIT[EVAL_FEATURE_COUNT] = {EVAL_W_MG_INIT_LIST};
const int EVAL_W_EG_INIT[EVAL_FEATURE_COUNT] = {EVAL_W_EG_INIT_LIST};

/* Tapered eval. Piece-square weights stay on the classic 3 * SCORE_TABLE
 * prior: letting Texel move all 90 of them lowered held-out loss and then
 * lost full games. The tuned scalars include mobility, lag, parity,
 * camp access and the detour to fill the remaining goal squares.
 * Phase is total steps traveled, 0 at the
 * start and EVAL_PHASE_MAX once both sides are deep in the ending.
 * (r, c) and (c, r) share one piece-square id, enumerated with r <= c. */
static const int8_t SYM_ID[81] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  1,  9,  10, 11, 12, 13, 14, 15, 16, 2,  10, 17,
    18, 19, 20, 21, 22, 23, 3,  11, 18, 24, 25, 26, 27, 28, 29, 4,  12, 19, 25, 30, 31,
    32, 33, 34, 5,  13, 20, 26, 31, 35, 36, 37, 38, 6,  14, 21, 27, 32, 36, 39, 40, 41,
    7,  15, 22, 28, 33, 37, 40, 42, 43, 8,  16, 23, 29, 34, 38, 41, 43, 44,
};

int cc_sym_id(int square) {
  if (square < 0 || square >= 81) {
    return -1;
  }
  return SYM_ID[square];
}

/* Minimum total hex distance to distinct unfilled holes, minus the
 * assignment-independent forward distance already scored by PROG.
 * This measures sideways detours without a large step at four holes. */
static int camp_detour(uint128_t outside, uint128_t holes, enum color_t color) {
  int n = popcount_u128(holes);
  if (!n || n > 4 || n != popcount_u128(outside)) {
    return 0;
  }
  int src[4], dst[4], cost[16] = {0};
  for (int i = 0; i < n; i++) {
    src[i] = pop_lsb(&outside);
    dst[i] = pop_lsb(&holes);
  }
  for (unsigned mask = 1; mask < (1u << n); mask++) {
    int from = src[__builtin_popcount(mask) - 1];
    cost[mask] = INT_MAX;
    for (unsigned bits = mask; bits; bits &= bits - 1) {
      int j = __builtin_ctz(bits);
      int d = hex_dist[from][dst[j]] - forward_distance(color, from, dst[j]);
      int candidate = cost[mask ^ (1u << j)] + d;
      if (candidate < cost[mask]) {
        cost[mask] = candidate;
      }
    }
  }
  return cost[(1u << n) - 1];
}

/* Adjacent leaves often share one side completely and differ by one
 * marble on the other. Updating the XOR also works across undo, null
 * moves, unrelated positions and evaluation-cache hits. */
struct piece_terms {
  uint128_t pieces;
  int mg, eg, progress, connections;
};
static _Thread_local struct piece_terms last_terms[2];

static const struct piece_terms *update_terms(enum color_t color, uint128_t mine) {
  struct piece_terms *t = &last_terms[color];
  uint128_t changed = t->pieces ^ (mine & BOARD_MASK);
  while (changed) {
    int p = pop_lsb(&changed);
    int sign = (mine & MASK_AT(p)) ? 1 : -1;
    int oriented = color == PIECE_RED ? 80 - p : p;
    int id = SYM_ID[oriented];
    t->mg += sign * EVAL_W_MG[id];
    t->eg += sign * EVAL_W_EG[id];
    t->progress += sign * BOARD_DISTANCES[oriented];
    /* Change one endpoint at a time so each edge is counted once. */
    t->connections += sign * popcount_u128(ADJ_POSITIONS[p] & t->pieces);
    t->pieces ^= MASK_AT(p);
  }
  return t;
}

/* Tuning always requests the full vector. Search can skip zero-weight
 * features, including ADVANCE, without changing the public feature API. */
static inline bool need_feature(bool full, int id) {
  return full || EVAL_W_MG[id] != 0 || EVAL_W_EG[id] != 0;
}

static inline void eval_features(const struct board_t *board, enum color_t color,
                                 int feat[EVAL_FEATURE_COUNT], int *progress,
                                 const struct piece_terms *terms) {
  bool full = terms == NULL;
  init_geometry();
  for (int i = full ? 0 : EVAL_PST_COUNT; i < EVAL_FEATURE_COUNT; i++) {
    feat[i] = 0;
  }
  uint128_t mine = color == PIECE_RED ? board->red : board->green;
  uint128_t home = color == PIECE_RED ? INITIAL_RED : INITIAL_GREEN;
  uint128_t goal = goal_masks[color];
  int prog = full ? 0 : terms->progress;
  int lag1 = -1;
  int lag2 = -1;
  int conn = 0;
  uint128_t all = board->red | board->green;
  uint128_t entries = 0;
  int trail_jump = 0;
  int stranded = 0;
  bool need_advance = need_feature(full, EVAL_FT_ADVANCE);
  bool need_trail = need_feature(full, EVAL_FT_TRAIL_JUMP);
  uint128_t pcs = mine;
  while (pcs) {
    int p = pop_lsb(&pcs);
    if (p < 0 || p >= 81) {
      continue;
    }
    if (full) {
      int oriented = color == PIECE_RED ? 80 - p : p;
      feat[SYM_ID[oriented]]++;
      prog += BOARD_DISTANCES[oriented];
      conn += popcount_u128(ADJ_POSITIONS[p] & mine);
    }
    int dist = dist_goal[color][p];
    uint128_t forward = destinations(all, p) & forward_mask[color][p];
    feat[EVAL_FT_MOBILITY] += popcount_u128(forward);
    if (dist > 0) {
      entries |= forward & goal;
    }
    uint128_t jumps = forward & ~ADJ_POSITIONS[p];
    if (dist >= 2 && !jumps) {
      stranded++;
    }
    if (dist > lag1) {
      trail_jump = 0;
    }
    bool trailing = need_trail && dist >= lag1 && dist > 0;
    if (need_advance) {
      feat[EVAL_FT_ADVANCE] += popcount_u128(forward & ADJ_POSITIONS[p]);
    }
    if (need_advance || trailing) {
      while (jumps) {
        int delta = forward_distance(color, p, pop_lsb(&jumps));
        if (need_advance) {
          feat[EVAL_FT_ADVANCE] += delta;
        }
        if (trailing && delta > trail_jump) {
          trail_jump = delta;
        }
      }
    }
    if (dist > lag1) {
      lag2 = lag1;
      lag1 = dist;
    } else if (dist > lag2) {
      lag2 = dist;
    }
  }
  if (lag1 < 0) {
    lag1 = 0;
  }
  if (lag2 < 0) {
    lag2 = lag1;
  }
  feat[EVAL_FT_LAG1] = lag1;
  feat[EVAL_FT_LAG2] = lag2;
  feat[EVAL_FT_GOAL] = popcount_u128(mine & goal);
  feat[EVAL_FT_HOME] = popcount_u128(mine & home);
  feat[EVAL_FT_CONN] = full ? conn >> 1 : terms->connections;
  feat[EVAL_FT_PROG] = prog;

  /* A jump never changes parity class. Every surplus marble requires
   * at least one ordinary step before all four counts can match. */
  if (need_feature(full, EVAL_FT_PARITY)) {
    for (int i = 0; i < 4; i++) {
      int excess = popcount_u128(mine & parity_mask[i]) - goal_parity[color][i];
      if (excess > 0) {
        feat[EVAL_FT_PARITY] += excess;
      }
    }
  }
  if (need_feature(full, EVAL_FT_DETOUR)) {
    feat[EVAL_FT_DETOUR] = camp_detour(mine & ~goal, goal & ~mine, color);
  }
  feat[EVAL_FT_ENTRIES] = popcount_u128(entries);
  feat[EVAL_FT_TRAIL_JUMP] = trail_jump;
  feat[EVAL_FT_STRANDED] = stranded;
  if (progress != NULL) {
    *progress = prog;
  }
}

void cc_eval_features(const struct board_t *board, enum color_t color,
                      int feat[EVAL_FEATURE_COUNT], int *progress) {
  eval_features(board, color, feat, progress, NULL);
}

static int tapered_phase(int red_prog, int green_prog) {
  int ph = red_prog + green_prog - 40;
  if (ph < 0) {
    ph = 0;
  }
  if (ph > EVAL_PHASE_MAX) {
    ph = EVAL_PHASE_MAX;
  }
  return ph;
}

void cc_eval_diff(const struct game_t *game, int diff[EVAL_FEATURE_COUNT], int *phase) {
  int red[EVAL_FEATURE_COUNT];
  int green[EVAL_FEATURE_COUNT];
  int red_prog = 0;
  int green_prog = 0;
  cc_eval_features(&game->board, PIECE_RED, red, &red_prog);
  cc_eval_features(&game->board, PIECE_GREEN, green, &green_prog);
  for (int i = 0; i < EVAL_FEATURE_COUNT; i++) {
    diff[i] = red[i] - green[i];
  }
  diff[EVAL_FT_TEMPO] = game->turn == PIECE_RED ? 1 : -1;
  if (phase != NULL) {
    *phase = tapered_phase(red_prog, green_prog);
  }
}

void cc_eval_side_scores(const struct game_t *game, int *red_score, int *green_score) {
  int red_value = 0;
  int green_value = 0;
  if (game != NULL) {
    int red[EVAL_FEATURE_COUNT];
    int green[EVAL_FEATURE_COUNT];
    int red_prog = 0;
    int green_prog = 0;
    cc_eval_features(&game->board, PIECE_RED, red, &red_prog);
    cc_eval_features(&game->board, PIECE_GREEN, green, &green_prog);
    /* Tempo belongs to whoever is about to move, matching cc_eval_diff. */
    if (game->turn == PIECE_RED) {
      red[EVAL_FT_TEMPO] = 1;
    } else if (game->turn == PIECE_GREEN) {
      green[EVAL_FT_TEMPO] = 1;
    }
    int phase = tapered_phase(red_prog, green_prog);
    red_value = cc_eval_combine(red, phase, NULL, NULL);
    green_value = cc_eval_combine(green, phase, NULL, NULL);
  }
  if (red_score != NULL) {
    *red_score = red_value;
  }
  if (green_score != NULL) {
    *green_score = green_value;
  }
}

int cc_eval_combine(const int diff[EVAL_FEATURE_COUNT], int phase, const int *mg,
                    const int *eg) {
  if (mg == NULL) {
    mg = EVAL_W_MG;
  }
  if (eg == NULL) {
    eg = EVAL_W_EG;
  }
  if (phase < 0) {
    phase = 0;
  }
  if (phase > EVAL_PHASE_MAX) {
    phase = EVAL_PHASE_MAX;
  }
  int64_t mg_acc = 0;
  int64_t eg_acc = 0;
  for (int i = 0; i < EVAL_FEATURE_COUNT; i++) {
    mg_acc += (int64_t)diff[i] * (int64_t)mg[i];
    eg_acc += (int64_t)diff[i] * (int64_t)eg[i];
  }
  int64_t mixed = mg_acc * (int64_t)(EVAL_PHASE_MAX - phase) + eg_acc * (int64_t)phase;
  return (int)(mixed / (int64_t)EVAL_PHASE_MAX);
}

static int eval_side(const struct game_t *game, enum color_t color) {
  uint128_t mine = color == PIECE_RED ? game->board.red : game->board.green;
  int table = 0;
  uint128_t pcs = mine;
  while (pcs) {
    int p = pop_lsb(&pcs);
    if (p < 0 || p >= 81) {
      continue;
    }
    table += (color == PIECE_RED) ? SCORE_TABLE[80 - p] : SCORE_TABLE[p];
  }
  /* Camp-shape bonuses and blocked-hole penalties lost full games to this
   * term. The table already rewards every step; extra shape terms either
   * froze the leading group or punished a correct camp. */
  int forwards = 0;
  struct move_t buf[MAX_MOVES];
  int moves_n = gen_moves(&game->board, mine, buf, MAX_MOVES);
  for (int i = 0; i < moves_n; i++) {
    if (forward_distance(color, buf[i].src, buf[i].dst) > 0) {
      forwards++;
    }
  }
  return 3 * table + forwards;
}

#define EVAL_CACHE_BITS 16
#define EVAL_CACHE_SIZE (1 << EVAL_CACHE_BITS)
#define EVAL_CACHE_MASK (EVAL_CACHE_SIZE - 1)
#define EVAL_CACHE_VALID ((uint64_t)1 << 32)

struct eval_cache_slot {
  _Atomic uint64_t key;
  _Atomic uint64_t data;
};

static struct eval_cache_slot eval_cache[EVAL_CACHE_SIZE];
static atomic_int eval_use_local = 1;
static _Thread_local uint64_t local_eval_key[EVAL_CACHE_SIZE];
static _Thread_local int local_eval_value[EVAL_CACHE_SIZE];
static _Thread_local uint8_t local_eval_used[EVAL_CACHE_SIZE];

void game_set_local_eval_cache(int enabled) {
  atomic_store_explicit(&eval_use_local, enabled ? 1 : 0, memory_order_relaxed);
}

static int clamp_eval(int diff) {
  if (diff > 20000) {
    return 20000;
  }
  if (diff < -20000) {
    return -20000;
  }
  return diff;
}

bool game_terminal_score(const struct game_t *game, int ply, int *out) {
  if (game->board.red == INITIAL_GREEN) {
    /* Red moved first. At a search leaf Green can still tie on the reply,
     * including a multi-jump. A live match plays the actual reply. */
    if (game->turn == PIECE_GREEN && cc_finish_in_one(game, NULL)) {
      *out = 0;
    } else {
      *out = game->turn == PIECE_RED ? SCORE_WIN - ply : -SCORE_WIN + ply;
    }
    return true;
  }
  if (game->board.green == INITIAL_RED) {
    *out = game->turn == PIECE_GREEN ? SCORE_WIN - ply : -SCORE_WIN + ply;
    return true;
  }
  return false;
}

static int compute_classic(struct game_t *game) {
  int terminal = 0;
  if (game_terminal_score(game, 0, &terminal)) {
    return terminal;
  }
  int red = eval_side(game, PIECE_RED);
  int green = eval_side(game, PIECE_GREEN);
  int diff = (game->turn == PIECE_RED) ? (red - green) : (green - red);
  return clamp_eval(diff);
}

static int compute_tuned(struct game_t *game) {
  int terminal = 0;
  if (game_terminal_score(game, 0, &terminal)) {
    return terminal;
  }
  const struct piece_terms *r = update_terms(PIECE_RED, game->board.red);
  const struct piece_terms *g = update_terms(PIECE_GREEN, game->board.green);
  int red[EVAL_FEATURE_COUNT], green[EVAL_FEATURE_COUNT];
  eval_features(&game->board, PIECE_RED, red, NULL, r);
  eval_features(&game->board, PIECE_GREEN, green, NULL, g);
  int phase = tapered_phase(r->progress, g->progress);
  int mg = r->mg - g->mg, eg = r->eg - g->eg;
  for (int i = EVAL_PST_COUNT; i < EVAL_FEATURE_COUNT; ++i) {
    int diff = red[i] - green[i];
    if (i == EVAL_FT_TEMPO) diff = game->turn == PIECE_RED ? 1 : -1;
    mg += diff * EVAL_W_MG[i];
    eg += diff * EVAL_W_EG[i];
  }
  int red_rel = (mg * (EVAL_PHASE_MAX - phase) + eg * phase) / EVAL_PHASE_MAX;
  int stm = game->turn == PIECE_RED ? red_rel : -red_rel;
  return clamp_eval(stm);
}

static int eval_cached(struct game_t *game, int (*fn)(struct game_t *), uint64_t tag) {
  init_geometry();
  uint64_t key = game->hash ^ tag;
  if (atomic_load_explicit(&eval_use_local, memory_order_relaxed)) {
    uint64_t *local_key = &local_eval_key[key & EVAL_CACHE_MASK];
    if (local_eval_used[key & EVAL_CACHE_MASK] && *local_key == key) {
      return local_eval_value[key & EVAL_CACHE_MASK];
    }
    int value = fn(game);
    local_eval_key[key & EVAL_CACHE_MASK] = key;
    local_eval_value[key & EVAL_CACHE_MASK] = value;
    local_eval_used[key & EVAL_CACHE_MASK] = 1;
    return value;
  }
  struct eval_cache_slot *slot = &eval_cache[key & EVAL_CACHE_MASK];
  uint64_t k1 = atomic_load_explicit(&slot->key, memory_order_acquire);
  uint64_t data = atomic_load_explicit(&slot->data, memory_order_relaxed);
  uint64_t k2 = atomic_load_explicit(&slot->key, memory_order_relaxed);
  if (k1 == k2 && (k1 ^ data) == key && (data & EVAL_CACHE_VALID) != 0) {
    return (int)(int32_t)(uint32_t)data;
  }
  int value = fn(game);
  uint64_t stored = EVAL_CACHE_VALID | (uint32_t)value;
  atomic_store_explicit(&slot->key, 0, memory_order_relaxed);
  atomic_store_explicit(&slot->data, stored, memory_order_relaxed);
  atomic_store_explicit(&slot->key, key ^ stored, memory_order_release);
  return value;
}

int classic_evaluate(struct game_t *game) {
  return eval_cached(game, compute_classic, 0xC1A551C0A11ULL);
}

int game_evaluate(struct game_t *game) {
  return eval_cached(game, compute_tuned, 0x7E3A11C0A11ULL);
}

bool game_threefold(const uint64_t *history, int len, uint64_t hash) {
  int hits = 0;
  if (history != NULL) {
    for (int i = 0; i < len; i++) {
      if (history[i] == hash && ++hits == 2) {
        return true;
      }
    }
  }
  return false;
}

bool is_game_over(struct game_t *game) {
  return game->board.red == INITIAL_GREEN || game->board.green == INITIAL_RED;
}

int cc_square_score(enum color_t color, int square) {
  if (square < 0 || square >= 81) {
    return 0;
  }
  if (color == PIECE_RED) {
    return SCORE_TABLE[80 - square];
  }
  return SCORE_TABLE[square];
}

int cc_dist_to_goal(enum color_t color, int square) {
  init_geometry();
  if (square < 0 || square >= 81 || (color != PIECE_RED && color != PIECE_GREEN)) {
    return 99;
  }
  return dist_goal[color][square];
}

int cc_goal_depth(enum color_t color, int square) {
  init_geometry();
  if (square < 0 || square >= 81 || (color != PIECE_RED && color != PIECE_GREEN)) {
    return 0;
  }
  return goal_depth_tbl[color][square];
}

int cc_goal_count(const struct board_t *board, enum color_t color) {
  init_geometry();
  if (color != PIECE_RED && color != PIECE_GREEN) {
    return 0;
  }
  uint128_t mine = color == PIECE_RED ? board->red : board->green;
  return popcount_u128(mine & goal_masks[color]);
}

bool cc_is_goal(enum color_t color, int square) {
  init_geometry();
  if (square < 0 || square >= 81 || (color != PIECE_RED && color != PIECE_GREEN)) {
    return false;
  }
  return ((goal_masks[color] >> square) & 1) != 0;
}

bool cc_adjacent(int a, int b) {
  if (a < 0 || a >= 81 || b < 0 || b >= 81) {
    return false;
  }
  return (ADJ_POSITIONS[a] & MASK_AT(b)) != 0;
}
