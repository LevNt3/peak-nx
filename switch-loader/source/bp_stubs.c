/* bp_stubs.c -- two small hooks the base expects. MIT. */
#include "bp_root.h"
#include "data.h"

const char *data_dir(void) { return bp_game_root(); }
void android_mark_main_finished(void) {}
