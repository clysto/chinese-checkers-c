#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../src/checkers.h"
#include "../src/search.h"

#define SAMPLE_CAP 32
#define GEN_PLIES 180
#define WEIGHT_CAP 400
#define SCALAR_CAP 32

struct __attribute__((packed)) data_header {
  char magic[8];
  int32_t version;
  int32_t samples;
  int32_t games;
  int32_t features;
  int32_t phase_max;
  int32_t nodes;
  int32_t decisive;
  int32_t draws;
  int32_t reps;
  int32_t caps;
  int32_t total_plies;
  int32_t depth_sum;
  int32_t searched;
  uint64_t seed;
};

struct __attribute__((packed)) part_header {
  int32_t samples;
  int32_t games;
  int32_t decisive;
  int32_t draws;
  int32_t reps;
  int32_t caps;
  int32_t plies;
  int32_t depth_sum;
  int32_t searched;
};

struct __attribute__((packed)) rec {
  int16_t diff[EVAL_FEATURE_COUNT];
  int16_t phase;
  int16_t seq;
  int16_t game_id;
  int8_t result;
};

struct sample {
  int16_t diff[EVAL_FEATURE_COUNT];
  int16_t phase;
  int16_t game_id;
  float result;
  uint8_t train;
};

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint64_t rng_next(uint64_t *state) {
  uint64_t x = *state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  *state = x ? x : 0x9E3779B97F4A7C15ULL;
  return *state;
}

static int pick_opening(struct game_t *game, uint64_t *rng, struct move_t *out) {
  struct move_t buf[MAX_MOVES];
  struct move_t keep[MAX_MOVES];
  uint128_t from = game->turn == PIECE_RED ? game->board.red : game->board.green;
  int n = gen_moves(&game->board, from, buf, MAX_MOVES);
  if (n <= 0) {
    return 0;
  }
  int kept = 0;
  for (int i = 0; i < n; i++) {
    if (forward_distance(game->turn, buf[i].src, buf[i].dst) >= 0) {
      keep[kept++] = buf[i];
    }
  }
  struct move_t *pool = kept > 0 ? keep : buf;
  int choices = kept > 0 ? kept : n;
  *out = pool[rng_next(rng) % (uint64_t)choices];
  return 1;
}

struct saved_pos {
  struct board_t board;
  enum color_t turn;
  uint64_t hash;
};

static int emit_sample(struct rec *row, const struct saved_pos *pos, int game_id, int result,
                        int seq) {
  struct game_t sample;
  memset(&sample, 0, sizeof(sample));
  sample.board = pos->board;
  sample.turn = pos->turn;
  sample.hash = pos->hash;
  if (is_game_over(&sample)) {
    return 0;
  }
  int diff[EVAL_FEATURE_COUNT];
  int phase = 0;
  cc_eval_diff(&sample, diff, &phase);
  memset(row, 0, sizeof(*row));
  for (int f = 0; f < EVAL_FEATURE_COUNT; f++) {
    int value = diff[f];
    if (value > 32767) {
      value = 32767;
    }
    if (value < -32768) {
      value = -32768;
    }
    row->diff[f] = (int16_t)value;
  }
  row->phase = (int16_t)phase;
  row->seq = (int16_t)seq;
  row->game_id = (int16_t)game_id;
  row->result = (int8_t)result;
  return 1;
}

