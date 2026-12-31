/* Unity takes one large block and gives it back again in every frame. Clearing and mapping it each time cost the main
 * thread 2.4 ms a frame. So the last blocks given back stay mapped, and a thread on another core clears them: the next
 * taker still finds zeros. All functions want `lock` held. Included by libc_shim.c; tests/test_oc_spare.c runs it on a PC. */
#define SPARE_MIN 64                 /* pages: smaller ones are cheap */
#define SPARE_MAX 4096               /* pages kept in all: 16 MB */
enum { SPARE_NONE, SPARE_DIRTY, SPARE_CLEARING, SPARE_CLEAR };
typedef struct { size_t first, count; int state; } Spare;
static Spare    g_spare[2];
static unsigned g_spare_kept, g_spare_used;                 /* for the log and the test */
static CondVar  g_spare_cv;

/* Takes one spare that touches [first, end) out of the list, or returns 0. It is still mapped, and not cleared if its
 * state says so. The caller uses it (only if it is exactly the block wanted) or unmaps it. */
static int spare_pop(Mutex *lock, size_t first, size_t end, Spare *out) {
  for (int i = 0; i < 2; i++) {
    Spare *s = &g_spare[i];
    if (!s->state || s->first >= end || s->first + s->count <= first) continue;
    if (s->state == SPARE_CLEARING) { condvarWait(&g_spare_cv, lock); i = -1; continue; }   /* the slots may have moved */
    *out = *s; s->state = SPARE_NONE; return 1;
  }
  return 0;
}

/* A mapped block was given back. 1: it stays mapped; then `out` (if it has a count) has to be unmapped in its place. */
static int spare_keep(size_t first, size_t count, Spare *out) {
  out->count = 0;
  if (count < SPARE_MIN || count > SPARE_MAX) return 0;
  for (int i = 0; i < 2; i++) if (g_spare[i].state && g_spare[i].first == first && g_spare[i].count == count) return 1;
  /* g_spare[0] is the older one */
  const size_t held = (g_spare[0].state ? g_spare[0].count : 0) + (g_spare[1].state ? g_spare[1].count : 0);
  if (g_spare[0].state && (g_spare[1].state || held + count > SPARE_MAX)) {
    if (g_spare[0].state == SPARE_CLEARING || held - g_spare[0].count + count > SPARE_MAX) return 0;
    *out = g_spare[0]; g_spare[0].state = SPARE_NONE;
  } else if (held + count > SPARE_MAX) return 0;
  if (!g_spare[0].state && g_spare[1].state != SPARE_CLEARING) { g_spare[0] = g_spare[1]; g_spare[1].state = SPARE_NONE; }
  g_spare[g_spare[0].state ? 1 : 0] = (Spare){ first, count, SPARE_DIRTY }; g_spare_kept++;
  condvarWakeAll(&g_spare_cv);
  return 1;
}

/* The clearing thread's one step: sleeps until there is something to clear. */
static void spare_clear_one(uint8_t *base, Mutex *lock) {
  Spare *s = g_spare[0].state == SPARE_DIRTY ? &g_spare[0] : g_spare[1].state == SPARE_DIRTY ? &g_spare[1] : NULL;
  if (!s) { condvarWait(&g_spare_cv, lock); return; }
  s->state = SPARE_CLEARING;
  mutexUnlock(lock);
  memset(base + s->first * MMAP_PAGE, 0, s->count * MMAP_PAGE);       /* nobody moves or frees a slot in this state */
  mutexLock(lock);
  s->state = SPARE_CLEAR;
  condvarWakeAll(&g_spare_cv);
}
