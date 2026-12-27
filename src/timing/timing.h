// @league-begin
// AnalogRX lap timing from signal strength, RotorHazard-style: each pilot's adapter measures the power on
// one antenna path (normally path B, a gate antenna) and a pass is the peak of a rise above `enter_db`
// that ends when the level falls back below `exit_db`.
// @league-end
// @rx: // Each feed's signal: the levels its adapter measures on both antenna paths (the last ~20 s), its receiver
// @rx: // gain, and the latest spectrum.
//
// Timing is thread-safe: the UI thread feeds it levels from the radios; the web pages read it and change
// gate settings; the UI thread applies settings that touch a radio (gain) when it sees a new version.
#pragma once
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "feed_server.h"  // kMaxSlots

namespace arx {

double now_s();  // steady clock, seconds (the clock Radio::Level uses)

struct LevelPoint {
  double t;   // steady clock, s
  float a, b; // dBFS, antenna path A / B
};

struct GateConfig {
  int path = 2;           // 0 = A (video antenna), 1 = B (gate antenna), 2 = the stronger of A and B at each moment
  int mode = 1;           // 0 = fixed thresholds (enter_db / exit_db), 1 = relative to the background (rise_db / hyst_db)
  float enter_db = -20;   // fixed: a crossing starts above this ...
  float exit_db = -26;    // ... and ends below this (keep it a few dB under enter)
  float rise_db = 10;     // relative: a crossing starts this far above the background ...
  float hyst_db = 4;      // ... and ends this far below that again
  double min_lap_s = 4;   // passes closer than this to the previous one are ignored
  double smooth_ms = 10;  // smoothing of the level before the thresholds
  // receiver gain: fixed by default. < 0 = the chip's AGC, which flattens gate passes and, at 20 MS/s, makes the
  // 8812BU send short runs of frozen samples (black streaks in the picture)
  double gain_db = 30;
};

// @league-begin
class LapDetector {
public:
  void configure(const GateConfig &c) { _c = c; }
  void reset();
  void restart() { _init = _crossing = _long = false; }  // the level starts afresh; the last pass (min lap time) stays
  // A crossing was dropped for lasting over 5 s: a parked quad, or the background is higher than thought. True once.
  bool take_long() { return std::exchange(_long, false); }
  // A pass found outside feed(): true when it counts (not inside the minimum lap time)
  bool pass_at(double t, float peak) {
    if (t - _last_pass < _c.min_lap_s) return false;
    _last_pass = t, _last_peak = peak;
    return true;
  }
  // Feed one point; returns true and sets `pass_t` when a crossing has just ended. `base_db` is the current
  // background (used in relative mode).
  bool feed(double t, float level, float base_db, double &pass_t);
  // A crossing that ended inside min_lap_s of the last pass: not a lap, but logged so the marshal can use it
  // when the earlier pass was a near miss. True once per such crossing, with its time.
  bool take_early(double &t) {
    if (!_early) return false;
    _early = false;
    t = _early_t;
    return true;
  }
  // The thresholds in effect for a background level.
  float enter_at(float base_db) const { return _c.mode == 1 ? base_db + _c.rise_db : _c.enter_db; }
  float exit_at(float base_db) const { return _c.mode == 1 ? base_db + _c.rise_db - _c.hyst_db : _c.exit_db; }
  float smoothed() const { return _ema; }
  bool crossing() const { return _crossing; }
  float last_peak() const { return _last_peak; }  // smoothed height of the latest pass

private:
  GateConfig _c;
  bool _init = false, _crossing = false, _early = false, _long = false;
  double _early_t = 0, _last_early = -1e9;
  float _ema = -100, _peak = -100, _last_peak = -100;
  double _last_t = 0, _peak_t = 0, _last_pass = -1e9, _cross_t = 0;
};

// A pre-race gate check for one pilot: what the gate saw since the check began.
struct GateCheck {
  int passes = 0;         // passes the lap detector counted (with the current enter/exit)
  int peaks = 0;          // clear rises seen whatever the thresholds (>= 6 dB over the background)
  float base_db = -100;   // background level (median of the last ~5 s)
  float peak_db = -100;   // median height of those rises
  float lowest_db = -100; // lowest of them
  bool saturated = false; // a rise reached ~0 dBFS (the input overloads: lower the gain)
  bool agc = false;       // the radio runs the chip's AGC (passes flatten out)
  // "waiting", "good", "marginal", "not_detected", "weak", "overloaded", "auto_gain"
  std::string verdict = "waiting";
  bool can_suggest = false;
  float sug_enter = 0, sug_exit = 0;  // fixed mode: enter/exit worked out from the rises seen
  float sug_rise = 0, sug_hyst = 0;   // relative mode: the same, as dB over the background
  float enter_now = 0, exit_now = 0;  // the thresholds in effect right now (either mode)
};

struct LapSummary {
  int laps = 0;             // completed laps (the first pass after the start is the holeshot)
  double holeshot_s = 0;    // start -> first pass
  double last_s = 0, best_s = 0, total_s = 0;  // total: start -> latest pass
};
// @league-end

class Timing {
public:
  void add_levels(int slot, const std::vector<LevelPoint> &pts);
  void clear(int slot);
  void rebase(int slot);  // the slot's channel or tuning changed: learn its background afresh (passes stay)

