#include "timing.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace arx {

double now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// @league-begin
// ---------------------------------------------------------------- LapDetector
void LapDetector::reset() {
  _init = false;
  _crossing = false;
  _ema = _peak = -100;
  _last_pass = -1e9;
  _early = false;
  _last_early = -1e9;
}

bool LapDetector::feed(double t, float level, float base_db, double &pass_t) {
  const float enter = enter_at(base_db), exit = exit_at(base_db);
  if (!_init) {
    _init = true;
    _ema = level;
    _last_t = t;
  }
  // one-pole smoothing with time constant smooth_ms (points are ~1 ms apart but may jitter)
  const double dt = std::max(0.0, t - _last_t);
  _last_t = t;
  const double tau = std::max(1e-4, _c.smooth_ms / 1000);
  const float a = static_cast<float>(1 - std::exp(-dt / tau));
  _ema += a * (level - _ema);

  if (!_crossing) {
    if (_ema >= enter) {
      _crossing = true;
      _cross_t = t;
      _peak = _ema;
      _peak_t = t;
    }
    return false;
  }
  // a real pass lasts a fraction of a second; a "crossing" this long is a quad parked near the antenna, or the
  // background moving: drop it without a pass (and let the background catch up)
  if (t - _cross_t > 5.0) {
    _crossing = false;
    _long = true;
    return false;
  }
  if (_ema > _peak) {
    _peak = _ema;
    _peak_t = t;
  }
  if (_ema < exit) {
    _crossing = false;
    if (_peak_t - _last_pass >= _c.min_lap_s) {
      _last_pass = _peak_t;
      _last_peak = _peak;
      pass_t = _peak_t;
      return true;
    }
    // too soon for a lap: keep it as an early gate pass, unless it is the same pass flickering over the
    // thresholds (under a second after the last pass or early pass)
    if (_peak_t - _last_pass >= 1.0 && _peak_t - _last_early >= 1.0) {
      _last_early = _peak_t;
      _early_t = _peak_t;
      _early = true;
    }
  }
  return false;
}

