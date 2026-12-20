#include "ai.h"
#include "opening.h"

#ifndef CHECKERS_COOPERATIVE
#include <pthread.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct ai_job {
#ifndef CHECKERS_COOPERATIVE
  pthread_t thread;
  bool started;
#else
  struct search_progress progress;
#endif
  int64_t start_ms;
  bool initialized, speculative, promoted;
  int threads, move_ms, ponder_ms;
  bool use_book;
  atomic_bool cancel, done, predicted;
  _Atomic(int64_t) deadline_ms;
  struct game_t target;
  struct move_t prediction;
  struct ai_reply reply;
  int ply;
  uint64_t history[];
};

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool predict(struct ai_job *job, struct game_t *game, int slice_ms) {
  struct book_move book;
  struct move_t move;
  struct hash_entry_t *entry = probe_hash(game->hash);
  if (job->use_book && opening_lookup(game, job->history, job->ply, 0, &book)) {
    move = book.move;
  } else if (entry && entry->flag == HASH_EXACT && entry->depth >= 3 &&
             game_is_move_valid(game, &entry->best)) {
    /* Often the second move of the line that led to this position. */
    move = entry->best;
  } else {
    struct search_limits_t limits = {
      .time_ms = slice_ms > 0 && slice_ms < 150 ? slice_ms : 150,
      .max_depth = 10, .threads = 1, .cancel = &job->cancel,
      .history = job->history, .history_len = job->ply,
    };
    think(game, &move, &limits, NULL);
  }
  if (atomic_load(&job->cancel) || !game_is_move_valid(game, &move)) return false;

  job->history[job->ply++] = game->hash;
  game_apply_move(game, &move);
  if (is_game_over(game) || game_threefold(job->history, job->ply, game->hash) ||
      (job->use_book && opening_lookup(game, job->history, job->ply, 0, &book))) {
    return false;
  }
  job->prediction = move;
  job->target = *game;
  return true;
}

/* A native thread runs to its deadline in one call. A cooperative host
 * yields between slices and resumes the same search on the next turn. */
static bool run_search(struct ai_job *job, int slice_ms) {
  if (atomic_load(&job->cancel)) return false;
  struct game_t game = job->target;
  if (!job->initialized) {
    int64_t before = now_ms();
    if (job->speculative && !predict(job, &game, slice_ms)) return false;
    job->start_ms = now_ms();
    atomic_store(&job->deadline_ms, job->start_ms + (job->speculative ? job->ponder_ms : job->move_ms));
    job->initialized = true;
    /* Publish the immutable prediction and history before a possible hit. */
    if (job->speculative) atomic_store(&job->predicted, true);
    if (slice_ms) {
      slice_ms -= (int)(job->start_ms - before);
      if (slice_ms <= 0) return true;
    }
  }

  struct search_limits_t limits = {
    .max_depth = 24, .threads = job->threads, .cancel = &job->cancel,
    .time_ms = slice_ms, .live_deadline_ms = &job->deadline_ms,
    .history = job->history, .history_len = job->ply,
#ifdef CHECKERS_COOPERATIVE
    .progress = &job->progress,
#endif
  };
  uint64_t nodes = job->reply.info.nodes;
  think(&game, &job->reply.move, &limits, &job->reply.info);
  job->reply.info.nodes += nodes;
  int64_t now = now_ms();
  job->reply.elapsed_ms = now - job->start_ms;
  job->reply.source = job->speculative ? MOVE_PONDER : MOVE_SEARCH;
  return slice_ms && job->reply.info.timed_out && now < atomic_load(&job->deadline_ms);
}

