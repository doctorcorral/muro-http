/* Remember the last read verdicts of the step slice.

   http_step_onBufV is the read half of the book step: classify the
   buffer, decide the policy and the keep, and build the Out. It is a
   pure function of the bytes, fin, sent, max, and the four stored
   framing words. It never reads the clock: the book runs it on a
   mark clock and http_step_onBuf stamps the adapter clock afterwards
   (see stamp in priv/muro/http/step.muro). The result is fifteen
   integers and holds no pointer into the buffer, so a later read with
   the same inputs and the same bytes can reuse it. This is the
   memory c/step_memo.c keeps for the handwritten step.

   The Makefile renames the generated definition to
   http_step_onBufV_uncached in c/step_slice.patched.c. Calls inside
   that file stay spelled http_step_onBufV and resolve here. The
   generated text stays as muro wrote it.

   One process serves with one thread. A buffer bigger than
   MEMO_MAX skips the memory, so a large body is not copied in. */

#include "step_slice.h"

#include <string.h>

enum { MEMO_SLOTS = 4, MEMO_MAX = 4096 };

http_step_Out http_step_onBufV_uncached(uint64_t fin, uint64_t sent, muro__slice s, uint64_t max,
                                        uint64_t hend, uint64_t te, uint64_t sawCL, uint64_t cl);

struct memo_slot {
  int used;
  uint64_t key[7];
  size_t n;
  http_step_Out out;
  uint8_t bytes[MEMO_MAX];
};

static struct memo_slot slots[MEMO_SLOTS];
static unsigned hand;

http_step_Out http_step_onBufV(uint64_t fin, uint64_t sent, muro__slice s, uint64_t max,
                               uint64_t hend, uint64_t te, uint64_t sawCL, uint64_t cl) {
  const uint64_t key[7] = {fin, sent, max, hend, te, sawCL, cl};
  struct memo_slot *sl;
  unsigned i;
  if (s.n > MEMO_MAX || (s.n > 0 && !s.p))
    return http_step_onBufV_uncached(fin, sent, s, max, hend, te, sawCL, cl);
  for (i = 0; i < MEMO_SLOTS; i++) {
    sl = &slots[i];
    if (sl->used && sl->n == s.n && memcmp(sl->key, key, sizeof key) == 0 &&
        (s.n == 0 || memcmp(sl->bytes, s.p, s.n) == 0))
      return sl->out;
  }
  sl = &slots[hand % MEMO_SLOTS];
  hand += 1;
  sl->out = http_step_onBufV_uncached(fin, sent, s, max, hend, te, sawCL, cl);
  memcpy(sl->key, key, sizeof key);
  sl->n = s.n;
  if (s.n) memcpy(sl->bytes, s.p, s.n);
  sl->used = 1;
  return sl->out;
}
