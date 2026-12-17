#include "checkers.h"

#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "constants.h"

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
    *u ^= (uint128_t)1 << i;
  }
  return i;
}

/* Pack the six jump-relevant neighbor bits into a 0..63 index.
 * Offsets from the source: 1, 2, 9, 11, 18, 19. */
#define hash_adj(p, adj)                                                       \
  ((p) > 10                                                                    \
       ? (((((adj) >> ((p) - 10)) & 2) >> 1) |                                \
          ((((adj) >> ((p) - 10)) & 4) >> 1) |                                \
          ((((adj) >> ((p) - 10)) & 0x200) >> 7) |                            \
          ((((adj) >> ((p) - 10)) & 0x800) >> 8) |                            \
          ((((adj) >> ((p) - 10)) & 0x40000) >> 14) |                         \
          ((((adj) >> ((p) - 10)) & 0x80000) >> 14))                          \
       : (((((adj) << (10 - (p))) & 2) >> 1) |                                \
          ((((adj) << (10 - (p))) & 4) >> 1) |                                \
          ((((adj) << (10 - (p))) & 0x200) >> 7) |                            \
          ((((adj) << (10 - (p))) & 0x800) >> 8) |                            \
          ((((adj) << (10 - (p))) & 0x40000) >> 14) |                         \
          ((((adj) << (10 - (p))) & 0x80000) >> 14)))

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

    uint128_t to = ADJ_POSITIONS[src] & ~all & BOARD_MASK;
    uint128_t jump_to = 0;
    uint128_t prev = MASK_AT(src);
    while ((prev | jump_to) != jump_to) {
      jump_to |= prev;
      uint128_t jumps = 0;
      uint128_t iter = prev;
      while (iter) {
        int dst = pop_lsb(&iter);
        if (dst < 0 || dst >= 81) {
          continue;
        }
        uint128_t adj = ADJ_POSITIONS[dst] & all;
        jumps |= JUMP_POSITIONS[dst][hash_adj(dst, adj)] & BOARD_MASK;
      }
      prev = jumps & ~all;
    }
    jump_to &= ~MASK_AT(src);
    to |= jump_to;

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

  uint128_t jump_to = 0;
  uint128_t prev = MASK_AT(move->src);
  while ((prev | jump_to) != jump_to) {
    jump_to |= prev;
    uint128_t jumps = 0;
    uint128_t iter = prev;
    while (iter) {
      int to = pop_lsb(&iter);
      if (to < 0 || to >= 81) {
        continue;
      }
      uint128_t adj = ADJ_POSITIONS[to] & all;
      jumps |= JUMP_POSITIONS[to][hash_adj(to, adj)] & BOARD_MASK;
      if (jumps & MASK_AT(move->dst)) {
        return true;
      }
    }
    prev = jumps & ~all;
  }
  return false;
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

void game_str(struct game_t *game, char *str) {
  int p = 0;
  for (int i = 0; i < 81; i++) {
    if ((game->board.red >> i) & 1) {
      str[p++] = '1';
    } else if ((game->board.green >> i) & 1) {
      str[p++] = '2';
    } else {
      str[p++] = '0';
    }
    if (i % 9 == 8 && i != 80) {
      str[p++] = '/';
    }
  }
  str[p++] = ' ';
  str[p++] = game->turn == PIECE_RED ? 'r' : 'g';
  p += sprintf(&str[p], " %d", game->round);
  str[p++] = '\0';
}

void init_game(struct game_t *game) {
  game->board.red = INITIAL_RED;
  game->board.green = INITIAL_GREEN;
  game->turn = PIECE_RED;
  game->round = 1;
  game_hash(game);
}

