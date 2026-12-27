// The simulated RotorHazard (RhClient with url "sim"): a RotorHazard server in this process, so RotorHazard
// timing can be tried without one. It answers the commands Play League sends (set_frequency, set_enter_at_level,
// set_exit_at_level, stage_race, stop_race, discard_laps, load_data) and sends what a real one does: heartbeat
// (every node's RSSI and frequency, 10 a second), node_crossing_change, stage_ready, race_status, pass_record,
// frequency_data, enter_and_exit_at_levels.
//
// Each node given a frequency (a pilot put on it) has a quad flying laps of its own pace through the gate: its
// RSSI rises to that quad's peak as it passes. A crossing starts above the node's enter level and ends below its
// exit level, as in RotorHazard, so the levels matter: node 3's quad is weak (peak 96, under the default enter
// level of 100) and is missed until its levels are lowered (Timing -> RotorHazard). In a race the quads take off
// on the start and the first pass is the holeshot.
#include "rh_client.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace arx {

namespace {
double now_steady() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
double now_epoch_ms() {
  return static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}
// a number after "key": in a small JSON object (-1 when absent)
double num_of(const std::string &j, const char *key) {
  const std::string k = std::string("\"") + key + "\"";
  size_t p = j.find(k);
  if (p == std::string::npos) return -1;
  p = j.find(':', p + k.size());
  return p == std::string::npos ? -1 : std::strtod(j.c_str() + p + 1, nullptr);
}
std::string list(const std::vector<double> &v) {
  std::string s = "[";
  char b[32];
  for (size_t i = 0; i < v.size(); i++) {
    std::snprintf(b, sizeof b, "%s%.0f", i ? "," : "", v[i]);
    s += b;
  }
  return s + "]";
}
}  // namespace