#ifdef CHECKERS_COOPERATIVE
bool ai_step(struct ai_player *ai, int slice_ms, int *depth) {
  struct ai_job *job = ai->job;
  *depth = 0;
  if (!job || atomic_load(&job->done)) return false;
  bool pending = run_search(job, slice_ms);
  if (!job->speculative || job->promoted) *depth = job->reply.info.depth;
  /* The host may have suspended us between prediction and the first slice.
   * Never promote an expired prediction without a completed iteration. */
  if (!pending && job->speculative && !job->promoted && !job->reply.info.depth)
    atomic_store(&job->predicted, false);
  if (!pending) atomic_store(&job->done, true);
  return pending;
}
#else
static void *search_thread(void *arg) {
  struct ai_job *job = arg;
  run_search(job, 0);
  atomic_store(&job->done, true);
  return NULL;
}
#endif

void ai_stop(struct ai_player *ai) {
  struct ai_job *job = ai->job;
  if (!job) return;
#ifndef CHECKERS_COOPERATIVE
  if (job->started) {
    atomic_store(&job->cancel, true);
    pthread_join(job->thread, NULL);
  }
#endif
  free(job);
  ai->job = NULL;
}

bool ai_pondering(const struct ai_player *ai) {
  const struct ai_job *job = ai->job;
  return job && job->speculative && !job->promoted &&
         atomic_load(&job->predicted) && !atomic_load(&job->done);
}

bool ai_prediction(const struct ai_player *ai, struct move_t *move) {
  const struct ai_job *job = ai->job;
  if (!job || job->promoted || !atomic_load(&job->predicted)) return false;
  *move = job->prediction;
  return true;
}

static bool matches_prediction(struct ai_job *job, const struct game_t *game,
                               const uint64_t *history, int ply) {
  return job && !job->promoted && atomic_load(&job->predicted) &&
         job->ply == ply && job->target.turn == game->turn &&
         job->target.board.red == game->board.red && job->target.board.green == game->board.green &&
         memcmp(job->history, history, (size_t)ply * sizeof(*history)) == 0;
}

bool ai_position(struct ai_player *ai, struct game_t *game,
                 const uint64_t *history, int ply, bool human_turn) {
  if (ply < 0 || (ply && !history)) return false;
  if (is_game_over(game) || game_threefold(history, ply, game->hash) ||
      (human_turn && !ai->ponder_ms)) {
    ai_stop(ai);
    return true;
  }
  if (!human_turn && matches_prediction(ai->job, game, history, ply)) {
    ai->job->promoted = true;
    atomic_store(&ai->job->deadline_ms, now_ms() + ai->move_ms);
    return true;
  }
  ai_stop(ai);
  struct ai_job *job = calloc(1, sizeof(*job) + ((size_t)ply + 1) * sizeof(*history));
  if (!job) return false;
  ai->job = job;
  atomic_init(&job->cancel, false);
  atomic_init(&job->done, false);
  atomic_init(&job->predicted, false);
  atomic_init(&job->deadline_ms, 0);

  struct book_move book;
  if (!human_turn && ai->use_book && opening_lookup(game, history, ply, ai->book_seed, &book)) {
    job->reply = (struct ai_reply){
      .move = book.move, .source = MOVE_BOOK,
      .info = {.score = book.score, .depth = book.depth},
    };
    atomic_store(&job->done, true);
    return true;
  }
  job->speculative = human_turn;
  job->move_ms = ai->move_ms;
  job->ponder_ms = ai->ponder_ms;
  job->use_book = ai->use_book;
  job->target = *game;
  job->ply = ply;
  if (ply) memcpy(job->history, history, (size_t)ply * sizeof(*history));
#ifdef CHECKERS_COOPERATIVE
  job->threads = 1;
#else
  job->threads = ai->threads;
  if (pthread_create(&job->thread, NULL, search_thread, job) != 0) {
    ai_stop(ai);
    return false;
  }
  job->started = true;
#endif
  return true;
}

bool ai_poll(struct ai_player *ai, struct ai_reply *reply) {
  struct ai_job *job = ai->job;
  if (!job || (job->speculative && !job->promoted) || !atomic_load(&job->done)) return false;
  *reply = job->reply;
  ai_stop(ai);
  return true;
}
