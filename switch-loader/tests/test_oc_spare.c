/* gcc -O1 -fsanitize=undefined -Wall -pthread test_oc_spare.c -o t && ./t
 * Takes and gives back blocks as Unity does, on three threads, while the clearing thread runs. Every block taken must
 * read as zero, nothing may be written while it is unmapped, and no more than 16 MB may stay mapped. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
typedef pthread_mutex_t Mutex; typedef pthread_cond_t CondVar;
#define mutexLock pthread_mutex_lock
#define mutexUnlock pthread_mutex_unlock
#define condvarWait pthread_cond_wait
#define condvarWakeAll pthread_cond_broadcast
#define MMAP_PAGE 4096
#include "../source/oc_spare.h"
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
enum { PLACE = 4096, PLACES = 12 };
static Mutex lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *base; static size_t mapped[PLACES];          /* pages mapped at each place */
static void map(size_t first, size_t n, int on) { CHECK(!mprotect(base + first * MMAP_PAGE, n * MMAP_PAGE, on ? PROT_READ | PROT_WRITE : PROT_NONE)); }
static void unmap(size_t first) { size_t *m = &mapped[first / PLACE]; CHECK(*m); map(first, *m, 0); *m = 0; }
static void *clearer(void *a) { mutexLock(&lock); for (;;) spare_clear_one(base, &lock); return a; }
static void *user(void *a) {
  const int me = (int)(intptr_t)a; unsigned s = 7u + me;
  for (int i = 0; i < 4000; i++) {
    const int place = me * 4 + (i % 100 < 60 ? 0 : rand_r(&s) % 4);      /* mostly the same place, as in the game */
    const size_t first = (size_t)place * PLACE, sizes[] = { 16, 500, 500, 700, 2000, 4096 }, n = i % 100 < 60 ? 500 : sizes[rand_r(&s) % 6];
    mutexLock(&lock);
    Spare s1;
    while (spare_pop(&lock, first, first + PLACE, &s1)) {
      CHECK(s1.first == first && mapped[place] == s1.count);
      if (s1.count != n) { unmap(first); continue; }
      if (s1.state == SPARE_DIRTY) memset(base + first * MMAP_PAGE, 0, n * MMAP_PAGE);
      g_spare_used++;
    }
    if (!mapped[place]) { map(first, n, 1); memset(base + first * MMAP_PAGE, 0, n * MMAP_PAGE); mapped[place] = n; }
    mutexUnlock(&lock);
    uint64_t *p = (uint64_t *)(base + first * MMAP_PAGE);
    for (size_t k = 0; k < n * MMAP_PAGE / 8; k += 64) { CHECK(!p[k]); p[k] = ~0ull; }
    mutexLock(&lock);
    Spare out;
    CHECK(mapped[place] == n);
    if (!spare_keep(first, n, &out)) unmap(first); else if (out.count) { CHECK(mapped[out.first / PLACE] == out.count); unmap(out.first); }
    size_t kept = 0; for (int k = 0; k < 2; k++) if (g_spare[k].state) kept += g_spare[k].count;
    CHECK(kept <= SPARE_MAX);
    mutexUnlock(&lock);
  }
  return NULL;
}
int main(void) {
  base = mmap(NULL, (size_t)PLACES * PLACE * MMAP_PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  CHECK(base != MAP_FAILED);
  pthread_t c, t[3]; pthread_create(&c, NULL, clearer, NULL);
  user((void *)0); const unsigned alone = g_spare_used; CHECK(alone > 2400);       /* one user: nearly every block is used again */
  for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, user, (void *)(intptr_t)i);
  for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
  mutexLock(&lock);
  size_t still = 0, kept = 0; for (int i = 0; i < PLACES; i++) still += mapped[i];
  for (int k = 0; k < 2; k++) if (g_spare[k].state) kept += g_spare[k].count;
  CHECK(still == kept);                                                           /* nothing forgotten */
  printf("16000 blocks, all zero; %u kept, %u used again\n", g_spare_kept, g_spare_used); return 0;
}