// @league-end
// ---------------------------------------------------------------- Timing
// @rx: void Timing::add_levels(int slot, const std::vector<LevelPoint> &pts) {
// @rx:   if (slot < 1 || slot > kMaxSlots || pts.empty()) return;
// @rx:   Slot &s = _s[slot];
// @rx:   std::lock_guard<std::mutex> l(s.m);
// @rx:   for (const auto &p : pts)
// @rx:     if (s.hist.empty() || p.t > s.hist.back().t) s.hist.push_back(p);
// @rx:   const double keep = s.hist.back().t - 40;
// @rx:   while (!s.hist.empty() && s.hist.front().t < keep) s.hist.pop_front();
// @rx: }
// @league-begin
void Timing::add_levels(int slot, const std::vector<LevelPoint> &pts) {
  if (slot < 1 || slot > kMaxSlots || pts.empty()) return;
  bool running;
  double start;
  {
    std::lock_guard<std::mutex> l(_rm);
    running = _running;
    start = _start_t;
  }
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  constexpr float kProminence = 6;  // dB: a rise this far above the dip before it is a gate pass candidate
  for (const auto &p : pts) {
    if (!s.hist.empty() && p.t <= s.hist.back().t) continue;  // already seen
    double pass_t;
    // the timing input: one antenna, or the stronger of the two at each moment (the other often sits in a
    // polarisation or multipath fade, 10-20 dB down)
    const float raw = s.cfg.path == 0 ? p.a : s.cfg.path == 1 ? p.b : std::max(p.a, p.b);
    if (p.t - s.base_age >= 0.1 || p.t < s.base_age) {
      s.base_age = p.t;  // ~10 times a second
      s.base_cached = s.base_db();
    }
    // relative thresholds need a background first (~0.5 s of it): until then nothing can cross
    const bool base_ready = s.base_samples.size() >= 50 && s.base_cached > -99;
    bool pass = s.det.feed(p.t, raw, s.cfg.mode == 1 && !base_ready ? 1000.0f : s.base_cached, pass_t);
    const float sm = s.det.smoothed();
    s.hist.push_back(p);
    s.smooth.push_back(sm);
    if (s.cfg.mode == 1) {
      // The level stayed over the threshold: a quad switched on after the empty channel was learned, or one parked in
      // the gate. Between crossings only does the background follow, so it would be stuck there and no pass would
      // ever count: learn it afresh from where the level is now.
      if (s.det.take_long()) {
        s.base_samples.clear();
        s.base_cached = -100;
        s.raised = true;
        s.raised_db = sm;
      } else if (s.raised) {
        if (s.base_samples.size() >= 50 && s.base_cached > -99) s.raised_db = std::max(s.raised_db, s.base_cached);
        if (pass) {
          s.raised = false;  // it came through the gate: parked behind it
        } else if (!s.det.crossing() && sm < s.raised_db - s.cfg.rise_db) {
          // gone without a rise: it was parked in the gate, and leaving it is the pass (the start)
          s.raised = false;
          s.base_samples.clear();
          s.base_cached = -100;
          if (s.det.pass_at(p.t, s.raised_db)) pass = true, pass_t = p.t;
        }
      }
    }
    if (pass) {
      s.detections.push_back(pass_t);
      s.pass_heights.push_back({pass_t, s.det.last_peak()});
      if (running && pass_t >= start) s.passes.push_back(pass_t);
    }
    double early_t;
    if (s.det.take_early(early_t) && running && early_t >= start) s.early.push_back(early_t);
    // background: a point every ~10 ms (they come every ~1 ms, or ~5 ms with several pilots on the adapter) of the
    // last ~10 s, only between crossings
    if (p.t - s.base_t >= 0.0095 || p.t < s.base_t) {
      s.base_t = p.t;
      if (!s.det.crossing()) {
        s.base_samples.push_back(sm);
        while (s.base_samples.size() > 1000) s.base_samples.pop_front();
      }
    }
    // threshold-free peaks: a rise of kProminence over the lowest point since the last peak, ending when the
    // level falls kProminence below its top
    if (!s.pk_in) {
      s.pk_min = std::min(s.pk_min, sm);
      if (sm > s.pk_min + kProminence) {
        s.pk_in = true;
        s.pk_max = sm;
        s.pk_t = p.t;
        s.pk_raw = raw;
      }
    } else {
      s.pk_raw = std::max(s.pk_raw, raw);
      if (sm > s.pk_max) {
        s.pk_max = sm;
        s.pk_t = p.t;
      }
      if (sm < s.pk_max - kProminence) {
        s.peaks.push_back({s.pk_t, s.pk_max, s.base_db(), s.pk_raw >= -1.0f});
        s.pk_in = false;
        s.pk_min = sm;
      }
    }
  }
  const double t_last = s.hist.back().t;
  const double keep = t_last - 40;  // the graphs show up to 30 s
  while (!s.hist.empty() && s.hist.front().t < keep) {
    s.hist.pop_front();
    s.smooth.pop_front();
  }
  while (!s.detections.empty() && s.detections.front() < keep) s.detections.pop_front();
  while (!s.peaks.empty() && s.peaks.front().t < t_last - 60) s.peaks.pop_front();
  while (!s.pass_heights.empty() && s.pass_heights.front().first < t_last - 60) s.pass_heights.pop_front();
}

// The background: the 30th percentile of the timing level between crossings over the last ~10 s. Lower than
// the median, so a quad hovering near the gate for a few seconds does not drag it up to its own peak.
float Timing::Slot::base_db() const {
  if (base_samples.empty()) return -100;
  std::vector<float> v(base_samples.begin(), base_samples.end());
  const size_t k = v.size() * 3 / 10;
  std::nth_element(v.begin(), v.begin() + k, v.end());
  return v[k];
}
// @league-end

double Timing::suggest_gain(int slot) {
  if (slot < 1 || slot > kMaxSlots) return 30;
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  if (s.cfg.gain_db < 0 || s.hist.empty()) return s.cfg.gain_db < 0 ? 30 : s.cfg.gain_db;
  // strongest of both inputs over the last ~20 s (99th percentile: one spike should not decide it)
  std::vector<float> v;
  v.reserve(s.hist.size() * 2);
  const double from = s.hist.back().t - 20;
  for (const auto &p : s.hist)
    if (p.t >= from) v.push_back(std::max(p.a, p.b));
  if (v.empty()) return s.cfg.gain_db;
  const size_t k = v.size() * 99 / 100;
  std::nth_element(v.begin(), v.begin() + k, v.end());
  // nothing much there (quad off or far away): its "strongest" is the noise floor, don't chase that
  if (v[k] < -35) return s.cfg.gain_db;
  const double g = s.cfg.gain_db + (-8.0 - v[k]);
  return std::clamp(std::round(g), 0.0, 45.0);
}