static int play_one(int game_id, int nodes, uint64_t seed, struct rec *out, int cap, int *plies_out,
                    int *result_out, int *how_out, int *depth_out, int *searched_out) {
  clear_hash_table();
  search_reset_heuristics();
  struct game_t game;
  init_game(&game);
  uint64_t rng = seed ^ (0xD1B54A32D192ED03ULL * (uint64_t)(game_id + 1));
  int opening = 2 + (int)(rng_next(&rng) % 3);

  struct saved_pos pos[GEN_PLIES];
  int npos = 0;
  uint64_t hist[GEN_PLIES];
  int hist_len = 0;
  int ply = 0;
  int result = 0;
  int how = 0; /* 1 terminal, 2 repetition, 3 cap, 4 forfeit */
  int depth_sum = 0;
  int searched = 0;

  while (ply < GEN_PLIES && !is_game_over(&game)) {
    if (game_threefold(hist, hist_len, game.hash)) {
      how = 2;
      break;
    }
    if (npos < GEN_PLIES) {
      pos[npos].board = game.board;
      pos[npos].turn = game.turn;
      pos[npos].hash = game.hash;
      npos++;
    }
    struct move_t move = {-1, -1};
    int ok = 0;
    if (ply < opening) {
      ok = pick_opening(&game, &rng, &move);
    } else {
      struct search_limits_t lim;
      memset(&lim, 0, sizeof(lim));
      lim.max_nodes = (uint64_t)nodes;
      lim.max_depth = 8;
      lim.threads = 1;
      lim.history = hist;
      lim.history_len = hist_len;
      struct search_info_t info;
      memset(&info, 0, sizeof(info));
      think(&game, &move, &lim, &info);
      ok = game_is_move_valid(&game, &move);
      if (ok) {
        depth_sum += info.depth;
        searched++;
      }
    }
    if (!ok) {
      result = game.turn == PIECE_RED ? -1 : 1;
      how = 4;
      break;
    }
    if (hist_len < GEN_PLIES) {
      hist[hist_len++] = game.hash;
    }
    game_apply_move(&game, &move);
    ply++;
  }
  if (how == 0 && is_game_over(&game)) {
    result = game.board.red == INITIAL_GREEN ? 1 : -1;
    how = 1;
  } else if (how == 0) {
    how = 3;
  }
  *plies_out = ply;
  *result_out = result;
  *how_out = how;
  *depth_out = depth_sum;
  *searched_out = searched;

  int begin = opening;
  if (begin > npos) {
    begin = npos;
  }
  int phases[GEN_PLIES];
  int order[GEN_PLIES];
  int usable = 0;
  for (int i = begin; i < npos; i++) {
    struct game_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.board = pos[i].board;
    sample.turn = pos[i].turn;
    sample.hash = pos[i].hash;
    if (is_game_over(&sample)) {
      continue;
    }
    int diff[EVAL_FEATURE_COUNT];
    int phase = 0;
    cc_eval_diff(&sample, diff, &phase);
    phases[usable] = phase;
    order[usable] = i;
    usable++;
  }
  int band[4][GEN_PLIES];
  int band_n[4] = {0, 0, 0, 0};
  for (int i = 0; i < usable; i++) {
    int b = phases[i] * 4 / (EVAL_PHASE_MAX + 1);
    if (b < 0) {
      b = 0;
    }
    if (b > 3) {
      b = 3;
    }
    band[b][band_n[b]++] = order[i];
  }
  int picked[SAMPLE_CAP];
  int npicked = 0;
  int want[4];
  int extra = 0;
  for (int b = 0; b < 4; b++) {
    want[b] = SAMPLE_CAP / 4;
    if (band_n[b] < want[b]) {
      extra += want[b] - band_n[b];
      want[b] = band_n[b];
    }
  }
  while (extra > 0) {
    int progressed = 0;
    for (int b = 0; b < 4 && extra > 0; b++) {
      if (want[b] < band_n[b]) {
        want[b]++;
        extra--;
        progressed = 1;
      }
    }
    if (!progressed) {
      break;
    }
  }
  for (int b = 0; b < 4; b++) {
    if (want[b] <= 0) {
      continue;
    }
    if (want[b] >= band_n[b]) {
      for (int i = 0; i < band_n[b] && npicked < SAMPLE_CAP; i++) {
        picked[npicked++] = band[b][i];
      }
      continue;
    }
    for (int k = 0; k < want[b] && npicked < SAMPLE_CAP; k++) {
      int idx = want[b] == 1 ? 0 : k * (band_n[b] - 1) / (want[b] - 1);
      picked[npicked++] = band[b][idx];
    }
  }
  for (int i = 1; i < npicked; i++) {
    int key = picked[i];
    int j = i;
    while (j > 0 && picked[j - 1] > key) {
      picked[j] = picked[j - 1];
      j--;
    }
    picked[j] = key;
  }
  int written = 0;
  int prev = -1;
  for (int i = 0; i < npicked && written < cap; i++) {
    if (picked[i] == prev) {
      continue;
    }
    prev = picked[i];
    if (emit_sample(&out[written], &pos[picked[i]], game_id, result, written)) {
      written++;
    }
  }
  return written;
}

static void play_range(int begin, int end, int nodes, uint64_t seed, const char *path) {
  int games = end - begin;
  if (games < 0) {
    games = 0;
  }
  int cap = games * SAMPLE_CAP;
  struct rec *rows = NULL;
  if (cap > 0) {
    rows = calloc((size_t)cap, sizeof(*rows));
    if (rows == NULL) {
      fprintf(stderr, "out of memory\n");
      _exit(1);
    }
  }
  struct part_header part;
  memset(&part, 0, sizeof(part));
  part.games = games;
  int cursor = 0;
  for (int g = begin; g < end; g++) {
    int plies = 0;
    int result = 0;
    int how = 0;
    int depth = 0;
    int searched = 0;
    int produced = play_one(g, nodes, seed, rows + cursor, cap - cursor, &plies, &result, &how,
                            &depth, &searched);
    cursor += produced;
    part.samples = cursor;
    part.plies += plies;
    part.depth_sum += depth;
    part.searched += searched;
    if (how == 1 || how == 4) {
      part.decisive++;
    } else if (how == 2) {
      part.draws++;
      part.reps++;
    } else {
      part.draws++;
      part.caps++;
    }
    if (((g - begin) % 10) == 0 || g + 1 == end) {
      printf("  worker %d  game %d/%d  plies %d  %s\n", begin, g + 1, end, plies,
             how == 1 ? "mate" : how == 2 ? "rep" : how == 4 ? "forfeit" : "cap");
      fflush(stdout);
    }
  }
  FILE *out = fopen(path, "wb");
  if (out == NULL) {
    fprintf(stderr, "cannot write %s\n", path);
    _exit(1);
  }
  if (fwrite(&part, sizeof(part), 1, out) != 1 ||
      (cursor > 0 && fwrite(rows, sizeof(struct rec), (size_t)cursor, out) != (size_t)cursor)) {
    fprintf(stderr, "short write %s\n", path);
    _exit(1);
  }
  fclose(out);
  free(rows);
  _exit(0);
}

