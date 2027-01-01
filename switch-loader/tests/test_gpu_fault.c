/* gcc -std=gnu11 -Wall -fsanitize=undefined,address -Istub test_gpu_fault.c -o t && ./t
 * gpu_fault.c with a driver that only counts: late_free gives everything back once, in order, not too early and not too much kept;
 * and a lost GPU leaves the driver's line, the error words and the trail in the log, once. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t addr, size; } Va;
static Va all[5000]; static int made, freed, lost, under_way;
static char log_[1 << 18]; static size_t at_;
int debugPrintf(char *f, ...) { va_list v; va_start(v, f); at_ += (size_t)vsnprintf(log_ + at_, sizeof log_ - at_, f, v); va_end(v); return 0; }
void debug_log_flush(void) { }
void gpu_under_way(void) { under_way++; }
#include "../source/gpu_fault.c"
uint64_t nouveau_horizon_va_get_addr(void *v) { return ((Va *)v)->addr; }
uint64_t nouveau_horizon_va_get_size(void *v) { return ((Va *)v)->size; }
int __real_nouveau_horizon_va_create(void *d, const void *i, void **o) { all[made] = (Va){ 0x100000000ull + (uint64_t)made * 0x10000, *(const uint64_t *)i }; *o = &all[made++]; return 0; }
void __real_nouveau_horizon_va_put(void *v) { if (v != &all[freed]) { printf("out of order: %d\n", freed); exit(1); } freed++; }
int __real_nouveau_horizon_channel_submit(void *c, int m, Fence *f) { f->id = 7; f->value++; if (lost) { __wrap_nouveau_horizon_log(0, 3, "channel %d lost: notification={type=%d info=0} error={type=1 info=[0x1042,0x1,0x3000,0x1]}", 1, 31); return -6; } return 0; }
int nouveau_horizon_channel_get_error(void *c, Lost *o) { o->note = 31; o->info[2] = 0xabc; return 0; }
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s (made %d, freed %d)\n", __LINE__, #c, made, freed); exit(1); } } while (0)
static void one(uint64_t size) { void *v; __wrap_nouveau_horizon_va_create(0, &size, &v); __wrap_nouveau_horizon_va_put(v); }
int main(void) {
  one(4096); CHECK(freed == 1);                                                     /* off: at once */
  __wrap_nouveau_horizon_va_put(NULL);
  bp_late_free = 3; gpu_fault_picture();
  one(4096); one(4096); gpu_fault_picture(); one(4096); gpu_fault_picture(); CHECK(freed == 1);
  gpu_fault_picture(); CHECK(freed == 3); gpu_fault_picture(); CHECK(freed == 4);    /* three pictures after each was let go */
  for (int i = 0; i < KEEP + 10; i++) one(4096);
  CHECK(freed == 14 && g_kept == KEEP);                                             /* a full list gives the oldest back */
  one(40ull << 20); one(40ull << 20); CHECK(g_kept == 1 && g_bytes == 40ull << 20);  /* so does too much memory */
  one(65ull << 20); CHECK(freed == made && !g_bytes);                               /* larger than all of it: not kept, but after the others */
  Fence f = { 0 };
  bp_late_free = 0; { void *v; uint64_t size = 0x4000; __wrap_nouveau_horizon_va_create(0, &size, &v); ((Va *)v)->addr = 0x100000000ull; __wrap_nouveau_horizon_va_put(v); }
  for (int i = 0; i < 20; i++) __wrap_nouveau_horizon_channel_submit(0, 0, &f);
  CHECK(!strstr(log_, "[fault]")); lost = 1;
  for (int i = 0; i < 3; i++) CHECK(__wrap_nouveau_horizon_channel_submit(0, 0, &f) == -6);
  CHECK(strstr(log_, "driver: channel 1 lost: notification={type=31") && strstr(log_, "[fault] 100003000 lies in memory that was released ") && strstr(log_, "ms ago: 100000000 +4000") && strstr(log_, "notification 31 ") && strstr(log_, " 0 0 abc 0 ") && strstr(log_, "submit 7 14") && under_way == 1);
  int lines = 0; for (const char *p = log_; (p = strstr(p, "ms ago")); p++) lines++;
  CHECK(lines == 2 && at_ < 30000);
  puts("ok");
}