// @league-begin
GateCheck Timing::check(int slot, double since_s, int needed) {
  GateCheck c;
  if (slot < 1 || slot > kMaxSlots) return c;
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  c.base_db = s.base_db();
  c.agc = s.cfg.gain_db < 0;
  c.enter_now = s.det.enter_at(c.base_db);
  c.exit_now = s.det.exit_at(c.base_db);
  std::vector<float> h, rises;  // peak heights, and each peak's rise over the background it stood on
  for (const auto &p : s.peaks)
    if (p.t >= since_s) {
      h.push_back(p.height);
      rises.push_back(p.height - p.base);
      c.saturated |= p.saturated;
    }
  for (const auto &ph : s.pass_heights)
    if (ph.first >= since_s) c.passes++;
  c.peaks = static_cast<int>(h.size());
  float weakest_rise = 0;
  if (!h.empty()) {
    std::sort(h.begin(), h.end());
    std::sort(rises.begin(), rises.end());
    c.peak_db = h[h.size() / 2];
    c.lowest_db = h.front();
    weakest_rise = rises.front();
    // suggestion: enter a bit over halfway from the background to the weakest rise, exit a little lower
    const float rise = c.lowest_db - c.base_db;
    if (rise >= 8 || weakest_rise >= 8) {
      c.can_suggest = true;
      c.sug_enter = std::round((c.base_db + 0.55f * rise) * 2) / 2;
      c.sug_exit = std::round((c.base_db + 0.35f * rise) * 2) / 2;
      c.sug_rise = std::round(0.55f * weakest_rise * 2) / 2;
      c.sug_hyst = std::max(3.0f, std::round(0.2f * weakest_rise * 2) / 2);
    }
  }
  // the verdict, most serious first. Relative mode: compare each rise with rise_db; fixed: heights with enter.
  const float margin = s.cfg.mode == 1 ? weakest_rise - s.cfg.rise_db : c.lowest_db - s.cfg.enter_db;
  if (s.cfg.mode == 1) c.lowest_db = c.peaks ? c.base_db + weakest_rise : c.lowest_db;
  if (c.agc) c.verdict = "auto_gain";
  else if (c.saturated) c.verdict = "overloaded";
  else if (c.passes >= needed) c.verdict = margin < 3 ? "marginal" : "good";
  else if (c.peaks > c.passes) c.verdict = (c.peaks && c.lowest_db - c.base_db < 8) ? "weak" : "not_detected";
  else c.verdict = "waiting";
  // a check that finished on auto gain / overload still counts its passes; the verdict tells why to fix it
  return c;
}

double Timing::last_pass(int slot) {
  if (slot < 1 || slot > kMaxSlots) return 0;
  std::lock_guard<std::mutex> l(_s[slot].m);
  return _s[slot].detections.empty() ? 0 : _s[slot].detections.back();
}

bool Timing::apply_suggestion(int slot, double since_s, int needed) {
  const GateCheck c = check(slot, since_s, needed);
  if (!c.can_suggest) return false;
  GateConfig g = config(slot);
  g.enter_db = c.sug_enter;
  g.exit_db = c.sug_exit;
  g.rise_db = c.sug_rise;
  g.hyst_db = c.sug_hyst;
  set_config(slot, g);
  return true;
}
// @league-end

void Timing::clear(int slot) {
  if (slot < 1 || slot > kMaxSlots) return;
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  s.hist.clear();
  // @league-begin
  s.smooth.clear();
  s.detections.clear();
  s.peaks.clear();
  s.pass_heights.clear();
  s.base_samples.clear();
  s.base_cached = -100;
  s.base_age = 0;
  s.raised = false;
  s.pk_in = false;
  s.passes.clear();
  s.early.clear();
  s.det.reset();
  // @league-end
}

void Timing::rebase(int slot) {
  if (slot < 1 || slot > kMaxSlots) return;
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  // @league-begin
  s.base_samples.clear();
  s.base_cached = -100;
  s.raised = false;
  s.pk_in = false;
  s.pk_min = 0;
  s.det.restart();
  // @league-end
}

