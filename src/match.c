#include <stddef.h>
#include "match.h"
#include "endgame.h"

void match_start(struct match_t *match, struct game_t *game, int player, int handicap) {
  if (handicap < 0 || handicap > 3) handicap = 0;
  *match = (struct match_t){
    .player = !handicap && player == PIECE_GREEN ? PIECE_GREEN : PIECE_RED,
    .handicap = handicap,
  };
  init_game(game);
}

int match_opening_turns(const struct match_t *match, int ply) {
  return match->handicap && ply <= match->handicap ? match->handicap + 1 - ply : 0;
}

void match_play(struct match_t *match, struct game_t *game, struct move_t move, int ply) {
  enum color_t side = game->turn;
  game_apply_move(game, &move);
  if (match->first_at || ply <= match->handicap) {
    game_apply_null_move(game);
  } else if (is_game_over(game)) {
    match->first_at = ply;
    match->first_side = side;
  }
}

void match_undo(struct match_t *match, struct game_t *game, struct move_t move, int ply) {
  if ((match->first_at && ply > match->first_at) || ply <= match->handicap)
    game_undo_null_move(game);
  game_undo_move(game, &move);
  if (ply == match->first_at) match->first_at = 0;
}

int match_gap(const struct match_t *match, int ply) {
  if (!match->first_at || ply <= match->first_at) return 0;
  /* Green still has the reply in the round Red finishes. The handicap
   * precedes normal play and stays credited to Red. */
  return ply - match->first_at - (match->first_side == PIECE_RED);
}

int match_status(const struct match_t *match, const struct game_t *game,
                 const uint64_t *history, int ply) {
  if (match->first_at) {
    if (game->board.red == INITIAL_GREEN && game->board.green == INITIAL_RED)
      return match_gap(match, ply) ? 2 + match->first_side : 4;
  } else if (game_threefold(history, ply, game->hash)) {
    return 4;
  }
  return game->turn;
}

static uint128_t own(const struct game_t *game) {
  return game->turn == PIECE_RED ? game->board.red : game->board.green;
}

static uint128_t moved(uint128_t pieces, struct move_t m) {
  return pieces ^ MASK_AT(m.src) ^ MASK_AT(m.dst);
}

/* Far outside the table, fill the deepest vacant hole without disturbing
 * the filled prefix. Find a shortest path for a single remaining stone,
 * counting a jump chain as one edge. The route gets shorter with each step
 * until the hole is filled or we reach a table position. */
static bool fill_hole(struct game_t *game, struct move_t *out) {
  static const int holes[] = {0, 1, 9, 2, 10, 18, 3, 11, 19, 27};
  uint128_t pieces = own(game);
  int target = -1;
  for (int i = 0; i < 10; ++i) {
    int p = game->turn == PIECE_RED ? holes[i] : 80 - holes[i];
    if (!(pieces & MASK_AT(p))) {
      target = p;
      break;
    }
    pieces &= ~MASK_AT(p);
  }
  if (target < 0) return false;
  int best = 82, progress = -1;
  for (int src = 0; src < 81; src++) {
    if (!(pieces & MASK_AT(src))) continue;
    uint128_t fixed = (game->board.red | game->board.green) ^ MASK_AT(src);
    int queue[81] = {src}, dist[81] = {0}, first[81];
    uint128_t seen = MASK_AT(src);
    int tail = 1;
    for (int head = 0; head < tail; head++) {
      int p = queue[head];
      if (dist[p] >= best) break;
      struct board_t board = {.red = fixed | MASK_AT(p)};
      struct move_t moves[81];
      int n = gen_moves(&board, MASK_AT(p), moves, 81);
      for (int j = 0; j < n; j++) {
        int q = moves[j].dst;
        if (seen & MASK_AT(q)) continue;
        seen |= MASK_AT(q);
        queue[tail++] = q;
        first[q] = p == src ? q : first[p];
        dist[q] = dist[p] + 1;
        if (q == target) {
          int gain = forward_distance(game->turn, src, target);
          if (dist[q] < best || (dist[q] == best && gain > progress)) {
            *out = (struct move_t){src, first[q]};
            best = dist[q];
            progress = gain;
          }
        }
      }
    }
  }
  return best < 82;
}

/* Search the real board, including the winner's stationary stones. Connect
 * up to two extra moves to the solo endgame table. */
bool match_finish_move(struct game_t *game, struct move_t *move) {
  bool red_done = game->board.red == INITIAL_GREEN;
  bool green_done = game->board.green == INITIAL_RED;
  if (red_done == green_done || (game->turn == PIECE_RED) == red_done) return false;
  if (cc_finish_in_one(game, move)) return true;
  uint128_t pieces = own(game);
  if (cc_solo_distance(game->turn, pieces, move) > 0 && game_is_move_valid(game, move))
    return true;
  struct move_t a[MAX_MOVES], b[MAX_MOVES];
  int n = gen_moves(&game->board, pieces, a, MAX_MOVES);
  for (int i = 0; i < n; ++i) {
    if (cc_solo_distance(game->turn, moved(pieces, a[i]), NULL) >= 0) {
      *move = a[i];
      return true;
    }
  }
  for (int i = 0; i < n; ++i) {
    struct board_t board = game->board;
    uint128_t next = moved(pieces, a[i]);
    if (game->turn == PIECE_RED) board.red = next;
    else board.green = next;
    int count = gen_moves(&board, next, b, MAX_MOVES);
    for (int j = 0; j < count; ++j) {
      if (cc_solo_distance(game->turn, moved(next, b[j]), NULL) >= 0) {
        *move = a[i];
        return true;
      }
    }
  }
  return fill_hole(game, move);
}