void load_game(struct game_t *game, char *state) {
  game->board.red = 0;
  game->board.green = 0;
  game->turn = PIECE_RED;
  game->round = 0;
  game->hash = 0;
  char round[16];
  int round_len = 0;
  int p = 0;
  int index = 0;
  while (state[p] != '\0') {
    if (index < 81) {
      if (state[p] == '1') {
        game->board.red |= MASK_AT(index);
        index++;
      } else if (state[p] == '2') {
        game->board.green |= MASK_AT(index);
        index++;
      } else if (state[p] == '0') {
        index++;
      }
    } else {
      if (state[p] == 'r') {
        game->turn = PIECE_RED;
      } else if (state[p] == 'g') {
        game->turn = PIECE_GREEN;
      } else if (state[p] >= '0' && state[p] <= '9' && round_len < 15) {
        round[round_len++] = state[p];
      }
    }
    p++;
  }
  round[round_len] = '\0';
  game->round = atoi(round);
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

static void forward_features(const struct board_t *board, enum color_t color,
                             int *forwards, int *bridges);

static int blocking_marbles(uint128_t mine, enum color_t color) {
  bool missed_deeper = false;
  int blocked = 0;
  for (int i = 0; i < 10; i++) {
    int p = goal_order[color][i];
    if ((mine >> p) & 1) {
      if (missed_deeper) {
        blocked++;
      }
    } else {
      missed_deeper = true;
    }
  }
  return blocked;
}

static int backfill_layers(uint128_t mine, enum color_t color) {
  int done = 0;
  for (int layer = 3; layer >= 0; layer--) {
    int need = goal_layer_n[color][layer];
    if (need == 0) {
      continue;
    }
    int got = 0;
    for (int i = 0; i < need; i++) {
      int p = goal_layers[color][layer][i];
      if ((mine >> p) & 1) {
        got++;
      }
    }
    if (got == need) {
      done++;
    } else {
      break;
    }
  }
  return done;
}

static int eval_side(const struct game_t *game, enum color_t color) {
  uint128_t mine = color == PIECE_RED ? game->board.red : game->board.green;
  int table = 0;
  int depth_sum = 0;
  int dists[10];
  int n = 0;
  uint128_t pcs = mine;
  while (pcs && n < 10) {
    int p = pop_lsb(&pcs);
    if (p < 0 || p >= 81) {
      continue;
    }
    table += (color == PIECE_RED) ? SCORE_TABLE[80 - p] : SCORE_TABLE[p];
    depth_sum += goal_depth_tbl[color][p];
    dists[n++] = dist_goal[color][p];
  }
  for (int i = 1; i < n; i++) {
    int key = dists[i];
    int j = i - 1;
    while (j >= 0 && dists[j] > key) {
      dists[j + 1] = dists[j];
      j--;
    }
    dists[j + 1] = key;
  }
  int straggle = 0;
  if (n >= 2) {
    int median = dists[n / 2];
    int worst = dists[n - 1];
    int second = dists[n - 2];
    /* A nudge toward the trailers, not enough to freeze the main group. */
    if (worst > median) {
      straggle += (worst - median) * 3;
    }
    if (second > median) {
      straggle += (second - median) * 2;
    }
  }
  int forwards = 0;
  int bridges = 0;
  forward_features(&game->board, color, &forwards, &bridges);
  int blocks = blocking_marbles(mine, color);
  int layers = backfill_layers(mine, color);
  /* Base term matches the original evaluation. Strategic corrections stay
   * smaller than a one-step change in the score table so they break ties
   * instead of overruling the race. */
  int shape = depth_sum + layers + bridges / 2 - (straggle + blocks) / 2;
  if (shape > 8) {
    shape = 8;
  }
  if (shape < -8) {
    shape = -8;
  }
  return 3 * table + forwards + shape;
}

static void forward_features(const struct board_t *board, enum color_t color,
                             int *forwards, int *bridges) {
  struct move_t buf[MAX_MOVES];
  uint128_t mine = color == PIECE_RED ? board->red : board->green;
  int n = gen_moves(board, mine, buf, MAX_MOVES);
  int count = 0;
  uint128_t bridged = 0;
  for (int i = 0; i < n; i++) {
    if (forward_distance(color, buf[i].src, buf[i].dst) <= 0) {
      continue;
    }
    count++;
    if (!cc_adjacent(buf[i].src, buf[i].dst)) {
      bridged |= MASK_AT(buf[i].src);
    }
  }
  *forwards = count;
  int bridge_count = 0;
  while (bridged) {
    int p = pop_lsb(&bridged);
    if (p >= 0) {
      bridge_count++;
    }
  }
  *bridges = bridge_count;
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

static int compute_evaluate(struct game_t *game) {
  if (game->board.red == INITIAL_GREEN) {
    return game->turn == PIECE_RED ? SCORE_WIN : -SCORE_WIN;
  }
  if (game->board.green == INITIAL_RED) {
    return game->turn == PIECE_GREEN ? SCORE_WIN : -SCORE_WIN;
  }
  int red = eval_side(game, PIECE_RED);
  int green = eval_side(game, PIECE_GREEN);
  int diff = (game->turn == PIECE_RED) ? (red - green) : (green - red);
  if (diff > 20000) {
    diff = 20000;
  }
  if (diff < -20000) {
    diff = -20000;
  }
  return diff;
}

int game_evaluate(struct game_t *game) {
  init_geometry();
  uint64_t key = game->hash;
  struct eval_cache_slot *slot = &eval_cache[key & EVAL_CACHE_MASK];
  uint64_t k1 = atomic_load_explicit(&slot->key, memory_order_acquire);
  uint64_t data = atomic_load_explicit(&slot->data, memory_order_relaxed);
  uint64_t k2 = atomic_load_explicit(&slot->key, memory_order_relaxed);
  if (k1 == k2 && (k1 ^ data) == key && (data & EVAL_CACHE_VALID) != 0) {
    return (int)(int32_t)(uint32_t)data;
  }
  int value = compute_evaluate(game);
  uint64_t stored = EVAL_CACHE_VALID | (uint32_t)value;
  atomic_store_explicit(&slot->key, 0, memory_order_relaxed);
  atomic_store_explicit(&slot->data, stored, memory_order_relaxed);
  atomic_store_explicit(&slot->key, key ^ stored, memory_order_release);
  return value;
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
