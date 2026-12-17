#ifndef EVAL_WEIGHTS_H
#define EVAL_WEIGHTS_H

/* Tuned tapered evaluation. INIT is classic 3 * SCORE_TABLE plus
 * forward-move weight 1. The tuner rewrites EVAL_W_MG_LIST and
 * EVAL_W_EG_LIST. */

#define EVAL_PST_COUNT 45
#define EVAL_FT_MOBILITY 45
#define EVAL_FT_ADVANCE 46
#define EVAL_FT_LAG1 47
#define EVAL_FT_LAG2 48
#define EVAL_FT_GOAL 49
#define EVAL_FT_HOME 50
#define EVAL_FT_CONN 51
#define EVAL_FT_PROG 52
#define EVAL_FT_TEMPO 53
#define EVAL_FEATURE_COUNT 54
#define EVAL_PHASE_MAX 160

#define EVAL_W_MG_INIT_LIST \
  0, 6, 6, 18, 0, 0, 30, 30, 30, \
  36, 39, 48, 60, 63, 42, 33, 30, 39, \
  63, 66, 72, 69, 60, 36, 69, 75, 78, \
  84, 81, 60, 81, 87, 90, 96, 93, 93, \
  99, 102, 108, 105, 108, 114, 114, 120, 126, \
  1, 0, 0, 0, 0, 0, 0, 0, 0

#define EVAL_W_EG_INIT_LIST \
  0, 6, 6, 18, 0, 0, 30, 30, 30, \
  36, 39, 48, 60, 63, 42, 33, 30, 39, \
  63, 66, 72, 69, 60, 36, 69, 75, 78, \
  84, 81, 60, 81, 87, 90, 96, 93, 93, \
  99, 102, 108, 105, 108, 114, 114, 120, 126, \
  1, 0, 0, 0, 0, 0, 0, 0, 0

#define EVAL_W_MG_LIST \
  0, 6, 6, 18, 0, 0, 30, 30, 30, \
  36, 39, 48, 60, 63, 42, 33, 30, 39, \
  63, 66, 72, 69, 60, 36, 69, 75, 78, \
  84, 81, 60, 81, 87, 90, 96, 93, 93, \
  99, 102, 108, 105, 108, 114, 114, 120, 126, \
  2, 0, -1, 7, -2, 12, -2, -4, 10

#define EVAL_W_EG_LIST \
  0, 6, 6, 18, 0, 0, 30, 30, 30, \
  36, 39, 48, 60, 63, 42, 33, 30, 39, \
  63, 66, 72, 69, 60, 36, 69, 75, 78, \
  84, 81, 60, 81, 87, 90, 96, 93, 93, \
  99, 102, 108, 105, 108, 114, 114, 120, 126, \
  5, 0, -20, -8, -2, 5, 2, 8, 17

/* K 0.014402  train_mse 0.208025  val_mse 0.203492  lambda 3.0e-04  samples 38400  games 1200  seed 1 */

extern const int EVAL_W_MG[EVAL_FEATURE_COUNT];
extern const int EVAL_W_EG[EVAL_FEATURE_COUNT];
extern const int EVAL_W_MG_INIT[EVAL_FEATURE_COUNT];
extern const int EVAL_W_EG_INIT[EVAL_FEATURE_COUNT];

#endif
