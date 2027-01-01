/* gcc -std=gnu11 -Wall -fsanitize=undefined,address test_clocks.c -o t && ./t
 * What the clock test may ask for, when it stops, and that sys-clk's file keeps everything but this title's entry. */
#include <assert.h>
#include "../source/clocks.h"
static void ini(const char *old, const char *want_text, int cpu, int gpu, int mem) {
  const int want[CLOCKS] = { cpu, gpu, mem }; char *t = clocks_ini(old, 0x0100CD801CE5E000ull, want);
  if (strcmp(t, want_text)) { printf("got:\n%s\nexpected:\n%s\n", t, want_text); abort(); }
  free(t);
}
int main(void) {
  assert(clock_allowed(CLOCK_CPU, 1785) && clock_allowed(CLOCK_GPU, 768) && clock_allowed(CLOCK_MEM, 1600) && clock_allowed(CLOCK_GPU, 614) && clock_allowed(CLOCK_CPU, 0));
  assert(!clock_allowed(CLOCK_CPU, 1786) && !clock_allowed(CLOCK_GPU, 844) && !clock_allowed(CLOCK_GPU, 769) && !clock_allowed(CLOCK_MEM, 1862));
  assert(!clock_allowed(-1, 768) && !clock_allowed(3, 768) && !clock_allowed(CLOCK_GPU, -1) && !clock_allowed(CLOCK_CPU, 100));
  const unsigned stock[] = { 1020000000, 460800000, 1600000000 }, fast[] = { 1785000000, 768000000, 1600000000 }, capped[] = { 1785000000, 614400000, 1600000000 }, load[] = { 1785000000, 76800000, 1331200000 };
  const int none[] = { 0, 0, 0 }, both[] = { 1785, 768, 0 }, cpu[] = { 1785, 0, 0 };
  assert(clocks_match(none, stock) && clocks_match(both, fast) && !clocks_match(both, stock) && !clocks_match(both, capped) && !clocks_match(none, fast) && !clocks_match(cpu, fast) && !clocks_match(none, load));
  assert(!clocks_verdict(79.9f, 0) && clocks_verdict(80, 0) && clocks_verdict(95, 0) && clocks_verdict(0, 0) && clocks_verdict(0.0f / 1e-9f - 1, 0));
  assert(!clocks_verdict(60, CLOCK_WRONG_S - 1) && clocks_verdict(60, CLOCK_WRONG_S));
  { volatile float z = 0; assert(clocks_verdict(z / z, 0)); }                         /* not a number: not read */
  ini("", "[0100CD801CE5E000]\nhandheld_cpu=1785\nhandheld_gpu=768\n", 1785, 768, 0);
  ini("[values]\r\ntemp_log_interval_ms=0\r\n; note", "[values]\r\ntemp_log_interval_ms=0\r\n; note\n[0100CD801CE5E000]\nhandheld_gpu=614\n", 0, 614, 0);
  ini("[01]\nhandheld_cpu=612\n [0100cd801ce5e000]\nhandheld_cpu=1581\ndocked_gpu=921\n\n[02]\ndocked_cpu=1224\n",            /* the player's own entry steps aside */
      "[01]\nhandheld_cpu=612\n[02]\ndocked_cpu=1224\n[0100CD801CE5E000]\nhandheld_cpu=1785\nhandheld_mem=1600\n", 1785, 0, 1600);
  puts("ok"); return 0;
}