static int cmp_rec(const void *va, const void *vb) {
  const struct rec *a = va;
  const struct rec *b = vb;
  if (a->game_id != b->game_id) {
    return a->game_id < b->game_id ? -1 : 1;
  }
  if (a->seq != b->seq) {
    return a->seq < b->seq ? -1 : 1;
  }
  return 0;
}

static int generate_cmd(int argc, char **argv) {
  int games = argc > 2 ? atoi(argv[2]) : 1200;
  int threads = argc > 3 ? atoi(argv[3]) : 4;
  uint64_t seed = argc > 4 ? strtoull(argv[4], NULL, 10) : 1;
  int nodes = argc > 5 ? atoi(argv[5]) : 4000;
  const char *path = argc > 6 ? argv[6] : "tune_data.bin";
  if (games < 1) {
    games = 1;
  }
  if (games > 20000) {
    games = 20000;
  }
  if (threads < 1) {
    threads = 1;
  }
  if (threads > games) {
    threads = games;
  }
  if (threads > 8) {
    threads = 8;
  }
  if (nodes < 200) {
    nodes = 200;
  }
  if (seed == 0) {
    seed = 1;
  }
  printf("Self-play dataset\n");
  printf("Reproduce: ./checkers_tuner generate %d %d %llu %d %s\n", games, threads,
         (unsigned long long)seed, nodes, path);
  printf("  %d games, %d processes, %d nodes/move, 2-4 random forward opening plies, cap %d\n",
         games, threads, nodes, GEN_PLIES);
  fflush(stdout);
  init_zobrist();
  int64_t t0 = now_ms();
  pid_t pids[8];
  char parts[8][512];
  for (int w = 0; w < threads; w++) {
    int begin = w * games / threads;
    int end = (w + 1) * games / threads;
    snprintf(parts[w], sizeof(parts[w]), "%s.part%d", path, w);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
      fprintf(stderr, "fork failed: %s\n", strerror(errno));
      return 1;
    }
    if (pid == 0) {
      play_range(begin, end, nodes, seed, parts[w]);
    }
    pids[w] = pid;
  }
  int failed = 0;
  for (int w = 0; w < threads; w++) {
    int status = 0;
    if (waitpid(pids[w], &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      fprintf(stderr, "worker %d failed\n", w);
      failed = 1;
    }
  }
  if (failed) {
    return 1;
  }

  struct rec *all = NULL;
  int nall = 0;
  int cap = games * SAMPLE_CAP;
  all = calloc((size_t)cap, sizeof(*all));
  if (all == NULL) {
    fprintf(stderr, "out of memory\n");
    return 1;
  }
  struct data_header header;
  memset(&header, 0, sizeof(header));
  memcpy(header.magic, "CCTUNE01", 8);
  header.version = 1;
  header.games = games;
  header.features = EVAL_FEATURE_COUNT;
  header.phase_max = EVAL_PHASE_MAX;
  header.nodes = nodes;
  header.seed = seed;
  for (int w = 0; w < threads; w++) {
    FILE *in = fopen(parts[w], "rb");
    if (in == NULL) {
      fprintf(stderr, "missing %s\n", parts[w]);
      free(all);
      return 1;
    }
    struct part_header part;
    if (fread(&part, sizeof(part), 1, in) != 1) {
      fprintf(stderr, "bad part %s\n", parts[w]);
      fclose(in);
      free(all);
      return 1;
    }
    if (part.samples < 0 || nall + part.samples > cap) {
      fprintf(stderr, "part overflow\n");
      fclose(in);
      free(all);
      return 1;
    }
    if (part.samples > 0 &&
        fread(all + nall, sizeof(struct rec), (size_t)part.samples, in) != (size_t)part.samples) {
      fprintf(stderr, "short part %s\n", parts[w]);
      fclose(in);
      free(all);
      return 1;
    }
    fclose(in);
    remove(parts[w]);
    nall += part.samples;
    header.decisive += part.decisive;
    header.draws += part.draws;
    header.reps += part.reps;
    header.caps += part.caps;
    header.total_plies += part.plies;
    header.depth_sum += part.depth_sum;
    header.searched += part.searched;
  }
  qsort(all, (size_t)nall, sizeof(struct rec), cmp_rec);
  header.samples = nall;
  FILE *out = fopen(path, "wb");
  if (out == NULL || fwrite(&header, sizeof(header), 1, out) != 1 ||
      (nall > 0 && fwrite(all, sizeof(struct rec), (size_t)nall, out) != (size_t)nall)) {
    fprintf(stderr, "cannot write %s\n", path);
    free(all);
    return 1;
  }
  fclose(out);

  int buckets[8] = {0};
  int reds = 0, greens = 0, draw_s = 0;
  for (int i = 0; i < nall; i++) {
    int b = (int)all[i].phase * 8 / (EVAL_PHASE_MAX + 1);
    if (b < 0) {
      b = 0;
    }
    if (b > 7) {
      b = 7;
    }
    buckets[b]++;
    if (all[i].result > 0) {
      reds++;
    } else if (all[i].result < 0) {
      greens++;
    } else {
      draw_s++;
    }
  }
  double secs = (double)(now_ms() - t0) / 1000.0;
  printf("Games %d  decisive %d  draws %d (rep %d, cap %d)  avg plies %.1f  avg depth %.2f\n", games,
         header.decisive, header.draws, header.reps, header.caps,
         games ? (double)header.total_plies / (double)games : 0.0,
         header.searched ? (double)header.depth_sum / (double)header.searched : 0.0);
  printf("Samples %d  red-win %d  draw %d  green-win %d\n", nall, reds, draw_s, greens);
  printf("Phase buckets:");
  for (int i = 0; i < 8; i++) {
    printf(" %d", buckets[i]);
  }
  printf("\nWrote %s in %.1f s\n", path, secs);
  free(all);
  return 0;
}