GateConfig Timing::config(int slot) {
  if (slot < 1 || slot > kMaxSlots) return {};
  std::lock_guard<std::mutex> l(_s[slot].m);
  return _s[slot].cfg;
}

void Timing::set_config(int slot, const GateConfig &c) {
  if (slot < 1 || slot > kMaxSlots) return;
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  const bool path_changed = c.path != s.cfg.path;  // @league-line
  s.cfg = c;
  s.cfg_ver++;
  s.det.configure(c);  // @league-line
  if (path_changed) s.det.reset();  // @league-line
}

uint64_t Timing::config_version(int slot) {
  if (slot < 1 || slot > kMaxSlots) return 0;
  std::lock_guard<std::mutex> l(_s[slot].m);
  return _s[slot].cfg_ver;
}

// @league-begin
void Timing::race_start() {
  {
    std::lock_guard<std::mutex> l(_rm);
    _running = true;
    _start_t = now_s();
    _race_id++;
  }
  for (int i = 1; i <= kMaxSlots; i++) {
    std::lock_guard<std::mutex> l(_s[i].m);
    _s[i].passes.clear();
    _s[i].early.clear();
  }
}

void Timing::race_stop() {
  std::lock_guard<std::mutex> l(_rm);
  if (_running) _stop_t = now_s();
  _running = false;
}

bool Timing::race_running() {
  std::lock_guard<std::mutex> l(_rm);
  return _running;
}

double Timing::race_start_s() {
  std::lock_guard<std::mutex> l(_rm);
  return _start_t;
}

std::vector<Timing::RacePass> Timing::race_passes(int slot) {
  if (slot < 1 || slot > kMaxSlots) return {};
  const double start = race_start_s();
  std::lock_guard<std::mutex> l(_s[slot].m);
  std::vector<RacePass> r;
  for (double t : _s[slot].passes) r.push_back({t - start, false});
  for (double t : _s[slot].early) r.push_back({t - start, true});
  std::sort(r.begin(), r.end(), [](const RacePass &a, const RacePass &b) { return a.t < b.t; });
  return r;
}

LapSummary Timing::summary(int slot) {
  LapSummary r;
  if (slot < 1 || slot > kMaxSlots) return r;
  double start;
  {
    std::lock_guard<std::mutex> l(_rm);
    start = _start_t;
  }
  std::lock_guard<std::mutex> l(_s[slot].m);
  const auto &p = _s[slot].passes;
  if (p.empty()) return r;
  r.holeshot_s = p[0] - start;
  r.laps = static_cast<int>(p.size()) - 1;
  r.total_s = p.back() - start;
  for (size_t i = 1; i < p.size(); i++) {
    const double lap = p[i] - p[i - 1];
    if (r.best_s == 0 || lap < r.best_s) r.best_s = lap;
    r.last_s = lap;
  }
  return r;
}

