#include "opening.h"

#include <stddef.h>

/* Store full boards. Zobrist keys depend on the host C library's rand(). */
static const struct {
  int ply;
  uint128_t red, green;
  struct move_t move, alternative;
  int gap, depth, score;
} book[] = {
#define BB(hi, lo) (((uint128_t)(hi) << 64) | UINT64_C(lo))
#include "opening_data.inc"
#undef BB
};

static int reflect(int p) {
  return (p % 9) * 9 + p / 9;
}

static uint128_t mirror(uint128_t board) {
  uint128_t copy = 0;
  for (int p = 0; p < 81; ++p) {
    if (board & MASK_AT(p)) copy |= MASK_AT(reflect(p));
  }
  return copy;
}

/* Use a separate draw per ply. No global RNG, host-dependent Zobrist keys
 * or mutable random state shared with prediction and undo. */
static bool choose_alternative(uint32_t seed, int ply, int gap) {
  if (!seed || gap < 0 || gap >= 10) return false;
  uint32_t x = seed + UINT32_C(0x9e3779b9) * (uint32_t)(ply + 1);
  x ^= x >> 16;
  x *= UINT32_C(0x7feb352d);
  x ^= x >> 15;
  x *= UINT32_C(0x846ca68b);
  x ^= x >> 16;
  /* Primary weight 10, alternative weight 10 - gap. */
  return ((uint64_t)x * (20 - gap) >> 32) >= 10;
}

bool opening_lookup(struct game_t *game, const uint64_t *history, int ply,
                    uint32_t seed, struct book_move *out) {
  const size_t n = sizeof(book) / sizeof(book[0]);
  if (ply < 0 || ply > book[n - 1].ply || game->round != 1 + ply / 2 ||
      game->turn != (ply & 1) || (ply && !history)) return false;
  for (int i = 0; i < ply; ++i) {
    if (history[i] == game->hash) return false;
    for (int j = 0; j < i; ++j) {
      if (history[j] == history[i]) return false;
    }
  }

  for (int flip = 0; flip <= 1; ++flip) {
    uint128_t red = flip ? mirror(game->board.red) : game->board.red;
    uint128_t green = flip ? mirror(game->board.green) : game->board.green;
    /* Both generators sort on the stored orientation, not the mirror key. */
    size_t lo = 0, hi = n;
    while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      if (book[mid].ply < ply ||
          (book[mid].ply == ply && (book[mid].red < red ||
           (book[mid].red == red && book[mid].green < green)))) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    if (lo == n || book[lo].ply != ply || book[lo].red != red || book[lo].green != green)
      continue;
    struct move_t move = book[lo].move;
    struct move_t alt = book[lo].alternative;
    if (flip) move = (struct move_t){reflect(move.src), reflect(move.dst)};
    if (!game_is_move_valid(game, &move)) return false;
    int score = book[lo].score;
    if (alt.src >= 0 && choose_alternative(seed, ply, book[lo].gap)) {
      if (flip) alt = (struct move_t){reflect(alt.src), reflect(alt.dst)};
      if (game_is_move_valid(game, &alt)) {
        move = alt;
        score -= book[lo].gap;
      }
    }
    *out = (struct book_move){move, book[lo].depth, score};
    return true;
  }
  return false;
}