static struct sample *load_samples(const char *path, int *n_out, struct data_header *header_out) {
  FILE *in = fopen(path, "rb");
  if (in == NULL) {
    fprintf(stderr, "cannot read %s\n", path);
    return NULL;
  }
  struct data_header header;
  if (fread(&header, sizeof(header), 1, in) != 1 || memcmp(header.magic, "CCTUNE01", 8) != 0) {
    fprintf(stderr, "bad dataset %s\n", path);
    fclose(in);
    return NULL;
  }
  if (header.features != EVAL_FEATURE_COUNT || header.phase_max != EVAL_PHASE_MAX ||
      header.samples < 1) {
    fprintf(stderr, "dataset does not match this eval (%d features, %d samples)\n",
            header.features, header.samples);
    fclose(in);
    return NULL;
  }
  struct rec *rows = calloc((size_t)header.samples, sizeof(*rows));
  struct sample *samples = calloc((size_t)header.samples, sizeof(*samples));
  if (rows == NULL || samples == NULL ||
      fread(rows, sizeof(struct rec), (size_t)header.samples, in) != (size_t)header.samples) {
    fprintf(stderr, "short dataset\n");
    free(rows);
    free(samples);
    fclose(in);
    return NULL;
  }
  fclose(in);
  for (int i = 0; i < header.samples; i++) {
    memcpy(samples[i].diff, rows[i].diff, sizeof(samples[i].diff));
    samples[i].phase = rows[i].phase;
    samples[i].game_id = rows[i].game_id;
    samples[i].result = rows[i].result > 0 ? 1.0f : rows[i].result < 0 ? 0.0f : 0.5f;
    samples[i].train = ((rows[i].game_id % 5) != 0);
  }
  free(rows);
  *n_out = header.samples;
  *header_out = header;
  return samples;
}

static double sigmoid(double x) {
  if (x > 30.0) {
    return 1.0;
  }
  if (x < -30.0) {
    return 0.0;
  }
  return 1.0 / (1.0 + exp(-x));
}

static int score_of(int64_t mg_acc, int64_t eg_acc, int phase) {
  if (phase < 0) {
    phase = 0;
  }
  if (phase > EVAL_PHASE_MAX) {
    phase = EVAL_PHASE_MAX;
  }
  int64_t mixed = mg_acc * (int64_t)(EVAL_PHASE_MAX - phase) + eg_acc * (int64_t)phase;
  return (int)(mixed / (int64_t)EVAL_PHASE_MAX);
}

static void recompute_acc(const struct sample *samples, int n, const int *mg, const int *eg,
                          int64_t *mg_acc, int64_t *eg_acc) {
  for (int s = 0; s < n; s++) {
    int64_t a = 0;
    int64_t b = 0;
    for (int i = 0; i < EVAL_FEATURE_COUNT; i++) {
      a += (int64_t)samples[s].diff[i] * (int64_t)mg[i];
      b += (int64_t)samples[s].diff[i] * (int64_t)eg[i];
    }
    mg_acc[s] = a;
    eg_acc[s] = b;
  }
}

static int scores_match(const struct sample *samples, int n, const int *mg, const int *eg,
                        const int64_t *mg_acc, const int64_t *eg_acc) {
  int check = n < 64 ? n : 64;
  for (int s = 0; s < check; s++) {
    int diff[EVAL_FEATURE_COUNT];
    for (int i = 0; i < EVAL_FEATURE_COUNT; i++) {
      diff[i] = samples[s].diff[i];
    }
    int got = score_of(mg_acc[s], eg_acc[s], samples[s].phase);
    int expect = cc_eval_combine(diff, samples[s].phase, mg, eg);
    if (got != expect) {
      fprintf(stderr, "score mismatch sample %d got %d expect %d\n", s, got, expect);
      return 0;
    }
  }
  return 1;
}

static double mse_of(const struct sample *samples, int n, const int64_t *mg_acc, const int64_t *eg_acc,
                     double k, int want_train) {
  double se = 0.0;
  int count = 0;
  for (int s = 0; s < n; s++) {
    if ((int)samples[s].train != want_train) {
      continue;
    }
    double pred = sigmoid(k * (double)score_of(mg_acc[s], eg_acc[s], samples[s].phase));
    double err = pred - (double)samples[s].result;
    se += err * err;
    count++;
  }
  return count ? se / (double)count : 0.0;
}

static double l2_of(const int *mg, const int *eg, const int *anchor_mg, const int *anchor_eg) {
  double sum = 0.0;
  int n = 0;
  for (int i = 0; i < EVAL_FEATURE_COUNT; i++) {
    double d1 = (double)mg[i] - (double)anchor_mg[i];
    double d2 = (double)eg[i] - (double)anchor_eg[i];
    sum += d1 * d1 + d2 * d2;
    n += 2;
  }
  return n ? sum / (double)n : 0.0;
}

