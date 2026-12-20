#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/ai.h"
#include "../src/opening.h"

#define CHECK(cond) do { if (!(cond)) { \
  fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); \
} } while (0)

static int hits[MAX_PLY];

static int mirror(int p) {
  return p / 9 + (p % 9) * 9;
}

static void play_book(struct ai_player *ai, struct game_t *g, uint64_t *hist, int ply) {
  struct book_move entry;
  struct ai_reply reply;
  CHECK(opening_lookup(g, hist, ply, ai->book_seed, &entry));
  CHECK(ai_position(ai, g, hist, ply, false));
  CHECK(ai_poll(ai, &reply) && reply.source == MOVE_BOOK);
  CHECK(reply.info.depth == entry.depth && reply.info.score == entry.score);
  CHECK(reply.move.src == entry.move.src && reply.move.dst == entry.move.dst);
  hist[ply] = g->hash;
  game_apply_move(g, &reply.move);
}

/* Let the player choose any first move as either colour, then follow the
 * engine's recommendations on both sides through the tenth ply. */
static void test_book_lines(unsigned seed) {
  struct game_t start;
  init_game(&start);
  uint64_t hist[10];
  struct ai_player ai = {.use_book = true, .book_seed = seed};
  for (int first = 0; first <= 1; ++first) {
    struct move_t moves[MAX_MOVES];
    uint128_t from = first ? start.board.green : start.board.red;
    int n = gen_moves(&start.board, from, moves, MAX_MOVES);
    CHECK(n == 14);
    for (int i = 0; i < n; ++i) {
      struct game_t g = start;
      hist[first] = g.hash;
      game_apply_move(&g, &moves[i]);
      for (int ply = first + 1; ply < 10; ++ply) {
        play_book(&ai, &g, hist, ply);
      }
    }
    if (first == 0) play_book(&ai, &start, hist, 0);
  }
}

/* Walk every legal continuation until it leaves the book. Check mirrored
 * positions separately so an asymmetric typo cannot silently lose a branch. */
static void visit(struct game_t g, struct game_t mirrored, uint64_t *hist, uint64_t *other, int ply) {
  struct book_move a, b;
  CHECK(ply < MAX_PLY);
  bool found = opening_lookup(&g, hist, ply, 0, &a);
  CHECK(found == opening_lookup(&mirrored, other, ply, 0, &b));
  if (!found) return;
  hits[ply]++;
  hist[ply] = g.hash;
  other[ply] = mirrored.hash;
  struct book_move primary = a;
  for (unsigned seed = 0; seed < (ply < 3 ? 64 : 1); ++seed) {
    CHECK(opening_lookup(&g, hist, ply, seed, &a));
    CHECK(opening_lookup(&mirrored, other, ply, seed, &b));
    /* The original first two plies retain their deeper search. */
    CHECK(game_is_move_valid(&g, &a.move) && a.depth >= (ply < 3 ? 10 : 8));
    CHECK(a.depth == b.depth && a.score == b.score);
    if (g.board.red != mirrored.board.red || g.board.green != mirrored.board.green) {
      CHECK(mirror(a.move.src) == b.move.src && mirror(a.move.dst) == b.move.dst);
    }
    if (a.move.src == primary.move.src && a.move.dst == primary.move.dst) continue;
    CHECK(ply < 3 && primary.score >= a.score && primary.score - a.score <= 9);
    struct game_t child = g;
    struct book_move next;
    game_apply_move(&child, &a.move);
    CHECK(opening_lookup(&child, hist, ply + 1, 0, &next));
    CHECK(next.depth == a.depth - 1 && next.score == -a.score);
  }
  struct move_t moves[MAX_MOVES];
  int n = gen_moves(&g.board, g.turn == PIECE_RED ? g.board.red : g.board.green, moves, MAX_MOVES);
  for (int i = 0; i < n; ++i) {
    struct game_t child = g, reflected = mirrored;
    struct move_t flipped = {mirror(moves[i].src), mirror(moves[i].dst)};
    game_apply_move(&child, &moves[i]);
    game_apply_move(&reflected, &flipped);
    visit(child, reflected, hist, other, ply + 1);
  }
}

/* Sweep a deterministic set of game seeds, including every human opening.
 * The seed changes only between games, never when looking up a move again. */
static void check_weights(struct game_t g, const uint64_t *hist, int ply) {
  struct book_move primary, other = {0}, m;
  CHECK(opening_lookup(&g, hist, ply, 0, &primary));
  int alternatives = 0;
  for (uint32_t seed = 1; seed <= 4096; ++seed) {
    CHECK(opening_lookup(&g, hist, ply, seed, &m));
    if (m.move.src == primary.move.src && m.move.dst == primary.move.dst) continue;
    if (!alternatives) other = m;
    CHECK(m.move.src == other.move.src && m.move.dst == other.move.dst);
    alternatives++;
  }
  int gap = primary.score - other.score;
  CHECK(alternatives > 0 && gap >= 0 && gap <= 9);
  CHECK(abs(alternatives - 4096 * (10 - gap) / (20 - gap)) < 128);
  if (!ply) {
    CHECK(gap == 0 && other.move.src == mirror(primary.move.src));
    CHECK(other.move.dst == mirror(primary.move.dst));
  }
}