void RhClient::loop_sim() {
  const int N = _sim_nodes;
  std::mt19937 rng(std::random_device{}());
  std::normal_distribution<double> noise(0, 2.5);
  std::uniform_real_distribution<double> uni(0, 1);
  static const double kBand[8] = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917};  // Raceband
  static const double kPeak[8] = {128, 118, 96, 124, 110, 132, 104, 120};           // node 3: a weak quad
  static const double kPace[8] = {16.5, 18.0, 19.5, 17.2, 20.5, 15.8, 18.8, 21.5};  // its lap, s
  struct Node {
    double freq = 0, enter = 100, exit = 90, base = 45, peak = 120, pace = 18;
    bool flying = false;  // a pilot is on it (it was given a frequency)
    bool crossing = false;
    double cross_t0 = 0;  // when the crossing began (steady s)
    double next = 0;      // the next time the quad is at the gate (steady s); 0 = on the ground
  };
  std::vector<Node> nodes(static_cast<size_t>(N));
  for (int n = 0; n < N; n++) {
    Node &x = nodes[static_cast<size_t>(n)];
    x.freq = kBand[n], x.peak = kPeak[n], x.pace = kPace[n], x.base = 40 + 4 * (n % 3);
  }
  int race_status = 0;              // 0 ready, 1 racing, 2 done (3 staging)
  double start_ms = 0, start_s = 0;  // the race's start (epoch ms; steady s)
  auto push = [&](const std::string &name, const std::string &json) {
    std::lock_guard<std::mutex> l(_m);
    _in.push_back({name, json, now_steady()});
  };
  auto freq_data = [&] {
    std::string s = "{\"fdata\":[";
    char b[96];
    for (int n = 0; n < N; n++) {
      std::snprintf(b, sizeof b, "%s{\"band\":null,\"channel\":null,\"frequency\":%.0f}", n ? "," : "", nodes[static_cast<size_t>(n)].freq);
      s += b;
    }
    push("frequency_data", s + "]}");
  };
  auto levels = [&] {
    std::vector<double> e, x;
    for (const auto &n : nodes) e.push_back(n.enter), x.push_back(n.exit);
    push("enter_and_exit_at_levels", "{\"enter_at_levels\":" + list(e) + ",\"exit_at_levels\":" + list(x) + "}");
  };
  auto status_ev = [&] { push("race_status", "{\"race_status\":" + std::to_string(race_status) + "}"); };
  // every flying quad: in the air, laps of its own pace (a little uneven); on the ground until the start in a race
  auto take_off = [&](Node &x, double at) { x.next = at + 2 + 2 * uni(rng); };

  set_status("connected (simulated RotorHazard)");
  _connected = true;
  push("connect", "");
  double beat = 0;
  while (_run) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const double t = now_steady();
    // ---- what Play League sent
    std::deque<std::string> cmds;
    {
      std::lock_guard<std::mutex> l(_m);
      cmds.swap(_out);
    }
    for (const std::string &p : cmds) {  // 42["name",{json}]
      const size_t a = p.find('"'), b = a == std::string::npos ? a : p.find('"', a + 1);
      if (b == std::string::npos) continue;
      const std::string name = p.substr(a + 1, b - a - 1);
      const std::string j = p.size() > b + 2 ? p.substr(b + 2, p.size() - b - 3) : "";
      const int node = static_cast<int>(num_of(j, "node"));
      Node *x = node >= 0 && node < N ? &nodes[static_cast<size_t>(node)] : nullptr;
      if (name == "set_frequency" && x) {
        x->freq = num_of(j, "frequency");
        if (!x->flying) take_off(*x, t);
        x->flying = x->freq > 0;
      } else if (name == "set_enter_at_level" && x) {
        x->enter = num_of(j, "enter_at_level");
      } else if (name == "set_exit_at_level" && x) {
        x->exit = num_of(j, "exit_at_level");
      } else if (name == "load_data") {
        if (j.find("frequency_data") != std::string::npos) freq_data();
        if (j.find("race_status") != std::string::npos) status_ev();
        if (j.find("enter_and_exit_at_levels") != std::string::npos) levels();
      } else if (name == "stage_race") {
        start_ms = num_of(j, "start_time_epoch_ms");
        if (start_ms <= 0) start_ms = now_epoch_ms() + 3000;
        start_s = t + (start_ms - now_epoch_ms()) / 1000;
        race_status = 3;
        for (auto &n : nodes) n.next = 0, n.crossing = false;  // landed at the start gate
        push("stage_ready", "{\"server_start_epoch_ms\":" + std::to_string(static_cast<long long>(start_ms)) + "}");
        status_ev();
      } else if (name == "stop_race") {
        race_status = 2;
        status_ev();
      } else if (name == "discard_laps") {
        if (race_status != 3 && race_status != 1) {
          race_status = 0;
          status_ev();
        }
      }
    }
    // ---- the race starts
    if (race_status == 3 && t >= start_s) {
      race_status = 1;
      status_ev();
      for (auto &n : nodes)
        if (n.flying) take_off(n, t);
    }
    // ---- the quads and the gate
    std::vector<double> rssi, freq;
    for (int n = 0; n < N; n++) {
      Node &x = nodes[static_cast<size_t>(n)];
      double v = x.base + noise(rng);
      if (x.flying && x.next > 0) {
        if (t > x.next + 1.2) x.next += x.pace * (0.92 + 0.16 * uni(rng));  // round again
        const double d = (t - x.next) / 0.35;
        v += (x.peak - x.base) * std::exp(-d * d);
      }
      v = std::max(0.0, std::round(v));
      rssi.push_back(v), freq.push_back(x.freq);
      // a crossing: above enter, until below exit; the pass is its peak (its middle)
      if (!x.crossing && v > x.enter) {
        x.crossing = true;
        x.cross_t0 = t;
        push("node_crossing_change", "{\"node_index\":" + std::to_string(n) + ",\"crossing_flag\":true}");
      } else if (x.crossing && v < x.exit) {
        x.crossing = false;
        push("node_crossing_change", "{\"node_index\":" + std::to_string(n) + ",\"crossing_flag\":false}");
        if (race_status == 1) {
          char b[160];
          std::snprintf(b, sizeof b, "{\"node\":%d,\"frequency\":%.0f,\"timestamp\":%.0f}", n, x.freq, now_epoch_ms() - (t - x.cross_t0) / 2 * 1000);  // its middle
          push("pass_record", b);
        }
      }
    }
    if (t - beat >= 0.1) {
      beat = t;
      push("heartbeat", "{\"current_rssi\":" + list(rssi) + ",\"frequency\":" + list(freq) + "}");
    }
  }
  _connected = false;
}

}  // namespace arx
