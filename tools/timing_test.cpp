// timing_test: the gate's lap detection on made-up signal levels (no adapter). Exit code 0: all checks passed.
#include <cmath>
#include <cstdio>
#include <vector>

#include "timing.h"

static int g_bad = 0;
#define CHECK(x) \
  do { if (!(x)) std::printf("FAILED line %d: %s\n", __LINE__, #x), g_bad++; } while (0)

namespace {
struct Gate {
  arx::Timing t;
  double now = 1000;
  double step;  // s between points: 0.001 (one pilot per adapter) or 0.005 (several)
  explicit Gate(double s) : step(s) {}
  // `secs` at `level` dB, a gate pass (peak dB) in the middle when peak > -99
  void run(double secs, float level, float peak = -100) {
    const double mid = now + secs / 2, end = now + secs;
    std::vector<arx::LevelPoint> v;
    for (; now < end; now += step) {
      float l = level + 0.5f * static_cast<float>(std::sin(now * 37));
      if (peak > -99) l += (peak - level) * static_cast<float>(std::exp(-std::pow((now - mid) / 0.2, 2)));
      v.push_back({now, l, l - 5});
    }
    t.add_levels(1, v);
  }
  int passes(double since) { return t.check(1, since, 1).passes; }
};
}  // namespace

int main() {
  for (const double step : {0.001, 0.005}) {
    {  // the usual: passes counted, one each
      Gate g(step);
      g.run(10, -40);
      const double t0 = g.now;
      for (int i = 0; i < 4; i++) g.run(10, -40, -5);
      CHECK(g.passes(t0) == 4);
    }
    {  // the quad is switched on after the gate has learned the empty channel
      Gate g(step);
      g.run(20, -62);
      g.run(20, -38);
      const double t0 = g.now;
      for (int i = 0; i < 4; i++) g.run(10, -38, -5);
      CHECK(g.passes(t0) == 4);
    }
    {  // parked in the start gate, then away: the start counts as a pass, and so does each lap after it
      Gate g(step);
      g.run(10, -40);
      g.run(30, -8);
      const double t0 = g.now;
      g.run(10, -40);
      CHECK(g.passes(t0) == 1);
      for (int i = 0; i < 3; i++) g.run(10, -40, -5);
      CHECK(g.passes(t0) == 4);
    }
    {  // parked well behind the gate, then through it: one pass at the start, not two
      Gate g(step);
      g.run(10, -60);
      g.run(30, -30);
      const double t0 = g.now;
      g.run(4, -30, -4);
      g.run(8, -42);
      CHECK(g.passes(t0) == 1);
      for (int i = 0; i < 3; i++) g.run(10, -42, -5);
      CHECK(g.passes(t0) == 4);
    }
  }
  std::printf(g_bad ? "%d checks FAILED\n" : "all checks passed\n", g_bad);
  return g_bad ? 1 : 0;
}
