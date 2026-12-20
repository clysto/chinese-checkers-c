#include "endgame.h"
#include <stddef.h>

/* 508,691 boards within six moves of the red target. Keep the load
 * below 50% for linear probing. Green reuses the table by rotation. */
#define TABLE_BITS 20
#define TABLE_SIZE (1u << TABLE_BITS)
struct solo_slot {
  uint64_t low;
  uint32_t high;
  uint8_t depth_plus_one;
  struct move_t first;
};

static struct solo_slot table[TABLE_SIZE];
static uint128_t zone[2];

static struct solo_slot *find_slot(uint128_t pieces) {
  uint64_t lo = (uint64_t)pieces;
  uint32_t hi = (uint32_t)(pieces >> 64);
  uint64_t h = (lo ^ ((uint64_t)hi << 23)) * UINT64_C(0x9e3779b97f4a7c15);
  unsigned i = h >> (64 - TABLE_BITS);
  for (unsigned tries = 0; tries < TABLE_SIZE; tries++) {
    struct solo_slot *slot = &table[i];
    if (!slot->depth_plus_one || (slot->low == lo && slot->high == hi)) {
      return slot;
    }
    i = (i + 1) & (TABLE_SIZE - 1);
  }
  return NULL;
}

void cc_init_endgame(void) {
  for (int p = 0; p < 81; p++) {
    if (BOARD_DISTANCES[p] <= 6) {
      zone[PIECE_RED] |= MASK_AT(p);
      zone[PIECE_GREEN] |= MASK_AT(80 - p);
    }
  }

  /* Steps and complete multi-jumps are reversible. Expand one BFS layer
   * per sweep of the table, so the first visit gives a shortest plan. */
  *find_slot(INITIAL_GREEN) = (struct solo_slot){INITIAL_GREEN, 0, 1, {-1, -1}};
  struct move_t moves[MAX_MOVES];
  for (int depth = 0; depth < SOLO_MAX_MOVES; depth++) {
    for (unsigned i = 0; i < TABLE_SIZE; i++) {
      const struct solo_slot *s = &table[i];
      if (s->depth_plus_one != depth + 1) {
        continue;
      }
      struct board_t board = {.red = ((uint128_t)s->high << 64) | s->low};
      int n = gen_moves(&board, board.red, moves, MAX_MOVES);
      for (int j = 0; j < n; j++) {
        struct move_t m = moves[j];
        uint128_t next = board.red ^ MASK_AT(m.src) ^ MASK_AT(m.dst);
        struct solo_slot *slot = find_slot(next);
        if (!slot) {
          return;
        }
        if (!slot->depth_plus_one) {
          *slot = (struct solo_slot){(uint64_t)next, (uint32_t)(next >> 64),
                                     (uint8_t)(depth + 2), {m.dst, m.src}};
        }
      }
    }
  }
}

static uint128_t rotate_board(uint128_t pieces) {
  uint128_t rotated = 0;
  while (pieces) {
    uint64_t low = (uint64_t)pieces;
    int p = low ? __builtin_ctzll(low) : 64 + __builtin_ctzll((uint64_t)(pieces >> 64));
    rotated |= MASK_AT(80 - p);
    pieces &= pieces - 1;
  }
  return rotated;
}

int cc_solo_distance(enum color_t color, uint128_t pieces, struct move_t *first) {
  if (first) {
    *first = (struct move_t){-1, -1};
  }
  if ((pieces & ~BOARD_MASK) || (color != PIECE_RED && color != PIECE_GREEN)) {
    return -1;
  }
  const struct solo_slot *s = find_slot(color == PIECE_RED ? pieces : rotate_board(pieces));
  if (!s || !s->depth_plus_one) {
    return -1;
  }
  if (first && s->depth_plus_one > 1) {
    *first = s->first;
    if (color == PIECE_GREEN) {
      first->src = 80 - first->src;
      first->dst = 80 - first->dst;
    }
  }
  return s->depth_plus_one - 1;
}

/* Count whole shortest sequences, including branches that later merge.
 * Only follow moves that decrease distance, stopping at the third plan. */
static int shortest_plans(uint128_t pieces, int left, int limit) {
  if (left == 1) return 1;
  struct board_t board = {.red = pieces};
  struct move_t moves[MAX_MOVES];
  int n = gen_moves(&board, pieces, moves, MAX_MOVES);
  int count = 0;
  for (int i = 0; i < n && count < limit; ++i) {
    uint128_t next = pieces ^ MASK_AT(moves[i].src) ^ MASK_AT(moves[i].dst);
    if (cc_solo_distance(PIECE_RED, next, NULL) == left - 1)
      count += shortest_plans(next, left - 1, limit - count);
  }
  return count;
}

uint128_t cc_solo_puzzle(uint32_t seed, int moves) {
  if (moves < 1 || moves > SOLO_MAX_MOVES) return 0;
  /* An odd stride visits every slot of the power-of-two table. Only
   * inspect candidates on demand, off the normal game startup path. */
  unsigned stride = (seed >> TABLE_BITS) * 2u + 1;
  for (unsigned i = 0; i < TABLE_SIZE; ++i, seed += stride) {
    const struct solo_slot *s = &table[seed & (TABLE_SIZE - 1)];
    if (s->depth_plus_one != moves + 1) continue;
    uint128_t pieces = ((uint128_t)s->high << 64) | s->low;
    int plans = shortest_plans(pieces, moves, 3);
    if (plans == 1 || plans == 2) return rotate_board(pieces);
  }
  return 0;
}

bool cc_separated(const struct board_t *board) {
  return !(board->red & ~zone[PIECE_RED]) && !(board->green & ~zone[PIECE_GREEN]);
}