  GateConfig config(int slot);
  void set_config(int slot, const GateConfig &c);
  uint64_t config_version(int slot);

  // @league-begin
  void race_start();
  void race_stop();
  bool race_running();
  LapSummary summary(int slot);
  // The gate passes of the current (or last) race, seconds since its start, in time order. `early` ones came
  // inside the minimum lap time: not laps unless the marshal says so. And the race's start (steady s)
  struct RacePass {
    double t;
    bool early;
  };
  std::vector<RacePass> race_passes(int slot);
  double race_start_s();

  // Pre-race gate check: everything the gate saw since `since_s`; `needed` passes make "good".
  GateCheck check(int slot, double since_s, int needed);
  // Set enter/exit to the check's suggestion; false if there is none yet.
  bool apply_suggestion(int slot, double since_s, int needed);
  // The latest pass the gate counted (race or not; steady s), 0 = none in the last ~40 s
  double last_pass(int slot);
  // @league-end
  // A fixed gain that would put the strongest signal of the last ~20 s at about -8 dBFS (clear of overload,
  // well above the converter's floor); `current` when there is nothing to go on. Under AGC: 30 dB.
  double suggest_gain(int slot);

  // The latest spectrum of the slot's adapter (dBFS per bin, fftshifted) and the pilot's frequency.
  void set_spectrum(int slot, double centre_hz, double fs, const std::vector<float> &db, double pilot_hz);
  std::string spectrum_json(int slot);

  // JSON for the web pages
  std::string levels_json(int slot, double since_s, int max_points);
  // Feed node: the raw levels newer than since_s (at most the last ~40 s), oldest first
  std::vector<LevelPoint> levels_since(int slot, double since_s);
  std::string config_json(int slot);
  std::string race_json();  // @league-line
  bool config_from_json(int slot, const std::string &body);  // partial updates: only the keys present

private:
  struct Slot {
    std::mutex m;
    GateConfig cfg;
    uint64_t cfg_ver = 0;
    std::deque<LevelPoint> hist;   // the last ~40 s, for the graph (shows up to 30 s)
    // @league-begin
    LapDetector det;
    std::deque<float> smooth;      // the detector's smoothed level, alongside hist
    std::deque<double> detections; // every pass the detector saw (race or not), the last ~40 s: graph markers
    std::vector<double> passes;    // passes since the race started
    std::vector<double> early;     // crossings inside the minimum lap time since the race started (not laps)
    // threshold-free peak finder on the smoothed timing level (for the gate check)
    struct Peak {
      double t;
      float height, base;
      bool saturated;
    };
    std::deque<Peak> peaks;          // the last ~60 s
    std::deque<float> base_samples;  // a smoothed point every ~10 ms, ~10 s: the background is their 30th percentile
    std::deque<std::pair<double, float>> pass_heights;  // detector passes (t, smoothed peak), ~60 s
    double base_t = 0;               // when the last of them was taken
    bool raised = false;             // the background was learned afresh from a level that stayed up (a parked quad)
    float raised_db = -100;          // that level
    float base_cached = -100;        // base_db(), recomputed ~10 times a second
    double base_age = 0;             // when
    bool pk_in = false;
    float pk_min = 0, pk_max = 0, pk_raw = -200;
    double pk_t = 0;
    float base_db() const;
    // @league-end
    double sp_centre = 0, sp_fs = 0, sp_pilot = 0;
    std::vector<float> sp_db;
    uint64_t sp_seq = 0;
  };
  Slot _s[kMaxSlots + 1];
  // @league-begin
  std::mutex _rm;
  bool _running = false;
  double _start_t = 0, _stop_t = 0;
  uint64_t _race_id = 0;
  // @league-end
};

}  // namespace arx