static double fit_k(const struct sample *samples, int n, const int64_t *mg_acc, const int64_t *eg_acc) {
  double best_k = 0.01;
  double best = 1e300;
  for (int i = 0; i <= 40; i++) {
    double k = exp(log(1e-4) + (log(0.2) - log(1e-4)) * (double)i / 40.0);
    double loss = mse_of(samples, n, mg_acc, eg_acc, k, 1);
    if (loss < best) {
      best = loss;
      best_k = k;
    }
  }
  double step = 1.08;
  for (int iter = 0; iter < 16; iter++) {
    int improved = 0;
    for (int dir = -1; dir <= 1; dir += 2) {
      double k = best_k * pow(step, dir);
      if (k < 1e-6 || k > 1.0) {
        continue;
      }
      double loss = mse_of(samples, n, mg_acc, eg_acc, k, 1);
      if (loss < best) {
        best = loss;
        best_k = k;
        improved = 1;
      }
    }
    if (!improved) {
      step = 1.0 + (step - 1.0) * 0.5;
      if (step < 1.005) {
        break;
      }
    }
  }
  return best_k;
}

static void nudge(struct sample *samples, int n, int *mg, int *eg, int64_t *mg_acc, int64_t *eg_acc,
                  int which, int index, int delta) {
  if (delta == 0) {
    return;
  }
  if (which == 0) {
    mg[index] += delta;
  } else {
    eg[index] += delta;
  }
  for (int s = 0; s < n; s++) {
    int64_t add = (int64_t)samples[s].diff[index] * (int64_t)delta;
    if (which == 0) {
      mg_acc[s] += add;
    } else {
      eg_acc[s] += add;
    }
  }
}

static int optimize_range(struct sample *samples, int n, int *mg, int *eg, int64_t *mg_acc,
                          int64_t *eg_acc, const int *anchor_mg, const int *anchor_eg, double *k,
                          double lambda, int begin, int end) {
  int improved_params = 0;
  int steps[4] = {1, 3, 8, 20};
  for (int which = 0; which < 2; which++) {
    for (int index = begin; index < end; index++) {
      double base = mse_of(samples, n, mg_acc, eg_acc, *k, 1) +
                    lambda * l2_of(mg, eg, anchor_mg, anchor_eg);
      int best_delta = 0;
      double best_loss = base;
      int *slot = which == 0 ? &mg[index] : &eg[index];
      int original = *slot;
      int cap = index < EVAL_PST_COUNT ? WEIGHT_CAP : SCALAR_CAP;
      for (int s = 0; s < 4; s++) {
        for (int dir = -1; dir <= 1; dir += 2) {
          int delta = dir * steps[s];
          int next = original + delta;
          if (next < -cap || next > cap) {
            continue;
          }
          nudge(samples, n, mg, eg, mg_acc, eg_acc, which, index, delta);
          double loss = mse_of(samples, n, mg_acc, eg_acc, *k, 1) +
                        lambda * l2_of(mg, eg, anchor_mg, anchor_eg);
          nudge(samples, n, mg, eg, mg_acc, eg_acc, which, index, -delta);
          if (loss + 1e-12 < best_loss) {
            best_loss = loss;
            best_delta = delta;
          }
        }
      }
      if (best_delta == 0) {
        continue;
      }
      nudge(samples, n, mg, eg, mg_acc, eg_acc, which, index, best_delta);
      int walked = best_delta;
      int step = best_delta > 0 ? best_delta : -best_delta;
      int dir = best_delta > 0 ? 1 : -1;
      for (int extra = 0; extra < 8; extra++) {
        int next = *slot + dir * step;
        if (next < -cap || next > cap) {
          break;
        }
        nudge(samples, n, mg, eg, mg_acc, eg_acc, which, index, dir * step);
        double loss = mse_of(samples, n, mg_acc, eg_acc, *k, 1) +
                      lambda * l2_of(mg, eg, anchor_mg, anchor_eg);
        if (loss + 1e-12 < best_loss) {
          best_loss = loss;
          walked += dir * step;
        } else {
          nudge(samples, n, mg, eg, mg_acc, eg_acc, which, index, -dir * step);
          break;
        }
      }
      if (walked != 0) {
        improved_params++;
      }
    }
  }
  *k = fit_k(samples, n, mg_acc, eg_acc);
  return improved_params;
}

static void copy_weights(int *dst, const int *src) {
  memcpy(dst, src, sizeof(int) * EVAL_FEATURE_COUNT);
}

static void write_list(FILE *out, const char *name, const int *weights) {
  fprintf(out, "#define %s \\\n", name);
  for (int i = 0; i < EVAL_FEATURE_COUNT; i++) {
    int last = i + 1 == EVAL_FEATURE_COUNT;
    int end_line = (i % 9) == 8;
    if ((i % 9) == 0) {
      fputs("  ", out);
    }
    fprintf(out, "%d%s", weights[i], last ? "\n\n" : end_line ? ", \\\n" : ", ");
  }
}