// @league-end
// @rx: std::string Timing::levels_json(int slot, double since_s, int max_points) {
// @rx:   if (slot < 1 || slot > kMaxSlots) return "{}";
// @rx:   Slot &s = _s[slot];
// @rx:   std::lock_guard<std::mutex> l(s.m);
// @rx:   std::ostringstream o, a, b;
// @rx:   o.setf(std::ios::fixed);
// @rx:   a.setf(std::ios::fixed);
// @rx:   b.setf(std::ios::fixed);
// @rx:   o.precision(3);
// @rx:   a.precision(1);
// @rx:   b.precision(1);
// @rx:   o << "{\"now\":" << now_s() << ",\"t\":[";
// @rx:   // points newer than since_s, decimated to at most max_points (keep each bucket's max)
// @rx:   auto it = std::upper_bound(s.hist.begin(), s.hist.end(), since_s, [](double t, const LevelPoint &p) { return t < p.t; });
// @rx:   const size_t first = static_cast<size_t>(it - s.hist.begin()), n = s.hist.size() - first;
// @rx:   const size_t step = std::max<size_t>(1, (n + max_points - 1) / std::max(1, max_points));
// @rx:   for (size_t i = first; i < s.hist.size(); i += step) {
// @rx:     float ma = -200, mb = -200;
// @rx:     const size_t end = std::min(s.hist.size(), i + step);
// @rx:     for (size_t k = i; k < end; k++) ma = std::max(ma, s.hist[k].a), mb = std::max(mb, s.hist[k].b);
// @rx:     const char *c = i == first ? "" : ",";
// @rx:     o << c << s.hist[end - 1].t;
// @rx:     a << c << ma;
// @rx:     b << c << mb;
// @rx:   }
// @rx:   o << "],\"a\":[" << a.str() << "],\"b\":[" << b.str() << "]}";
// @rx:   return o.str();
// @rx: }
// @league-begin
std::string Timing::levels_json(int slot, double since_s, int max_points) {
  if (slot < 1 || slot > kMaxSlots) return "{}";
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  std::ostringstream o;
  o.setf(std::ios::fixed);
  o.precision(3);
  o << "{\"now\":" << now_s() << ",\"t\":[";
  // points newer than since_s, decimated to at most max_points (keep each bucket's max: peaks must survive)
  auto it = std::upper_bound(s.hist.begin(), s.hist.end(), since_s, [](double t, const LevelPoint &p) { return t < p.t; });
  const size_t first = static_cast<size_t>(it - s.hist.begin()), n = s.hist.size() - first;
  const size_t step = std::max<size_t>(1, (n + max_points - 1) / std::max(1, max_points));
  std::ostringstream a, b, sm;
  a.setf(std::ios::fixed);
  b.setf(std::ios::fixed);
  sm.setf(std::ios::fixed);
  a.precision(1);
  b.precision(1);
  sm.precision(1);
  bool comma = false;
  for (size_t i = first; i < s.hist.size(); i += step) {
    float ma = -200, mb = -200, ms = -200;
    const size_t end = std::min(s.hist.size(), i + step);
    for (size_t k = i; k < end; k++) {
      ma = std::max(ma, s.hist[k].a);
      mb = std::max(mb, s.hist[k].b);
      ms = std::max(ms, s.smooth[k]);
    }
    if (comma) {
      o << ",";
      a << ",";
      b << ",";
      sm << ",";
    }
    comma = true;
    o << s.hist[end - 1].t;
    a << ma;
    b << mb;
    sm << ms;
  }
  // the background and the thresholds in effect now (relative mode moves them with the background)
  o.precision(1);
  o << "],\"a\":[" << a.str() << "],\"b\":[" << b.str() << "],\"smooth\":[" << sm.str() << "],\"base\":"
    << s.base_cached << ",\"enter\":" << s.det.enter_at(s.base_cached) << ",\"exit\":" << s.det.exit_at(s.base_cached)
    << ",\"crossing\":" << (s.det.crossing() ? "true" : "false") << ",\"detections\":[";
  o.precision(3);
  for (size_t i = 0; i < s.detections.size(); i++) o << (i ? "," : "") << s.detections[i];
  o << "]}";
  return o.str();
}
// @league-end

void Timing::set_spectrum(int slot, double centre_hz, double fs, const std::vector<float> &db, double pilot_hz) {
  if (slot < 1 || slot > kMaxSlots) return;
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  s.sp_centre = centre_hz;
  s.sp_fs = fs;
  s.sp_pilot = pilot_hz;
  s.sp_db = db;
  s.sp_seq++;
}

std::string Timing::spectrum_json(int slot) {
  if (slot < 1 || slot > kMaxSlots) return "{}";
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  std::ostringstream o;
  o.setf(std::ios::fixed);
  o.precision(3);
  o << "{\"seq\":" << s.sp_seq << ",\"centre_mhz\":" << s.sp_centre / 1e6 << ",\"fs_mhz\":" << s.sp_fs / 1e6
    << ",\"pilot_mhz\":" << s.sp_pilot / 1e6 << ",\"db\":[";
  o.precision(1);
  for (size_t i = 0; i < s.sp_db.size(); i++) o << (i ? "," : "") << s.sp_db[i];
  o << "]}";
  return o.str();
}