static void test_weights(void) {
  struct game_t g;
  init_game(&g);
  check_weights(g, NULL, 0);
  struct move_t moves[MAX_MOVES];
  int n = gen_moves(&g.board, g.board.red, moves, MAX_MOVES);
  CHECK(n == 14);
  for (int i = 0; i < n; i++) {
    struct game_t child = g;
    game_apply_move(&child, &moves[i]);
    check_weights(child, &g.hash, 1);
  }
}

static void test_slices(void) {
  struct game_t g;
  init_game(&g);
  struct move_t retreat[] = {{53, 52}, {3, 12}, {52, 53}};
  uint64_t hist[3];
  for (int i = 0; i < 3; ++i) {
    hist[i] = g.hash;
    game_apply_move(&g, &retreat[i]);
  }
  /* Exercise think() directly, even when this retreat has a book reply. */
  struct game_t original = g;
  clear_hash_table();
  search_reset_heuristics();
  struct search_progress progress = {0};
  struct search_limits_t limits = {
    .threads = 1, .max_nodes = 800, .max_depth = 5, .progress = &progress,
    .history = hist, .history_len = 3,
  };
  struct search_info_t info;
  struct move_t best;
  bool partial = false;
  for (int i = 0; i < 1000; i++) {
    int depth = progress.depth;
    think(&g, &best, &limits, &info);
    CHECK(info.depth >= depth && game_is_move_valid(&g, &best));
    CHECK(g.hash == original.hash && g.board.red == original.board.red &&
          g.board.green == original.board.green);
    partial |= progress.completed > 0;
    if (!info.timed_out) break;
  }
  CHECK(partial && !progress.completed && info.depth == 5);
  clear_hash_table();
  search_reset_heuristics();
  limits.progress = NULL;
  limits.max_nodes = 0;
  struct move_t uninterrupted;
  CHECK(think(&g, &uninterrupted, &limits, NULL) == info.score);
  CHECK(uninterrupted.src == best.src && uninterrupted.dst == best.dst);
}

static void test_book(void) {
  struct game_t g;
  init_game(&g);
  uint64_t hist[MAX_PLY], other[MAX_PLY];
  visit(g, g, hist, other, 0);
  CHECK(hits[0] == 1 && hits[1] == 14 && hits[2] == 196);
  printf("Book paths by ply:");
  for (int i = 0; i < MAX_PLY && hits[i]; ++i) printf(" %d", hits[i]);
  puts("");

  struct ai_player ai = {.move_ms = 30, .ponder_ms = 0, .use_book = true};
  struct ai_reply reply;
  struct book_move move;
  CHECK(ai_position(&ai, &g, NULL, 0, true));
  CHECK(!ai.job);
  for (int i = 0; i < 10; ++i) {
    CHECK(opening_lookup(&g, hist, i, 0, &move));
    CHECK(ai_position(&ai, &g, hist, i, false));
    CHECK(ai_poll(&ai, &reply));
    CHECK(reply.source == MOVE_BOOK && reply.info.nodes == 0 && reply.info.depth == move.depth);
    CHECK(reply.move.src == move.move.src && reply.move.dst == move.move.dst);
    CHECK(!ai_poll(&ai, &reply));
    if (i > 0) {
      uint64_t saved = hist[i - 1];
      hist[i - 1] = g.hash;
      CHECK(!opening_lookup(&g, hist, i, 0, &move));
      hist[i - 1] = saved;
    }
    hist[i] = g.hash;
    game_apply_move(&g, &reply.move);
  }
  CHECK(!opening_lookup(&g, hist, 10, 0, &move));
  ai_stop(&ai);
}