static int write_header(const char *path, const int *mg, const int *eg, const char *meta) {
  FILE *out = fopen(path, "w");
  if (out == NULL) {
    fprintf(stderr, "cannot write %s\n", path);
    return 0;
  }
  fputs("#ifndef EVAL_WEIGHTS_H\n#define EVAL_WEIGHTS_H\n\n", out);
  fputs("/* Tuned tapered evaluation. INIT is classic 3 * SCORE_TABLE plus\n", out);
  fputs(" * forward-move weight 1. The tuner rewrites EVAL_W_MG_LIST and\n", out);
  fputs(" * EVAL_W_EG_LIST. */\n\n", out);
  fprintf(out, "#define EVAL_PST_COUNT %d\n", EVAL_PST_COUNT);
  fprintf(out, "#define EVAL_FT_MOBILITY %d\n", EVAL_FT_MOBILITY);
  fprintf(out, "#define EVAL_FT_ADVANCE %d\n", EVAL_FT_ADVANCE);
  fprintf(out, "#define EVAL_FT_LAG1 %d\n", EVAL_FT_LAG1);
  fprintf(out, "#define EVAL_FT_LAG2 %d\n", EVAL_FT_LAG2);
  fprintf(out, "#define EVAL_FT_GOAL %d\n", EVAL_FT_GOAL);
  fprintf(out, "#define EVAL_FT_HOME %d\n", EVAL_FT_HOME);
  fprintf(out, "#define EVAL_FT_CONN %d\n", EVAL_FT_CONN);
  fprintf(out, "#define EVAL_FT_PROG %d\n", EVAL_FT_PROG);
  fprintf(out, "#define EVAL_FT_TEMPO %d\n", EVAL_FT_TEMPO);
  fprintf(out, "#define EVAL_FT_PARITY %d\n", EVAL_FT_PARITY);
  fprintf(out, "#define EVAL_FT_DETOUR %d\n", EVAL_FT_DETOUR);
  fprintf(out, "#define EVAL_FT_ENTRIES %d\n", EVAL_FT_ENTRIES);
  fprintf(out, "#define EVAL_FT_TRAIL_JUMP %d\n", EVAL_FT_TRAIL_JUMP);
  fprintf(out, "#define EVAL_FT_STRANDED %d\n", EVAL_FT_STRANDED);
  fprintf(out, "#define EVAL_FEATURE_COUNT %d\n", EVAL_FEATURE_COUNT);
  fprintf(out, "#define EVAL_PHASE_MAX %d\n\n", EVAL_PHASE_MAX);
  write_list(out, "EVAL_W_MG_INIT_LIST", EVAL_W_MG_INIT);
  write_list(out, "EVAL_W_EG_INIT_LIST", EVAL_W_EG_INIT);
  write_list(out, "EVAL_W_MG_LIST", mg);
  write_list(out, "EVAL_W_EG_LIST", eg);
  fprintf(out, "/* %s */\n\n", meta);
  fputs("extern const int EVAL_W_MG[EVAL_FEATURE_COUNT];\n", out);
  fputs("extern const int EVAL_W_EG[EVAL_FEATURE_COUNT];\n", out);
  fputs("extern const int EVAL_W_MG_INIT[EVAL_FEATURE_COUNT];\n", out);
  fputs("extern const int EVAL_W_EG_INIT[EVAL_FEATURE_COUNT];\n\n", out);
  fputs("#endif\n", out);
  fclose(out);
  return 1;
}

static void report_scalars(const int *mg, const int *eg, const int *base_mg, const int *base_eg) {
  static const char *names[] = {"mobility", "advance", "lag1", "lag2", "goal",
                                "home", "conn", "prog", "tempo", "parity",
                                "detour", "entries", "trailJump", "stranded"};
  _Static_assert(sizeof(names) / sizeof(names[0]) == EVAL_FEATURE_COUNT - EVAL_FT_MOBILITY,
                 "missing feature name");
  printf("Scalar weights (mg/eg), delta from this run's start:\n");
  for (int i = 0; i < EVAL_FEATURE_COUNT - EVAL_FT_MOBILITY; i++) {
    int id = EVAL_FT_MOBILITY + i;
    printf("  %-8s  mg %4d (%+d)  eg %4d (%+d)\n", names[i], mg[id], mg[id] - base_mg[id], eg[id],
           eg[id] - base_eg[id]);
  }
  double pst = 0.0;
  for (int i = 0; i < EVAL_PST_COUNT; i++) {
    pst += fabs((double)mg[i] - (double)base_mg[i]) + fabs((double)eg[i] - (double)base_eg[i]);
  }
  printf("PST L1 delta from this run's start: %.0f\n", pst);
}

static int eval_cmd(int argc, char **argv) {
  const char *path = argc > 2 ? argv[2] : "tune_data.bin";
  int n = 0;
  struct data_header header;
  struct sample *samples = load_samples(path, &n, &header);
  if (samples == NULL) {
    return 1;
  }
  int64_t *mg_acc = calloc((size_t)n, sizeof(int64_t));
  int64_t *eg_acc = calloc((size_t)n, sizeof(int64_t));
  if (mg_acc == NULL || eg_acc == NULL) {
    fprintf(stderr, "out of memory\n");
    free(samples);
    return 1;
  }
  int mg[EVAL_FEATURE_COUNT];
  int eg[EVAL_FEATURE_COUNT];
  copy_weights(mg, EVAL_W_MG);
  copy_weights(eg, EVAL_W_EG);
  recompute_acc(samples, n, mg, eg, mg_acc, eg_acc);
  if (!scores_match(samples, n, mg, eg, mg_acc, eg_acc)) {
    free(mg_acc);
    free(eg_acc);
    free(samples);
    return 1;
  }
  double k = fit_k(samples, n, mg_acc, eg_acc);
  double train = mse_of(samples, n, mg_acc, eg_acc, k, 1);
  double val = mse_of(samples, n, mg_acc, eg_acc, k, 0);
  printf("Compiled tuned weights  K %.6f  train_mse %.6f  val_mse %.6f\n", k, train, val);
  copy_weights(mg, EVAL_W_MG_INIT);
  copy_weights(eg, EVAL_W_EG_INIT);
  recompute_acc(samples, n, mg, eg, mg_acc, eg_acc);
  k = fit_k(samples, n, mg_acc, eg_acc);
  train = mse_of(samples, n, mg_acc, eg_acc, k, 1);
  val = mse_of(samples, n, mg_acc, eg_acc, k, 0);
  printf("Classic init weights    K %.6f  train_mse %.6f  val_mse %.6f\n", k, train, val);
  printf("Samples %d  games %d  seed %llu  nodes %d\n", header.samples, header.games,
         (unsigned long long)header.seed, header.nodes);
  free(mg_acc);
  free(eg_acc);
  free(samples);
  return 0;
}