std::string Timing::config_json(int slot) {
  const GateConfig c = config(slot);
  char b[320];
  std::snprintf(b, sizeof b,
                "{\"path\":%d,\"mode\":%d,\"enter_db\":%.1f,\"exit_db\":%.1f,\"rise_db\":%.1f,\"hyst_db\":%.1f,"
                "\"min_lap_s\":%.2f,\"smooth_ms\":%.1f,\"gain_db\":%.1f,\"gain_suggest\":%.0f}",
                c.path, c.mode, c.enter_db, c.exit_db, c.rise_db, c.hyst_db, c.min_lap_s, c.smooth_ms, c.gain_db,
                suggest_gain(slot));
  return b;
}

bool Timing::config_from_json(int slot, const std::string &body) {
  if (slot < 1 || slot > kMaxSlots) return false;
  GateConfig c = config(slot);
  auto num = [&](const char *key, double &out) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = body.find(k);
    if (p == std::string::npos) return;
    p = body.find(':', p);
    if (p == std::string::npos) return;
    char *end = nullptr;
    const double v = std::strtod(body.c_str() + p + 1, &end);
    if (end != body.c_str() + p + 1 && std::isfinite(v)) out = v;
  };
  double path = c.path, mode = c.mode, en = c.enter_db, ex = c.exit_db, ri = c.rise_db, hy = c.hyst_db,
         ml = c.min_lap_s, sm = c.smooth_ms, g = c.gain_db;
  num("path", path);
  num("mode", mode);
  num("enter_db", en);
  num("exit_db", ex);
  num("rise_db", ri);
  num("hyst_db", hy);
  num("min_lap_s", ml);
  num("smooth_ms", sm);
  num("gain_db", g);
  c.path = std::clamp(static_cast<int>(std::lround(path)), 0, 2);
  c.mode = mode >= 0.5 ? 1 : 0;
  c.enter_db = static_cast<float>(std::clamp(en, -120.0, 10.0));
  c.exit_db = static_cast<float>(std::clamp(ex, -120.0, static_cast<double>(c.enter_db)));
  c.rise_db = static_cast<float>(std::clamp(ri, 2.0, 60.0));
  c.hyst_db = static_cast<float>(std::clamp(hy, 1.0, static_cast<double>(c.rise_db)));
  c.min_lap_s = std::clamp(ml, 0.5, 600.0);
  c.smooth_ms = std::clamp(sm, 0.0, 500.0);
  c.gain_db = g < 0 ? -1 : std::clamp(g, 0.0, 60.0);
  set_config(slot, c);
  return true;
}

// @league-begin
std::string Timing::race_json() {
  bool running;
  double start, stop;
  uint64_t id;
  {
    std::lock_guard<std::mutex> l(_rm);
    running = _running;
    start = _start_t;
    stop = _stop_t;
    id = _race_id;
  }
  std::ostringstream o;
  o.setf(std::ios::fixed);
  o.precision(3);
  const double el = id == 0 ? 0 : (running ? now_s() : stop) - start;
  o << "{\"id\":" << id << ",\"running\":" << (running ? "true" : "false") << ",\"elapsed_s\":" << std::max(0.0, el)
    << ",\"pilots\":[";
  for (int i = 1; i <= kMaxSlots; i++) {
    const LapSummary s = summary(i);
    std::vector<double> laps;
    {
      std::lock_guard<std::mutex> l(_s[i].m);
      const auto &p = _s[i].passes;
      for (size_t k = 1; k < p.size(); k++) laps.push_back(p[k] - p[k - 1]);
    }
    o << (i > 1 ? "," : "") << "{\"slot\":" << i << ",\"laps\":" << s.laps << ",\"holeshot_s\":" << s.holeshot_s
      << ",\"last_s\":" << s.last_s << ",\"best_s\":" << s.best_s << ",\"total_s\":" << s.total_s << ",\"lap_times\":[";
    for (size_t k = 0; k < laps.size(); k++) o << (k ? "," : "") << laps[k];
    o << "]}";
  }
  o << "]}";
  return o.str();
}
// @league-end

}  // namespace arx

namespace arx {
std::vector<LevelPoint> Timing::levels_since(int slot, double since_s) {
  std::vector<LevelPoint> v;
  if (slot < 1 || slot > kMaxSlots) return v;
  Slot &s = _s[slot];
  std::lock_guard<std::mutex> l(s.m);
  auto it = std::upper_bound(s.hist.begin(), s.hist.end(), since_s, [](double t, const LevelPoint &p) { return t < p.t; });
  v.assign(it, s.hist.end());
  return v;
}
}  // namespace arx