static void pause_ms(int ms) {
  struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

static struct move_t prediction(struct ai_player *ai) {
  struct move_t move;
  for (int i = 0; i < 2000; ++i) {
    if (ai_prediction(ai, &move)) return move;
    pause_ms(1);
  }
  CHECK(false);
  return (struct move_t){-1, -1};
}

static struct ai_reply wait_reply(struct ai_player *ai) {
  struct ai_reply r;
  for (int i = 0; i < 2000; ++i) {
    if (ai_poll(ai, &r)) return r;
    pause_ms(1);
  }
  CHECK(false);
  return (struct ai_reply){0};
}

static void test_leaving_book(void) {
  struct ai_player ai = {.threads = 2, .move_ms = 60, .ponder_ms = 5000, .use_book = true};
  struct game_t g;
  init_game(&g);
  uint64_t hist[10];
  struct book_move book;
  for (int i = 0; i < 9; ++i) {
    CHECK(opening_lookup(&g, hist, i, 0, &book));
    hist[i] = g.hash;
    game_apply_move(&g, &book.move);
  }
  CHECK(opening_lookup(&g, hist, 9, 0, &book));
  CHECK(ai_position(&ai, &g, hist, 9, true));
  struct move_t move = prediction(&ai);
  CHECK(move.src == book.move.src && move.dst == book.move.dst);
  hist[9] = g.hash;
  game_apply_move(&g, &move);
  CHECK(ai_position(&ai, &g, hist, 10, false));
  struct ai_reply reply = wait_reply(&ai);
  CHECK(reply.source == MOVE_PONDER && game_is_move_valid(&g, &reply.move));
}

static void test_ponder(int threads, bool hit, bool finished, bool change_history) {
  struct game_t g;
  init_game(&g);
  uint64_t history[] = {g.hash};
  struct ai_player ai = {.threads = threads, .move_ms = 50,
                          .ponder_ms = finished ? 30 : 5000};
  clear_hash_table();
  struct move_t hint = {53, 52};
  record_hash(g.hash, 0, 6, HASH_EXACT, 0, &hint);
  CHECK(ai_position(&ai, &g, NULL, 0, true));
  struct move_t guess = prediction(&ai);
  CHECK(guess.src == hint.src && guess.dst == hint.dst);
  if (!finished) CHECK(ai_pondering(&ai));
  struct ai_reply reply;
  pause_ms(finished ? 100 : 5);
  CHECK(!ai_poll(&ai, &reply));  /* Never move for the human. */
  CHECK(g.hash == history[0] && g.board.red == INITIAL_RED);

  struct move_t actual = hit ? guess : (struct move_t){53, 44};
  game_apply_move(&g, &actual);
  if (change_history) history[0] ^= 1;
  CHECK(ai_position(&ai, &g, history, 1, false));
  CHECK(!ai_pondering(&ai));
  reply = wait_reply(&ai);
  CHECK(reply.source == (hit && !change_history ? MOVE_PONDER : MOVE_SEARCH));
  CHECK(reply.info.depth >= 1 && game_is_move_valid(&g, &reply.move));
  CHECK(!ai.job && !ai_poll(&ai, &reply));
  ai_stop(&ai);
}

static void test_reset(void) {
  struct game_t g;
  init_game(&g);
  struct ai_player ai = {.threads = 2, .move_ms = 5000, .ponder_ms = 5000};
  for (int i = 0; i < 10; ++i) {
    CHECK(ai_position(&ai, &g, NULL, 0, true));
    CHECK(ai_position(&ai, &g, NULL, 0, false));
    ai_stop(&ai);
    CHECK(!ai.job);
  }
  clear_hash_table();
  CHECK(ai_position(&ai, &g, NULL, 0, true));
  struct move_t move = prediction(&ai); /* No TT hint, use the short search. */
  CHECK(game_is_move_valid(&g, &move));
  uint64_t draw[] = {g.hash, g.hash};
  CHECK(ai_position(&ai, &g, draw, 2, false));
  CHECK(!ai.job);
}

/* Exhaust all human choices, branching on both AI replies where available.
 * Count full paths (including reflections), not just unique book keys. */
static void check_coverage(struct game_t g, uint64_t *hist, int ply, int human,
                           unsigned counts[3]) {
  for (int i = 0; i < ply; ++i) if (hist[i] == g.hash) return;
  hist[ply] = g.hash;
  if (g.turn == (enum color_t)human) {
    struct move_t moves[MAX_MOVES];
    int n = gen_moves(&g.board, human ? g.board.green : g.board.red, moves, MAX_MOVES);
    for (int i = 0; i < n; ++i) {
      struct game_t child = g;
      game_apply_move(&child, &moves[i]);
      check_coverage(child, hist, ply + 1, human, counts);
    }
    return;
  }
  struct book_move best, move;
  CHECK(opening_lookup(&g, hist, ply, 0, &best));
  int turn = (ply + 1 - human) / 2;
  if (turn > 0) counts[turn - 1]++;
  if (turn == 3) return;
  for (unsigned seed = 0; seed < (ply < 3 ? 64 : 1); ++seed) {
    CHECK(opening_lookup(&g, hist, ply, seed, &move));
    if (seed && move.move.src == best.move.src && move.move.dst == best.move.dst) continue;
    struct game_t child = g;
    game_apply_move(&child, &move.move);
    check_coverage(child, hist, ply + 1, human, counts);
    if (seed) break;
  }
}

int main(int argc, char **argv) {
  init_zobrist();
  if (argc == 2 && !strcmp(argv[1], "--expanded")) {
    struct game_t start;
    init_game(&start);
    for (int human = 0; human < 2; ++human) {
      unsigned counts[3] = {0};
      uint64_t hist[8];
      check_coverage(start, hist, 0, human, counts);
      printf("Human %s: %u / %u / %u paths covered\n", human ? "green" : "red",
             counts[0], counts[1], counts[2]);
    }
    return 0;
  }
  test_book();
  test_weights();
  test_slices();
  for (unsigned seed = 0; seed < 64; ++seed) test_book_lines(seed);
  test_leaving_book();
  test_ponder(1, true, false, false);
  test_ponder(3, true, false, false);
  test_ponder(2, true, true, false);
  test_ponder(2, false, false, false);
  test_ponder(1, true, false, true);
  test_reset();
  puts("ok");
  return 0;
}