struct trial {
  int mg[EVAL_FEATURE_COUNT];
  int eg[EVAL_FEATURE_COUNT];
  double k;
  double lambda;
  double train_mse;
  double val_mse;
};

static int tune_cmd(int argc, char **argv) {
  const char *in_path = argc > 2 ? argv[2] : "tune_data.bin";
  const char *out_path = argc > 3 ? argv[3] : "src/eval_weights.h";
  int freeze_pst = 0;
  int from_init = 0;
  double only_lambda = -1.0;
  for (int i = 4; i < argc; i++) {
    if (strcmp(argv[i], "freeze-pst") == 0) {
      freeze_pst = 1;
    } else if (strcmp(argv[i], "from-init") == 0) {
      from_init = 1;
    } else if (strcmp(argv[i], "lambda") == 0 && i + 1 < argc) {
      only_lambda = atof(argv[++i]);
    }
  }
  int n = 0;
  struct data_header header;
  struct sample *samples = load_samples(in_path, &n, &header);
  if (samples == NULL) {
    return 1;
  }
  int ntrain = 0;
  int nval = 0;
  double train_result = 0.0;
  double val_result = 0.0;
  for (int i = 0; i < n; i++) {
    if (samples[i].train) {
      ntrain++;
      train_result += samples[i].result;
    } else {
      nval++;
      val_result += samples[i].result;
    }
  }
  if (ntrain < 10 || nval < 10) {
    fprintf(stderr, "need more samples (train %d val %d)\n", ntrain, nval);
    free(samples);
    return 1;
  }
  printf("Texel tune\n");
  printf("Reproduce: ./checkers_tuner tune %s %s%s%s", in_path, out_path,
         freeze_pst ? " freeze-pst" : "", from_init ? " from-init" : "");
  if (only_lambda >= 0.0) {
    printf(" lambda %g", only_lambda);
  }
  printf("\n");
  printf("Samples %d  train %d (mean %.3f)  val %d (mean %.3f)  games %d\n", n, ntrain,
         train_result / (double)ntrain, nval, val_result / (double)nval, header.games);
  printf("Split: game id %% 5 == 0 is validation. Loss is sigmoid MSE + L2 to the start weights.\n");
  fflush(stdout);

  int64_t *mg_acc = calloc((size_t)n, sizeof(int64_t));
  int64_t *eg_acc = calloc((size_t)n, sizeof(int64_t));
  if (mg_acc == NULL || eg_acc == NULL) {
    fprintf(stderr, "out of memory\n");
    free(samples);
    return 1;
  }
  int anchor_mg[EVAL_FEATURE_COUNT];
  int anchor_eg[EVAL_FEATURE_COUNT];
  if (from_init) {
    copy_weights(anchor_mg, EVAL_W_MG_INIT);
    copy_weights(anchor_eg, EVAL_W_EG_INIT);
  } else {
    copy_weights(anchor_mg, EVAL_W_MG);
    copy_weights(anchor_eg, EVAL_W_EG);
  }
  recompute_acc(samples, n, anchor_mg, anchor_eg, mg_acc, eg_acc);
  if (!scores_match(samples, n, anchor_mg, anchor_eg, mg_acc, eg_acc)) {
    free(mg_acc);
    free(eg_acc);
    free(samples);
    return 1;
  }
  double start_k = fit_k(samples, n, mg_acc, eg_acc);
  double start_train = mse_of(samples, n, mg_acc, eg_acc, start_k, 1);
  double start_val = mse_of(samples, n, mg_acc, eg_acc, start_k, 0);
  printf("Start weights  K %.6f  train_mse %.6f  val_mse %.6f\n", start_k, start_train, start_val);

  int init_mg[EVAL_FEATURE_COUNT];
  int init_eg[EVAL_FEATURE_COUNT];
  copy_weights(init_mg, EVAL_W_MG_INIT);
  copy_weights(init_eg, EVAL_W_EG_INIT);
  recompute_acc(samples, n, init_mg, init_eg, mg_acc, eg_acc);
  double init_k = fit_k(samples, n, mg_acc, eg_acc);
  double init_train = mse_of(samples, n, mg_acc, eg_acc, init_k, 1);
  double init_val = mse_of(samples, n, mg_acc, eg_acc, init_k, 0);
  printf("Classic init   K %.6f  train_mse %.6f  val_mse %.6f\n", init_k, init_train, init_val);
  fflush(stdout);

  double lambdas[5] = {0.0, 1e-6, 1e-5, 1e-4, 3e-4};
  int nlambda = 5;
  if (only_lambda >= 0.0) {
    lambdas[0] = only_lambda;
    nlambda = 1;
  }
  struct trial trials[5];
  int64_t t0 = now_ms();
  for (int t = 0; t < nlambda; t++) {
    struct trial *trial = &trials[t];
    memset(trial, 0, sizeof(*trial));
    copy_weights(trial->mg, anchor_mg);
    copy_weights(trial->eg, anchor_eg);
    trial->lambda = lambdas[t];
    recompute_acc(samples, n, trial->mg, trial->eg, mg_acc, eg_acc);
    trial->k = fit_k(samples, n, mg_acc, eg_acc);
    int scalar_begin = EVAL_PST_COUNT;
    for (int pass = 0; pass < 4; pass++) {
      int moved = optimize_range(samples, n, trial->mg, trial->eg, mg_acc, eg_acc, anchor_mg,
                                 anchor_eg, &trial->k, trial->lambda, scalar_begin,
                                 EVAL_FEATURE_COUNT);
      printf("  lambda %.1e  scalar pass %d  moved %d  K %.6f  train %.6f  val %.6f\n",
             trial->lambda, pass + 1, moved, trial->k,
             mse_of(samples, n, mg_acc, eg_acc, trial->k, 1),
             mse_of(samples, n, mg_acc, eg_acc, trial->k, 0));
      fflush(stdout);
      if (moved == 0) {
        break;
      }
    }
    if (!freeze_pst) {
      for (int pass = 0; pass < 4; pass++) {
        int moved = optimize_range(samples, n, trial->mg, trial->eg, mg_acc, eg_acc, anchor_mg,
                                   anchor_eg, &trial->k, trial->lambda, 0, EVAL_FEATURE_COUNT);
        printf("  lambda %.1e  full pass %d  moved %d  K %.6f  train %.6f  val %.6f\n",
               trial->lambda, pass + 1, moved, trial->k,
               mse_of(samples, n, mg_acc, eg_acc, trial->k, 1),
               mse_of(samples, n, mg_acc, eg_acc, trial->k, 0));
        fflush(stdout);
        if (moved == 0) {
          break;
        }
      }
    }
    trial->train_mse = mse_of(samples, n, mg_acc, eg_acc, trial->k, 1);
    trial->val_mse = mse_of(samples, n, mg_acc, eg_acc, trial->k, 0);
    printf("lambda %.1e  K %.6f  train_mse %.6f  val_mse %.6f\n", trial->lambda, trial->k,
           trial->train_mse, trial->val_mse);
    fflush(stdout);
  }

  double best_val = trials[0].val_mse;
  for (int t = 1; t < nlambda; t++) {
    if (trials[t].val_mse < best_val) {
      best_val = trials[t].val_mse;
    }
  }
  int chosen = 0;
  for (int t = 0; t < nlambda; t++) {
    if (trials[t].val_mse <= best_val + 0.0005 && trials[t].lambda >= trials[chosen].lambda) {
      chosen = t;
    }
  }
  struct trial *best = &trials[chosen];
  printf("Chosen lambda %.1e (within 0.0005 val MSE of the best, preferring more L2)\n",
         best->lambda);
  printf("Chosen K %.6f  train_mse %.6f  val_mse %.6f  classic_val %.6f  delta %+.6f\n", best->k,
         best->train_mse, best->val_mse, init_val, best->val_mse - init_val);
  report_scalars(best->mg, best->eg, anchor_mg, anchor_eg);
  char meta[256];
  snprintf(meta, sizeof(meta),
           "K %.6f  train_mse %.6f  val_mse %.6f  lambda %.1e  samples %d  games %d  nodes %d  seed %llu",
           best->k, best->train_mse, best->val_mse, best->lambda, n, header.games, header.nodes,
           (unsigned long long)header.seed);
  if (!write_header(out_path, best->mg, best->eg, meta)) {
    free(mg_acc);
    free(eg_acc);
    free(samples);
    return 1;
  }
  printf("Wrote %s in %.1f s\n", out_path, (double)(now_ms() - t0) / 1000.0);
  printf("Rebuild the engine before playing the new weights.\n");
  free(mg_acc);
  free(eg_acc);
  free(samples);
  return 0;
}

static void usage(void) {
  fprintf(stderr, "usage:\n");
  fprintf(stderr, "  checkers_tuner generate [games] [threads] [seed] [nodes] [out.bin]\n");
  fprintf(stderr,
          "  checkers_tuner tune [in.bin] [src/eval_weights.h] [freeze-pst] [from-init] [lambda x]\n");
  fprintf(stderr, "  checkers_tuner eval [in.bin]\n");
}

int main(int argc, char **argv) {
  if (argc < 2) {
    usage();
    return 1;
  }
  if (strcmp(argv[1], "generate") == 0) {
    return generate_cmd(argc, argv);
  }
  if (strcmp(argv[1], "tune") == 0) {
    init_zobrist();
    return tune_cmd(argc, argv);
  }
  if (strcmp(argv[1], "eval") == 0) {
    init_zobrist();
    return eval_cmd(argc, argv);
  }
  usage();
  return 1;
}
