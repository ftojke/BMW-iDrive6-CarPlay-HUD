#include "../src/most/hudhandles.h"
#include <assert.h>
#include <limits.h>

int main() {
  hudh::FieldProbe p = {};
  p.answer(2, false); p.answer(3, false);
  assert(!p.retryDue(100));
  p.answer(4, false);
  assert(!p.refusedAll());
  assert(!p.retryDue(100));
  assert(!p.retryDue(3099));
  assert(p.retryDue(3100));
  assert(!p.retryDue(7000));
  p.answer(2, false); p.answer(3, false); p.answer(4, false);
  assert(p.refusedAll());

  hudh::FieldProbe before = {};
  before.answer(2, true);
  for (int i = 0; i < 2; i++) {
    before.answer(2, false); before.answer(3, false); before.answer(4, false);
  }
  assert(!before.refusedAll() && !before.retryDue(10000));
  hudh::FieldProbe after = {};
  after.answer(2, false); after.answer(3, false); after.answer(4, false);
  assert(!after.retryDue(10));
  after.answer(3, true);
  assert(!after.retryDue(3010));
  after.answer(2, false); after.answer(3, false); after.answer(4, false);
  assert(!after.refusedAll());

  hudh::FieldProbe repeated = {};
  for (unsigned i = 0; i < 256; i++) repeated.answer(2, false);
  repeated.answer(1, false); repeated.answer(5, false); repeated.answer(65535, true);
  assert(!repeated.refusedAll());
  for (unsigned i = 0; i < 256; i++) {
    repeated.answer(3, false); repeated.answer(4, false);
  }
  assert(repeated.refusedAll());
  assert(repeated.refused[0] == 2 && repeated.refused[1] == 2 && repeated.refused[2] == 2);

  hudh::FieldProbe wrap = {};
  wrap.answer(2, false); wrap.answer(3, false); wrap.answer(4, false);
  assert(!wrap.retryDue(UINT_MAX - 1000));
  assert(!wrap.retryDue(1998));
  assert(wrap.retryDue(1999));
  assert(!wrap.retryDue(5000));
  const hudh::Map &m = hudh::kF15Map;
  assert(m.frame == 1 && m.street == 12 && m.dist == 16 && m.unit == 13);
  assert(m.bufA == 4 && m.bufB == 5 && m.bar == 0);
}
