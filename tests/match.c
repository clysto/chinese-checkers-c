#include <stdio.h>
#include <stdlib.h>

#include "../src/match.h"
#include "../src/endgame.h"

#define CHECK(test) do { if (!(test)) { \
  fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #test); exit(1); \
} } while (0)

static void check_same(struct game_t a, struct game_t b) {
  CHECK(a.board.red == b.board.red && a.board.green == b.board.green);
  CHECK(a.turn == b.turn && a.round == b.round && a.hash == b.hash);
  CHECK(a.hash == game_hash(&a));
}

static void check_start(enum color_t player, int extra) {
  struct match_t match;
  struct game_t g, before[8];
  struct move_t moves[8];
  match_start(&match, &g, player, extra);
  CHECK(match.player == (extra ? PIECE_RED : player));
  for (int i = 0; i < 8; ++i) {
    enum color_t expected = i < extra ? PIECE_RED : (i - extra) & 1;
    CHECK(g.turn == expected);
    CHECK(match_opening_turns(&match, i) == (extra && i <= extra ? extra + 1 - i : 0));
    struct move_t options[MAX_MOVES];
    int n = gen_moves(&g.board, g.turn == PIECE_RED ? g.board.red : g.board.green, options, MAX_MOVES);
    CHECK(n > 0);
    before[i] = g;
    moves[i] = options[i % n];
    match_play(&match, &g, moves[i], i + 1);
    uint64_t old = g.hash;
    CHECK(old == game_hash(&g));
  }
  for (int i = 7; i >= 0; --i) {
    match_undo(&match, &g, moves[i], i + 1);
    check_same(g, before[i]);
  }
}

static unsigned random_square(void) {
  static uint32_t x = 789;
  x = x * 1664525u + 1013904223u;
  return (x >> 8) % 81;
}

static void check_finish(enum color_t winner, int missing) {
  struct match_t match;
  struct game_t g;
  match_start(&match, &g, PIECE_RED, 0);
  g.turn = winner;
  struct move_t end = winner == PIECE_RED ? (struct move_t){4, 3} : (struct move_t){76, 77};
  uint128_t win = winner == PIECE_RED ? INITIAL_GREEN : INITIAL_RED;
  uint128_t lose = winner == PIECE_RED ? INITIAL_RED : INITIAL_GREEN;
  uint128_t trailing = lose;
  for (int i = 0; i < missing; ++i) {
    unsigned p, q;
    do { p = random_square(); } while (!(MASK_AT(p) & trailing & lose));
    do { q = random_square(); } while (MASK_AT(q) & (win | lose | trailing | MASK_AT(end.src)));
    trailing ^= MASK_AT(p) | MASK_AT(q);
  }
  uint128_t almost = win ^ MASK_AT(end.src) ^ MASK_AT(end.dst);
  g.board.red = winner == PIECE_RED ? almost : trailing;
  g.board.green = winner == PIECE_GREEN ? almost : trailing;
  game_hash(&g);
  struct game_t orig = g;
  struct move_t moves[128] = {end};
  uint64_t hist[128] = {g.hash};
  CHECK(game_is_move_valid(&g, &end));
  match_play(&match, &g, end, 1);
  CHECK(match.first_side == winner && match.first_at == 1);
  int exact = cc_solo_distance(g.turn, trailing, NULL);
  int count = 1;
  while (match_status(&match, &g, hist, count) < 2) {
    CHECK(count < 128 && g.turn != winner);
    CHECK((winner == PIECE_RED ? g.board.red : g.board.green) == win);
    CHECK(match_finish_move(&g, &moves[count]) && game_is_move_valid(&g, &moves[count]));
    hist[count] = g.hash;
    match_play(&match, &g, moves[count], count + 1);
    count++;
    uint64_t hash = g.hash;
    CHECK(hash == game_hash(&g));
  }
  int gap = count - match.first_at - (winner == PIECE_RED);
  CHECK(match_gap(&match, count) == gap);
  CHECK(match_status(&match, &g, hist, count) == (gap ? 2 + (int)winner : 4));
  CHECK(g.board.red == INITIAL_GREEN && g.board.green == INITIAL_RED);
  CHECK(!match_finish_move(&g, &end));
  if (exact >= 0) CHECK(count - match.first_at == exact);
  while (count) {
    match_undo(&match, &g, moves[count - 1], count);
    --count;
    CHECK(g.hash == hist[count]);
    CHECK(match.first_at == (count > 0));
  }
  check_same(g, orig);
}

static void check_last_round(int extra) {
  struct match_t m;
  struct game_t g;
  match_start(&m, &g, PIECE_GREEN, extra);
  struct move_t red = {4, 3}, green = {76, 77}, reply;
  g.board.red = INITIAL_GREEN ^ MASK_AT(3) ^ MASK_AT(4);
  g.board.green = INITIAL_RED ^ MASK_AT(77) ^ MASK_AT(76);
  game_hash(&g);
  struct game_t start = g;
  int ply = 81 + extra;
  match_play(&m, &g, red, ply);
  CHECK(match_status(&m, &g, NULL, ply) == PIECE_GREEN);
  CHECK(match_gap(&m, ply) == 0);
  CHECK(match_finish_move(&g, &reply) && reply.src == green.src && reply.dst == green.dst);
  struct game_t waiting = g;
  match_play(&m, &g, green, ply + 1);
  CHECK(match_status(&m, &g, NULL, ply + 1) == 4 && match_gap(&m, ply + 1) == 0);
  match_undo(&m, &g, green, ply + 1);
  check_same(g, waiting);
  CHECK(match_status(&m, &g, NULL, ply) == PIECE_GREEN);
  match_undo(&m, &g, red, ply);
  check_same(g, start);
  CHECK(m.first_at == 0);

  /* Green needs two moves, only the second counts towards the margin. */
  g.board.green ^= MASK_AT(76) | MASK_AT(75);
  game_hash(&g);
  match_play(&m, &g, red, ply);
  match_play(&m, &g, (struct move_t){75, 76}, ply + 1);
  CHECK(match_status(&m, &g, NULL, ply + 1) == PIECE_GREEN && !match_gap(&m, ply + 1));
  match_play(&m, &g, green, ply + 2);
  CHECK(match_status(&m, &g, NULL, ply + 2) == 2 && match_gap(&m, ply + 2) == 1);

  /* Green finishes first, so Red has already used its move this round. */
  match_start(&m, &g, PIECE_RED, extra);
  g = start;
  game_apply_null_move(&g);
  match_play(&m, &g, green, ply + 1);
  match_play(&m, &g, red, ply + 2);
  CHECK(match_status(&m, &g, NULL, ply + 2) == 3 && match_gap(&m, ply + 2) == 1);
}

int main(void) {
  init_zobrist();
  for (int extra = 0; extra <= 3; ++extra) check_last_round(extra);
  for (int side = 0; side < 2; ++side) {
    for (int extra = 0; extra <= 3; ++extra) check_start(side, extra);
    for (int i = 0; i < 100; ++i) check_finish(side, 1 + i % 10);
  }
  puts("Match rules OK");
  return 0;
}
