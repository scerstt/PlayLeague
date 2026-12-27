#include "league.h"

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <sstream>
#include <random>
#include <set>
#include <tuple>

namespace arx::league {

// ================================================================ scoring
Mode mode_from(const std::string &s) {
  if (s == "laps") return Mode::laps;
  if (s == "timed") return Mode::timed;
  if (s == "best3") return Mode::best3;
  if (s == "unlimited") return Mode::unlimited;
  if (s == "elimination") return Mode::elimination;
  if (s == "koth") return Mode::koth;
  if (s == "target") return Mode::target;
  if (s == "consistency") return Mode::consistency;
  if (s == "relay") return Mode::relay;
  if (s == "pursuit") return Mode::pursuit;
  if (s == "streak") return Mode::streak;
  if (s == "missout") return Mode::elimination;  // miss and out (before 0.9.3.11): elimination by laps, one a lap
  if (s == "mirror") return Mode::mirror;
  if (s == "pitstop") return Mode::pitstop;
  if (s == "clock") return Mode::clock;
  return Mode::practice;
}
std::string team_name(int team) {
  return team >= 1 && team <= 26 ? std::string("Team ") + static_cast<char>('A' + team - 1) : "Team " + std::to_string(team);
}
const char *mode_name(Mode m) {
  switch (m) {
  case Mode::laps: return "laps";
  case Mode::timed: return "timed";
  case Mode::best3: return "best3";
  case Mode::unlimited: return "unlimited";
  case Mode::elimination: return "elimination";
  case Mode::koth: return "koth";
  case Mode::target: return "target";
  case Mode::consistency: return "consistency";
  case Mode::relay: return "relay";
  case Mode::pursuit: return "pursuit";
  case Mode::streak: return "streak";
  case Mode::mirror: return "mirror";
  case Mode::pitstop: return "pitstop";
  case Mode::clock: return "clock";
  default: return "practice";
  }
}

namespace {
constexpr double kInf = std::numeric_limits<double>::infinity();
double or_inf(double v) { return v > 0 ? v : kInf; }
}  // namespace

namespace {
// first to N laps, and the fun modes flown over N laps: the holeshot + N laps (before any time limit)
bool laps_like(Mode m) {
  return m == Mode::laps || m == Mode::target || m == Mode::consistency || m == Mode::relay || m == Mode::pursuit || m == Mode::mirror ||
         m == Mode::pitstop;
}
// elimination by laps, beat the clock: pilots drop out lap by lap until one is left
bool knockout(const Format &f) { return f.mode == Mode::clock || elim_by_laps(f); }
// a team: its number, or a team of one (by slot) for a pilot without one
int team_key(const Run &r) { return r.team > 0 ? r.team : 1000 + r.slot; }
}  // namespace

std::vector<Outcome> score(const Format &f, const std::vector<Run> &runs, double now_s) {
  std::vector<Outcome> out(runs.size());
  // relay: the team's legs go round its pilots in slot order, `rounds` times; each leg (the holeshot + `laps`
  // laps) starts when the leg before it finished; a pilot's passes outside their own legs do not count
  std::vector<std::vector<std::vector<size_t>>> legs(runs.size());  // per run: each of its legs' passes (indices)
  std::vector<std::vector<double>> leg_from(runs.size());          // per run: when each of its legs started (kInf: not yet)
  const int rounds = std::max(1, f.rounds);
  if (f.mode == Mode::relay) {
    std::vector<int> keys;
    for (const Run &r : runs)
      if (std::find(keys.begin(), keys.end(), team_key(r)) == keys.end()) keys.push_back(team_key(r));
    for (int key : keys) {
      std::vector<size_t> who;  // still racing (a DNF / DQ pilot's legs are skipped: the next teammate flies)
      for (size_t i = 0; i < runs.size(); i++)
        if (team_key(runs[i]) == key && runs[i].status == "ok") who.push_back(i);
      std::stable_sort(who.begin(), who.end(), [&](size_t a, size_t b) { return runs[a].slot < runs[b].slot; });
      double h = 0;  // the team's first leg starts with the race
      for (int rd = 0; rd < rounds; rd++)
        for (size_t i : who) {
          leg_from[i].push_back(h);
          std::vector<size_t> got;
          if (h != kInf)
            for (size_t k = 0; k < runs[i].passes.size() && static_cast<int>(got.size()) <= f.laps; k++) {
              const Pass &x = runs[i].passes[k];
              if (!x.removed && (h <= 0 || x.t > h)) got.push_back(k);
            }
          h = static_cast<int>(got.size()) == f.laps + 1 ? runs[i].passes[got.back()].t : kInf;
          legs[i].push_back(std::move(got));
        }
    }
  }
  for (size_t r = 0; r < runs.size(); r++) {
    const Run &run = runs[r];
    Outcome &o = out[r];
    o.counted.assign(run.passes.size(), false);
    if (f.mode == Mode::relay) {  // laps only within a leg (the time between two legs is not a lap)
      o.from_s = -1;
      std::vector<double> p;
      bool all = !legs[r].empty();
      for (size_t g = 0; g < legs[r].size(); g++) {
        const auto &leg = legs[r][g];
        const bool full = static_cast<int>(leg.size()) == f.laps + 1;
        all = all && full;
        if (leg_from[r][g] != kInf && o.from_s < 0 && !full) o.from_s = leg_from[r][g];  // the leg flying (or next)
        if (full) o.legs_done++;
        for (size_t k = 0; k < leg.size(); k++) {
          o.counted[leg[k]] = true;
          const double t = run.passes[leg[k]].t;
          p.push_back(t);
          if (k == 0) continue;
          const double lap = t - run.passes[leg[k - 1]].t;
          o.lap_times.push_back(lap);
          o.lap_at.push_back(t);
          if (o.best_s == 0 || lap < o.best_s) o.best_s = lap;
          o.last_s = lap;
        }
      }
      o.laps = static_cast<int>(o.lap_times.size());
      if (!p.empty()) o.holeshot_s = p.front(), o.total_s = p.back();
      if (all) {
        o.finished = true;
        o.finish_s = p.back();
        o.from_s = leg_from[r].back();
      }
      o.leg = o.finished ? 2 : o.from_s >= 0 ? 1 : 0;
      continue;
    }
    std::vector<double> p;  // the passes that count, in order
    for (size_t i = 0; i < run.passes.size(); i++) {
      const Pass &x = run.passes[i];
      if (x.removed) continue;
      bool take = true;
      if (laps_like(f.mode)) take = static_cast<int>(p.size()) <= f.laps && (f.cap_s <= 0 || x.t <= f.cap_s);  // the holeshot + laps laps (before any time limit)
      else if (f.mode == Mode::timed || f.mode == Mode::best3) take = p.empty() || p.back() <= f.time_s;  // + the lap at the horn
      else if (f.mode == Mode::koth || f.mode == Mode::streak) take = x.t <= f.time_s;  // decided at the horn
      if (!take) continue;
      o.counted[i] = true;
      p.push_back(x.t);
    }
    if (p.empty()) continue;
    o.holeshot_s = p[0];
    o.total_s = p.back();
    for (size_t i = 1; i < p.size(); i++) {
      const double lap = p[i] - p[i - 1];
      if (f.mode == Mode::unlimited && f.max_lap_s > 0 && lap > f.max_lap_s) continue;  // a break: this pass starts again
      o.lap_times.push_back(lap);
      o.lap_at.push_back(p[i]);
      if (o.best_s == 0 || lap < o.best_s) o.best_s = lap;
      o.last_s = lap;
    }
    o.laps = static_cast<int>(o.lap_times.size());
    for (size_t i = 2; i < o.lap_times.size(); i++) {
      // unlimited: only laps flown one after the other (no break between them)
      auto joined = [&](size_t k) { return std::fabs(o.lap_at[k] - o.lap_times[k] - o.lap_at[k - 1]) < 1e-6; };
      if (f.mode == Mode::unlimited && (!joined(i - 1) || !joined(i))) continue;
      const double s3 = o.lap_times[i - 2] + o.lap_times[i - 1] + o.lap_times[i];
      if (o.best3_s == 0 || s3 < o.best3_s) o.best3_s = s3;
    }
    if (laps_like(f.mode) && o.laps >= f.laps) {
      o.finished = true;
      o.finish_s = p[static_cast<size_t>(f.laps)];
    } else if ((f.mode == Mode::timed || f.mode == Mode::best3) && p.back() > f.time_s && p.size() > 1) {
      o.finished = true;
      o.finish_s = p.back();
    }
  }

  // the fun modes' measures
  if (f.mode == Mode::streak)  // runs of laps under the limit
    for (Outcome &o : out) {
      int cur = 0;
      for (double l : o.lap_times) {
        cur = l < f.limit_s ? cur + 1 : 0;
        o.streak = std::max(o.streak, cur);
      }
      o.streak_now = cur;
    }
  if (f.mode == Mode::clock)  // lap k under its limit, and back through the gate before the next limit runs out
    for (size_t r = 0; r < runs.size(); r++) {
      Outcome &o = out[r];
      auto lim = [&](int k) { return std::max(1.0, f.limit_s - (k - 1) * f.step_s); };
      for (int k = 1; k <= o.laps && !o.out_lap; k++)
        if (o.lap_times[static_cast<size_t>(k - 1)] > lim(k)) o.out_lap = k;
      if (o.out_lap) continue;
      o.limit_next = lim(o.laps + 1);
      const bool off = std::find(o.counted.begin(), o.counted.end(), true) != o.counted.end();  // took off
      const double since = o.laps ? o.lap_at.back() : o.holeshot_s;
      if (off ? now_s - since > o.limit_next : now_s > lim(1)) o.out_lap = o.laps + 1;
    }
  if (elim_by_laps(f)) {  // every `laps` laps after the grace laps, the last of those still in to complete it is out
    std::vector<size_t> in;
    for (size_t r = 0; r < runs.size(); r++)
      if (runs[r].status == "ok") in.push_back(r);
    const int every = std::max(1, f.laps);
    for (int k = std::max(0, f.grace) + every; in.size() > 1; k += every) {
      size_t last = 0, miss = 0;
      int missing = 0;
      double lt = -kInf;
      for (size_t r : in) {
        if (out[r].laps >= k) {
          const double t = out[r].lap_at[static_cast<size_t>(k - 1)];
          if (t > lt) lt = t, last = r;
        } else {
          missing++, miss = r;
        }
      }
      if (missing > 1) break;  // lap k is not over yet
      const size_t gone = missing ? miss : last;
      out[gone].out_lap = k;
      in.erase(std::find(in.begin(), in.end(), gone));
    }
  }
  if (f.mode == Mode::mirror) {  // each lap against the leader's lap of the same number
    size_t lead = runs.size();
    for (size_t r = 0; r < runs.size() && lead == runs.size(); r++)
      if (runs[r].team == -1) lead = r;
    if (lead < runs.size()) {
      out[lead].leader = true;
      for (size_t r = 0; r < runs.size(); r++) {
        if (r == lead) continue;
        const size_t n = std::min(out[r].lap_times.size(), out[lead].lap_times.size());
        double d = 0;
        for (size_t k = 0; k < n; k++) d += std::fabs(out[r].lap_times[k] - out[lead].lap_times[k]);
        out[r].compared = static_cast<int>(n);
        out[r].score_s = n ? d / static_cast<double>(n) : 0;
      }
    }
  }
  if (f.mode == Mode::pitstop)
    for (size_t r = 0; r < runs.size(); r++) {
      Outcome &o = out[r];
      if (runs[r].watched) {  // the stop: the video gone (battery out) soon after a gate pass, before the last lap
        const bool started = std::find(o.counted.begin(), o.counted.end(), true) != o.counted.end();  // the holeshot is in
        for (const auto &[a, b] : runs[r].off) {
          if (b - a < kPitOffMinS || !started || a < o.holeshot_s) continue;
          const size_t n = static_cast<size_t>(std::upper_bound(o.lap_at.begin(), o.lap_at.end(), a) - o.lap_at.begin());  // laps done
          const double gate = n ? o.lap_at[n - 1] : o.holeshot_s;
          if (a - gate > kPitNearGateS || static_cast<int>(n) >= f.laps) continue;
          o.pit_lap = static_cast<int>(n) + 1;
          o.stop_s = b - a;
          o.stop_pen_s = f.limit_s > 0 ? std::max(0.0, o.stop_s - f.limit_s) : 0;
          break;
        }
        continue;
      }
      // not watched (RotorHazard with USB video, timing only): the longest lap, when clearly over the usual lap
      if (o.laps < 2) continue;
      const size_t m = static_cast<size_t>(std::max_element(o.lap_times.begin(), o.lap_times.end()) - o.lap_times.begin());
      std::vector<double> rest;
      for (size_t k = 0; k < o.lap_times.size(); k++)
        if (k != m) rest.push_back(o.lap_times[k]);
      std::sort(rest.begin(), rest.end());
      const double usual = rest[rest.size() / 2];
      if (o.lap_times[m] - usual < kPitMinS) continue;
      o.pit_lap = static_cast<int>(m) + 1;
      o.stop_s = o.lap_times[m] - usual;
      o.stop_pen_s = f.limit_s > 0 ? std::max(0.0, o.stop_s - f.limit_s) : 0;
    }
  for (size_t r = 0; r < runs.size(); r++) {
    Outcome &o = out[r];
    if (f.mode == Mode::target && runs[r].target_s > 0 && o.laps > 0) {
      double d = 0;
      for (double l : o.lap_times) d += std::fabs(l - runs[r].target_s);
      o.score_s = d / o.laps;
    } else if (f.mode == Mode::consistency && o.laps > 0) {
      o.score_s = *std::max_element(o.lap_times.begin(), o.lap_times.end()) - *std::min_element(o.lap_times.begin(), o.lap_times.end());
    }
  }
  if (f.mode == Mode::koth) {  // the crown: each new fastest lap takes it; its holder's time counts to the horn (or now)
    struct Ev {
      double t, lap;
      size_t r;
    };
    std::vector<Ev> ev;
    for (size_t r = 0; r < runs.size(); r++)
      if (runs[r].status == "ok")
        for (size_t k = 0; k < out[r].lap_times.size(); k++) ev.push_back({out[r].lap_at[k], out[r].lap_times[k], r});
    std::stable_sort(ev.begin(), ev.end(), [](const Ev &a, const Ev &b) { return a.t < b.t; });
    double best = kInf, since = 0;
    size_t king = runs.size();
    const double end = std::min(now_s, f.time_s);
    for (const Ev &e : ev) {
      if (e.t > end || e.lap >= best) continue;  // a tie keeps the crown with whoever set it first
      if (king < runs.size()) out[king].crown_s += e.t - since;
      king = e.r, since = e.t, best = e.lap;
    }
    if (king < runs.size()) {
      out[king].crown_s += std::max(0.0, end - since);
      out[king].king = true;
    }
  }

  // positions: racing pilots by the format, then DNF, then DQ
  std::vector<size_t> order(runs.size());
  for (size_t i = 0; i < order.size(); i++) order[i] = i;
  auto group = [&](size_t i) { return runs[i].status == "dq" ? 3 : runs[i].status == "dns" ? 2 : runs[i].status == "dnf" ? 1 : 0; };
  auto total = [&](size_t i) { return out[i].laps || out[i].holeshot_s ? out[i].total_s + runs[i].penalty_s : kInf; };
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    const Outcome &A = out[a], &B = out[b];
    if (group(a) != group(b)) return group(a) < group(b);
    if (group(a) == 0) {
      switch (f.mode) {
      case Mode::laps:
        if (A.finished != B.finished) return A.finished;
        if (A.finished) return A.finish_s + runs[a].penalty_s < B.finish_s + runs[b].penalty_s;
        break;
      case Mode::best3: {
        const double x = A.best3_s > 0 ? A.best3_s + runs[a].penalty_s : kInf, y = B.best3_s > 0 ? B.best3_s + runs[b].penalty_s : kInf;
        if (x != y) return x < y;
        if (A.laps != B.laps) return A.laps > B.laps;
        if (A.best_s != B.best_s) return or_inf(A.best_s) < or_inf(B.best_s);
        break;
      }
      case Mode::practice:
      case Mode::unlimited:
        if (A.best_s != B.best_s) return or_inf(A.best_s) < or_inf(B.best_s);
        break;
      case Mode::streak:
        if (A.streak != B.streak) return A.streak > B.streak;
        if (A.best_s != B.best_s) return or_inf(A.best_s) < or_inf(B.best_s);
        break;
      case Mode::elimination:  // by laps (by time: the app ranks it by rounds, elim_rank)
        if (f.every_s > 0) break;
        [[fallthrough]];
      case Mode::clock: {  // still in first, then the latest out
        const int x = A.out_lap ? A.out_lap : 1 << 20, y = B.out_lap ? B.out_lap : 1 << 20;
        if (x != y) return x > y;
        break;
      }
      case Mode::mirror: {  // the leader is not ranked with the others
        if (A.leader != B.leader) return B.leader;
        if (A.finished != B.finished) return A.finished;
        const double x = A.compared ? A.score_s + runs[a].penalty_s : kInf, y = B.compared ? B.score_s + runs[b].penalty_s : kInf;
        if (x != y) return x < y;
        break;
      }
      case Mode::pitstop: {  // home with a stop first, by time (an overlong stop's excess added), then home without one
        if (A.finished != B.finished) return A.finished;
        if (A.finished && (A.pit_lap > 0) != (B.pit_lap > 0)) return A.pit_lap > 0;
        if (A.finished) return A.finish_s + A.stop_pen_s + runs[a].penalty_s < B.finish_s + B.stop_pen_s + runs[b].penalty_s;
        break;
      }
      case Mode::koth:
        if (A.crown_s != B.crown_s) return A.crown_s > B.crown_s;
        if (A.best_s != B.best_s) return or_inf(A.best_s) < or_inf(B.best_s);
        break;
      case Mode::target:
      case Mode::consistency: {  // all laps flown first, then the smallest number (no target / no lap: last)
        if (A.finished != B.finished) return A.finished;
        const double x = A.laps && (f.mode == Mode::consistency || runs[a].target_s > 0) ? A.score_s + runs[a].penalty_s : kInf;
        const double y = B.laps && (f.mode == Mode::consistency || runs[b].target_s > 0) ? B.score_s + runs[b].penalty_s : kInf;
        if (A.finished && x != y) return x < y;
        break;
      }
      default:
        break;
      }
    }
    if (A.laps != B.laps) return A.laps > B.laps;
    if (total(a) != total(b)) return total(a) < total(b);
    return runs[a].slot < runs[b].slot;
  });
  for (size_t k = 0; k < order.size(); k++) out[order[k]].position = static_cast<int>(k) + 1;

  if (team_mode(f.mode)) {  // teams: home first by the team's time, then by laps flown; teammates share the place
    struct T {
      int key;
      std::vector<size_t> who;
      double time = 0, total = 0;
      int laps = 0, min_slot = 1 << 30;
      bool done = false, dq = false;
    };
    std::vector<T> teams;
    for (size_t r = 0; r < runs.size(); r++) {
      const int k = team_key(runs[r]);
      auto it = std::find_if(teams.begin(), teams.end(), [&](const T &t) { return t.key == k; });
      if (it == teams.end()) teams.push_back({k, {}}), it = teams.end() - 1;
      it->who.push_back(r);
      it->min_slot = std::min(it->min_slot, runs[r].slot);
      it->dq = it->dq || runs[r].status == "dq";
      if (runs[r].status != "ok") continue;
      it->laps += out[r].laps;
      it->total = std::max(it->total, out[r].total_s + runs[r].penalty_s);
    }
    for (T &t : teams) {
      std::vector<double> fin;  // the members home, with their penalties
      int racing = 0;
      for (size_t r : t.who)
        if (runs[r].status == "ok") {
          racing++;
          if (out[r].finished) fin.push_back(out[r].finish_s + runs[r].penalty_s);
        }
      std::sort(fin.begin(), fin.end());
      // relay: every leg home; pursuit: the second pilot home (a team of one: its pilot)
      const size_t need = f.mode == Mode::relay ? static_cast<size_t>(racing) : static_cast<size_t>(std::min(2, racing));
      if (racing > 0 && fin.size() >= need) t.done = true, t.time = fin[need - 1];
    }
    std::stable_sort(teams.begin(), teams.end(), [](const T &a, const T &b) {
      if (a.dq != b.dq) return b.dq;
      if (a.done != b.done) return a.done;
      if (a.done && a.time != b.time) return a.time < b.time;
      if (a.laps != b.laps) return a.laps > b.laps;
      if (a.total != b.total) return a.total < b.total;
      return a.min_slot < b.min_slot;
    });
    for (size_t k = 0; k < teams.size(); k++)
      for (size_t r : teams[k].who) {
        out[r].position = static_cast<int>(k) + 1;
        out[r].team_s = teams[k].done ? teams[k].time : 0;
        out[r].team_laps = teams[k].laps;
        out[r].team_done = teams[k].done;
      }
  }
  return out;
}

bool over(const Format &f, const std::vector<Run> &runs, const std::vector<Outcome> &out, double t) {
  if (f.mode == Mode::practice || f.mode == Mode::unlimited || (f.mode == Mode::elimination && !elim_by_laps(f)) || runs.empty()) return false;
  bool all = true;
  for (size_t i = 0; i < runs.size(); i++)
    if (runs[i].status == "ok" && !out[i].finished) all = false;
  if (all) return true;
  if (f.mode == Mode::koth || f.mode == Mode::streak) return t >= f.time_s;  // decided at the horn
  if (knockout(f)) {  // one pilot left (racing alone: until they are out too)
    int ok = 0, in = 0;
    for (size_t i = 0; i < runs.size(); i++)
      if (runs[i].status == "ok") ok++, in += out[i].out_lap == 0;
    return ok >= 2 ? in <= 1 : ok == 1 && in == 0;
  }
  if (f.mode == Mode::pursuit) {  // every team home (their third pilot need not finish)
    bool teams = true;
    for (size_t i = 0; i < runs.size(); i++)
      if (runs[i].status == "ok" && !out[i].team_done) teams = false;
    if (teams) return true;
  }
  if (laps_like(f.mode) && f.cap_s > 0 && t >= f.cap_s) return true;  // the time limit
  return (f.mode == Mode::timed || f.mode == Mode::best3) && t > f.time_s + kGraceS;
}

std::string off_text(const Run &r) {
  if (!r.watched) return "";
  std::string s = "w";
  char b[64];
  for (const auto &[x, y] : r.off) {
    std::snprintf(b, sizeof b, ";%.2f-%.2f", x, y);
    s += b;
  }
  return s;
}
void off_parse(Run &r, const std::string &s) {
  r.watched = !s.empty() && s[0] == 'w';
  r.off.clear();
  for (size_t i = s.find(';'); r.watched && i != std::string::npos; i = s.find(';', i + 1)) {
    double x = 0, y = 0;
    if (std::sscanf(s.c_str() + i + 1, "%lf-%lf", &x, &y) == 2 && y > x) r.off.emplace_back(x, y);
  }
}

double grace_t0(const Format &f, const std::vector<Run> &runs, const std::vector<Outcome> &out) {
  if (f.grace <= 0) return 0;
  double t0 = kInf;
  for (size_t i = 0; i < runs.size() && i < out.size(); i++)
    if (runs[i].status == "ok" && out[i].lap_at.size() >= static_cast<size_t>(f.grace)) t0 = std::min(t0, out[i].lap_at[static_cast<size_t>(f.grace - 1)]);
  return t0 == kInf ? -1 : t0;
}

// ================================================================ league points
std::vector<int> parse_points(const std::string &s) {
  std::vector<int> v;
  for (const char *c = s.c_str(); *c;) {
    char *e;
    const long x = std::strtol(c, &e, 10);
    if (e == c) {
      c++;
      continue;
    }
    v.push_back(static_cast<int>(std::clamp(x, 0L, 1000L)));
    c = e;
  }
  if (v.size() > 32) v.resize(32);
  return v;
}

std::string points_text(const std::vector<int> &t) {
  std::string o;
  for (size_t i = 0; i < t.size(); i++) o += (i ? ", " : "") + std::to_string(t[i]);
  return o;
}

std::vector<Standing> tally(const PointsRule &r, const std::vector<Placing> &units) {
  std::map<int64_t, Standing> m;
  auto at = [&](int64_t id) -> Standing & {
    Standing &s = m[id];
    s.pilot_id = id;
    if (s.per_unit.size() < units.size()) s.per_unit.resize(units.size(), 0);
    return s;
  };
  for (size_t u = 0; u < units.size(); u++) {
    const Placing &p = units[u];
    int64_t fastest = 0;
    double fs = 0;
    for (size_t i = 0; i < p.order.size(); i++) {
      Standing &s = at(p.order[i]);
      const int pts = i < r.table.size() ? r.table[i] : 0;
      s.points += pts;
      s.per_unit[u] += pts;
      s.units++;
      if (i == 0) s.wins++;
      if (i < 3) s.podiums++;
      const double b = i < p.best_s.size() ? p.best_s[i] : 0;
      if (b > 0 && (s.best_s == 0 || b < s.best_s)) s.best_s = b;
      if (b > 0 && (fs == 0 || b < fs)) fs = b, fastest = p.order[i];
    }
    if (fastest && r.fastest_bonus > 0) {
      Standing &s = at(fastest);
      s.points += r.fastest_bonus;
      s.per_unit[u] += r.fastest_bonus;
      s.bonuses++;
    }
  }
  std::vector<Standing> out;
  for (auto &[id, s] : m) out.push_back(s);
  std::stable_sort(out.begin(), out.end(), [](const Standing &a, const Standing &b) {
    if (a.points != b.points) return a.points > b.points;
    if (a.wins != b.wins) return a.wins > b.wins;
    if (a.podiums != b.podiums) return a.podiums > b.podiums;
    return or_inf(a.best_s) < or_inf(b.best_s);
  });
  return out;
}

// ================================================================ channels
std::vector<std::string> plan_channels(const std::vector<std::string> &pilot_bands, const std::string &enabled,
                                       const std::vector<Channel> &all, const std::vector<std::string> &preferred) {
  const size_t n = pilot_bands.size();
  std::vector<std::string> res(n);
  if (!n) return res;
  auto can = [&](size_t p, const std::string &ch) {
    return pilot_bands[p].empty() || pilot_bands[p].find(ch[0]) != std::string::npos;
  };
  auto find = [&](const std::string &name) -> const Channel * {
    for (const auto &c : all)
      if (c.name == name) return &c;
    return nullptr;
  };

  // The pilots' own channels (the one each last picked on the Slots page) stay where they can: a real channel,
  // in that pilot's transmitter bands, and not on top of (within 15 MHz of) one kept for an earlier pilot. Only
  // the rest are planned, each as far as possible from the channels already taken.
  std::vector<const Channel *> kept(n, nullptr);
  size_t nk = 0;
  for (size_t p = 0; p < n && p < preferred.size(); p++) {
    const Channel *c = preferred[p].empty() ? nullptr : find(preferred[p]);
    if (!c || !can(p, c->name)) continue;
    bool clash = false;
    for (size_t q = 0; q < p; q++) clash = clash || (kept[q] && std::fabs(kept[q]->mhz - c->mhz) < 15);
    if (!clash) kept[p] = c, nk++;
  }
  if (nk) {
    std::vector<const Channel *> taken;
    for (size_t p = 0; p < n; p++)
      if (kept[p]) res[p] = kept[p]->name, taken.push_back(kept[p]);
    std::vector<size_t> rest;
    for (size_t p = 0; p < n; p++)
      if (!kept[p]) rest.push_back(p);
    std::stable_sort(rest.begin(), rest.end(), [&](size_t a, size_t b) {  // the most restricted transmitters first
      auto width = [&](size_t p) { return pilot_bands[p].empty() ? 99 : pilot_bands[p].size(); };
      return width(a) < width(b);
    });
    for (size_t p : rest) {
      const Channel *pick = nullptr;
      double bg = -1;
      for (int pass = 0; pass < 2 && !pick; pass++)  // the enabled bands first, then any band the pilot can do
        for (const auto &c : all) {
          if (!can(p, c.name) || (pass == 0 && enabled.find(c.name[0]) == std::string::npos)) continue;
          double g = kInf;
          for (const Channel *k : taken) g = std::min(g, std::fabs(k->mhz - c.mhz));
          if (g > bg + 1e-9 || (std::fabs(g - bg) < 1e-9 && c.name[0] == 'R' && pick && pick->name[0] != 'R')) bg = g, pick = &c;
        }
      if (pick) res[p] = pick->name, taken.push_back(pick);
    }
    return res;
  }

  // Raceband: the sets everyone uses
  static const std::vector<std::vector<std::string>> kRace = {
      {"R1"}, {"R1", "R8"}, {"R1", "R5", "R8"}, {"R1", "R3", "R6", "R8"}, {"R1", "R2", "R4", "R6", "R8"},
      {"R1", "R2", "R4", "R5", "R7", "R8"}, {"R1", "R2", "R3", "R5", "R6", "R7", "R8"},
      {"R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8"}};
  bool race = enabled.find('R') != std::string::npos && n <= kRace.size();
  for (size_t p = 0; race && p < n; p++) race = can(p, "R1");
  if (race) {
    for (size_t p = 0; p < n; p++) res[p] = kRace[n - 1][p];
    bool ok = true;
    for (const auto &c : res) ok = ok && find(c);
    if (ok) return res;
  }

  // otherwise: spread out over the enabled bands (greedy: each next channel as far as possible from the others)
  std::vector<const Channel *> cand;
  for (const auto &c : all) {
    if (enabled.find(c.name[0]) == std::string::npos) continue;
    bool dup = false;
    for (const Channel *k : cand) dup = dup || std::fabs(k->mhz - c.mhz) < 3;
    if (!dup) cand.push_back(&c);
  }
  if (cand.empty())
    for (const auto &c : all) cand.push_back(&c);
  std::sort(cand.begin(), cand.end(), [](const Channel *a, const Channel *b) { return a->mhz < b->mhz; });
  auto gap = [](const Channel *c, const std::vector<const Channel *> &set) {
    double g = kInf;
    for (const Channel *k : set) g = std::min(g, std::fabs(k->mhz - c->mhz));
    return g;
  };
  std::vector<const Channel *> chosen;
  if (!cand.empty()) chosen.push_back(cand.front());
  while (chosen.size() < n && chosen.size() < cand.size()) {
    const Channel *best = nullptr;
    double bg = -1;
    for (const Channel *c : cand) {
      if (std::find(chosen.begin(), chosen.end(), c) != chosen.end()) continue;
      const double g = gap(c, chosen);
      if (g > bg) bg = g, best = c;
    }
    chosen.push_back(best);
  }
  std::sort(chosen.begin(), chosen.end(), [](const Channel *a, const Channel *b) { return a->mhz < b->mhz; });

  // hand them out, the most restricted pilots first
  std::vector<size_t> who(n);
  for (size_t i = 0; i < n; i++) who[i] = i;
  std::stable_sort(who.begin(), who.end(), [&](size_t a, size_t b) {
    auto width = [&](size_t p) { return pilot_bands[p].empty() ? 99 : pilot_bands[p].size(); };
    return width(a) < width(b);
  });
  std::vector<const Channel *> used;
  for (size_t p : who) {
    const Channel *pick = nullptr;
    for (const Channel *c : chosen)
      if (!pick && can(p, c->name) && std::find(used.begin(), used.end(), c) == used.end()) pick = c;
    if (!pick) {  // nothing in the plan suits this transmitter: the furthest-away channel it can do
      double bg = -1;
      for (const auto &c : all)
        if (can(p, c.name) && gap(&c, used) > bg) bg = gap(&c, used), pick = &c;
    }
    if (!pick && !chosen.empty()) pick = chosen[used.size() % chosen.size()];
    if (pick) {
      used.push_back(pick);
      res[p] = pick->name;
    }
  }
  return res;
}

std::vector<std::string> plan_one_adapter(const std::vector<std::string> &pilot_bands, const std::vector<Channel> &all,
                                          const std::vector<std::string> &preferred, double span_mhz) {
  const size_t n = pilot_bands.size();
  if (n < 1 || n > 4) return {};
  auto can = [&](size_t p, const Channel &c) {
    return pilot_bands[p].empty() || pilot_bands[p].find(c.name[0]) != std::string::npos;
  };
  auto find = [&](const std::string &name) -> const Channel * {
    for (const auto &c : all)
      if (c.name == name) return &c;
    return nullptr;
  };
  // the smallest gap between these channels; -1: they don't fit the view
  auto gap = [&](const std::vector<const Channel *> &v) {
    double g = kInf;
    for (size_t i = 0; i < v.size(); i++)
      for (size_t j = 0; j < i; j++) {
        const double d = std::fabs(v[i]->mhz - v[j]->mhz);
        if (d > span_mhz) return -1.0;
        g = std::min(g, d);
      }
    return g;
  };
  auto names = [](const std::vector<const Channel *> &v) {
    std::vector<std::string> r;
    for (const Channel *c : v) r.push_back(c->name);
    return r;
  };

  // what they have, when it fits
  std::vector<const Channel *> v;
  for (size_t p = 0; p < n && p < preferred.size(); p++)
    if (const Channel *c = find(preferred[p]); c && can(p, *c)) v.push_back(c);
  if (v.size() == n && gap(v) >= 15) return names(v);
  if (n == 1) return {};  // one pilot: any channel does

  // the usual sets, in an order that suits everyone's transmitter
  static const std::vector<std::vector<std::string>> kSets = {{"F1", "F4"}, {"F1", "R4", "F4"}, {"F1", "F2", "F3", "F4"}};
  v.clear();
  for (const auto &c : kSets[n - 2])
    if (const Channel *f = find(c)) v.push_back(f);
  if (v.size() == n && gap(v) >= 15) {
    std::vector<size_t> at(n);
    for (size_t i = 0; i < n; i++) at[i] = i;
    do {
      std::vector<const Channel *> w;
      for (size_t p = 0; p < n && can(p, *v[at[p]]); p++) w.push_back(v[at[p]]);
      if (w.size() == n) return names(w);
    } while (std::next_permutation(at.begin(), at.end()));
  }

  // otherwise whatever the transmitters can do, with the widest smallest gap
  std::vector<const Channel *> cur, best;
  double bg = 15 - 1e-9;
  std::function<void()> next = [&] {
    if (cur.size() == n) {
      bg = gap(cur) + 1e-9, best = cur;
      return;
    }
    for (const auto &c : all) {
      if (!can(cur.size(), c)) continue;
      cur.push_back(&c);
      if (gap(cur) > bg) next();
      cur.pop_back();
    }
  };
  next();
  return names(best);
}

// ================================================================ brackets
namespace {
BracketHeat bh(int round, const char *label, std::vector<BracketSource> from, std::vector<int> places, bool final = false) {
  BracketHeat h;
  h.round = round;
  h.label = label;
  h.from = std::move(from);
  h.places = std::move(places);
  h.final = final;
  return h;
}
BracketSource seed(int s) { return {0, s}; }
BracketSource at(int heat, int pos) { return {heat, pos}; }
}  // namespace

int bracket_size_for(int pilots) { return pilots <= 4 ? 4 : pilots <= 8 ? 8 : 16; }

std::vector<BracketHeat> bracket_template(const std::string &type, int size) {
  if (type == "final" || size == 4)
    return {bh(1, "Final", {seed(1), seed(2), seed(3), seed(4)}, {1, 2, 3, 4}, true)};
  if (type == "single" && size == 8)
    return {bh(1, "Heat 1", {seed(1), seed(4), seed(5), seed(8)}, {0, 0, 5, 7}),
            bh(1, "Heat 2", {seed(2), seed(3), seed(6), seed(7)}, {0, 0, 6, 8}),
            bh(2, "Final", {at(1, 1), at(1, 2), at(2, 1), at(2, 2)}, {1, 2, 3, 4}, true)};
  if (type == "single" && size == 16)
    return {bh(1, "Heat 1", {seed(1), seed(8), seed(9), seed(16)}, {0, 0, 9, 13}),
            bh(1, "Heat 2", {seed(4), seed(5), seed(12), seed(13)}, {0, 0, 10, 14}),
            bh(1, "Heat 3", {seed(2), seed(7), seed(10), seed(15)}, {0, 0, 11, 15}),
            bh(1, "Heat 4", {seed(3), seed(6), seed(11), seed(14)}, {0, 0, 12, 16}),
            bh(2, "Semi-final 1", {at(1, 1), at(1, 2), at(2, 1), at(2, 2)}, {0, 0, 5, 7}),
            bh(2, "Semi-final 2", {at(3, 1), at(3, 2), at(4, 1), at(4, 2)}, {0, 0, 6, 8}),
            bh(3, "Final", {at(5, 1), at(5, 2), at(6, 1), at(6, 2)}, {1, 2, 3, 4}, true)};
  if (type == "double" && size == 8)  // MultiGP 8-pilot double elimination
    return {bh(1, "Upper · Heat 1", {seed(1), seed(4), seed(5), seed(8)}, {0, 0, 0, 0}),
            bh(1, "Upper · Heat 2", {seed(2), seed(3), seed(6), seed(7)}, {0, 0, 0, 0}),
            bh(2, "Lower · Heat 3", {at(1, 3), at(1, 4), at(2, 3), at(2, 4)}, {0, 0, 7, 8}),
            bh(2, "Upper · Heat 4", {at(1, 1), at(1, 2), at(2, 1), at(2, 2)}, {0, 0, 0, 0}),
            bh(3, "Lower final", {at(3, 1), at(3, 2), at(4, 3), at(4, 4)}, {0, 0, 5, 6}),
            bh(4, "Final", {at(4, 1), at(4, 2), at(5, 1), at(5, 2)}, {1, 2, 3, 4}, true)};
  if (type == "double" && size == 16)  // MultiGP 16-pilot double elimination
    return {bh(1, "Upper · Heat 1", {seed(1), seed(8), seed(9), seed(16)}, {0, 0, 0, 0}),
            bh(1, "Upper · Heat 2", {seed(4), seed(5), seed(12), seed(13)}, {0, 0, 0, 0}),
            bh(1, "Upper · Heat 3", {seed(2), seed(7), seed(10), seed(15)}, {0, 0, 0, 0}),
            bh(1, "Upper · Heat 4", {seed(3), seed(6), seed(11), seed(14)}, {0, 0, 0, 0}),
            bh(2, "Lower · Heat 5", {at(1, 3), at(1, 4), at(2, 3), at(2, 4)}, {0, 0, 13, 14}),
            bh(2, "Lower · Heat 6", {at(3, 3), at(3, 4), at(4, 3), at(4, 4)}, {0, 0, 15, 16}),
            bh(2, "Upper · Heat 7", {at(1, 1), at(1, 2), at(2, 1), at(2, 2)}, {0, 0, 0, 0}),
            bh(2, "Upper · Heat 8", {at(3, 1), at(3, 2), at(4, 1), at(4, 2)}, {0, 0, 0, 0}),
            bh(3, "Lower · Heat 9", {at(5, 1), at(5, 2), at(8, 3), at(8, 4)}, {0, 0, 9, 10}),
            bh(3, "Lower · Heat 10", {at(6, 1), at(6, 2), at(7, 3), at(7, 4)}, {0, 0, 11, 12}),
            bh(3, "Upper final", {at(7, 1), at(7, 2), at(8, 1), at(8, 2)}, {0, 0, 0, 0}),
            bh(4, "Lower · Heat 12", {at(9, 1), at(9, 2), at(10, 1), at(10, 2)}, {0, 0, 7, 8}),
            bh(5, "Lower final", {at(12, 1), at(12, 2), at(11, 3), at(11, 4)}, {0, 0, 5, 6}),
            bh(6, "Final", {at(11, 1), at(11, 2), at(13, 1), at(13, 2)}, {1, 2, 3, 4}, true)};
  return {};
}

// ---- 1v1 duel brackets, generated for any power of two up to 32
// Seeds meet in the usual order (1 v 16, 8 v 9, ...) so the top seeds can only meet late. Double elimination:
// upper-bracket losers drop to the lower bracket (crossed, to avoid quick rematches); the lower final's winner
// meets the upper final's winner in the grand final.
int duel_size_for(int pilots) {
  int s = 2;
  while (s < pilots && s < 32) s *= 2;
  return s;
}

namespace {
std::vector<int> seed_order(int n) {
  std::vector<int> o = {1};
  while (static_cast<int>(o.size()) < n) {
    const int m = static_cast<int>(o.size()) * 2;
    std::vector<int> x;
    for (int s : o) x.push_back(s), x.push_back(m + 1 - s);
    o = x;
  }
  return o;
}
struct Node {
  int stage;
  std::string label;
  std::vector<std::pair<int, int>> from;  // (node index + 1, position) or (0, seed)
  std::vector<int> places;
  bool final = false;
};
}  // namespace

std::vector<BracketHeat> duel_template(const std::string &type, int size) {
  if (size < 2 || size > 32 || (size & (size - 1))) return {};
  std::vector<Node> n;
  auto add = [&](int stage, std::string label, std::vector<std::pair<int, int>> from, std::vector<int> places, bool final = false) {
    n.push_back({stage, std::move(label), std::move(from), std::move(places), final});
    return static_cast<int>(n.size());  // 1-based node id
  };
  int k = 0;
  while ((1 << k) < size) k++;
  const std::vector<int> order = seed_order(size);
  const bool dbl = type == "double" && size >= 4;
  if (size == 2) {
    add(1, "Final", {{0, 1}, {0, 2}}, {1, 2}, true);
  } else if (!dbl) {
    std::vector<int> cur;
    for (int r = 1; r <= k; r++) {
      const int m = size >> r;  // duels this round
      std::vector<int> next;
      for (int i = 0; i < m; i++) {
        std::vector<std::pair<int, int>> from = r == 1 ? std::vector<std::pair<int, int>>{{0, order[2 * i]}, {0, order[2 * i + 1]}}
                                                       : std::vector<std::pair<int, int>>{{cur[2 * i], 1}, {cur[2 * i + 1], 1}};
        const bool fin = r == k;
        const std::string label = fin ? "Final" : r == k - 1 ? "Semi-final " + std::to_string(i + 1)
                                                             : "Round " + std::to_string(r) + " · Duel " + std::to_string(i + 1);
        next.push_back(add(r, label, from, fin ? std::vector<int>{1, 2} : std::vector<int>{0, m + 1 + i}, fin));
      }
      cur = next;
    }
  } else {
    // upper bracket: the losers go down (place 0 on both positions)
    std::vector<std::vector<int>> wb(k + 1);
    for (int r = 1; r <= k; r++) {
      const int m = size >> r;
      for (int i = 0; i < m; i++) {
        std::vector<std::pair<int, int>> from = r == 1 ? std::vector<std::pair<int, int>>{{0, order[2 * i]}, {0, order[2 * i + 1]}}
                                                       : std::vector<std::pair<int, int>>{{wb[r - 1][2 * i], 1}, {wb[r - 1][2 * i + 1], 1}};
        wb[r].push_back(add(r, r == k ? "Upper final" : "Upper · Round " + std::to_string(r) + " · Duel " + std::to_string(i + 1), from, {0, 0}));
      }
    }
    // lower bracket: round 1 pairs the first upper losers, then each round takes the next upper losers in
    // (drop), then pairs its winners (pair), until the lower final
    std::vector<std::vector<int>> lb_rounds;  // in the order they are flown: their losers are knocked out
    int lr = 1;
    std::vector<int> lb;
    for (size_t i = 0; i + 1 < wb[1].size(); i += 2)
      lb.push_back(add(2, "Lower · Round 1 · Duel " + std::to_string(i / 2 + 1), {{wb[1][i], 2}, {wb[1][i + 1], 2}}, {0, 0}));
    lb_rounds.push_back(lb);
    for (int r = 2; r <= k; r++) {
      std::vector<int> drop;
      const size_t m = lb.size();
      lr++;
      for (size_t i = 0; i < m; i++) {
        const bool last = r == k;
        drop.push_back(add(2 * r - 1, last ? "Lower final" : "Lower · Round " + std::to_string(lr) + " · Duel " + std::to_string(i + 1),
                           {{lb[i], 1}, {wb[r][m - 1 - i], 2}}, {0, 0}));
      }
      lb_rounds.push_back(drop);
      lb = drop;
      if (lb.size() > 1) {
        std::vector<int> pair;
        lr++;
        for (size_t i = 0; i + 1 < lb.size(); i += 2)
          pair.push_back(add(2 * r, "Lower · Round " + std::to_string(lr) + " · Duel " + std::to_string(i / 2 + 1), {{lb[i], 1}, {lb[i + 1], 1}}, {0, 0}));
        lb_rounds.push_back(pair);
        lb = pair;
      }
    }
    add(2 * k, "Grand final", {{wb[k][0], 1}, {lb[0], 1}}, {1, 2}, true);
    // places for the lower bracket's losers: the first knocked out finish last
    int place = size;
    for (const auto &round : lb_rounds) {
      const int c = static_cast<int>(round.size());
      for (int i = 0; i < c; i++) n[static_cast<size_t>(round[i] - 1)].places[1] = place - c + 1 + i;
      place -= c;
    }
  }
  // number the heats in the order they are flown (stage, then as made); sources follow
  std::vector<size_t> idx(n.size());
  for (size_t i = 0; i < idx.size(); i++) idx[i] = i;
  std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return n[a].stage < n[b].stage; });
  std::vector<int> num(n.size());
  for (size_t i = 0; i < idx.size(); i++) num[idx[i]] = static_cast<int>(i) + 1;
  std::vector<BracketHeat> out;
  for (size_t i : idx) {
    BracketHeat h;
    h.round = n[i].stage;
    h.label = n[i].label;
    for (const auto &[node, pos] : n[i].from) h.from.push_back(node ? BracketSource{num[static_cast<size_t>(node - 1)], pos} : BracketSource{0, pos});
    h.places = n[i].places;
    h.final = n[i].final;
    out.push_back(h);
  }
  return out;
}

// ================================================================ store
namespace {
const char *kSchema = R"SQL(
PRAGMA foreign_keys = ON;
CREATE TABLE IF NOT EXISTS pilots (
  id INTEGER PRIMARY KEY, name TEXT NOT NULL, callsign TEXT NOT NULL DEFAULT '', club TEXT NOT NULL DEFAULT '',
  bands TEXT NOT NULL DEFAULT '', channel TEXT NOT NULL DEFAULT '', archived INTEGER NOT NULL DEFAULT 0,
  created TEXT NOT NULL DEFAULT (datetime('now', 'localtime')));
CREATE TABLE IF NOT EXISTS events (
  id INTEGER PRIMARY KEY, name TEXT NOT NULL, date TEXT NOT NULL DEFAULT (date('now', 'localtime')),
  heat_size INTEGER NOT NULL DEFAULT 4, qual_mode TEXT NOT NULL DEFAULT 'laps', qual_time_s REAL NOT NULL DEFAULT 120,
  main_mode TEXT NOT NULL DEFAULT 'laps', main_laps INTEGER NOT NULL DEFAULT 3, status TEXT NOT NULL DEFAULT 'open',
  created TEXT NOT NULL DEFAULT (datetime('now', 'localtime')));
CREATE TABLE IF NOT EXISTS entrants (
  event_id INTEGER NOT NULL REFERENCES events(id) ON DELETE CASCADE, pilot_id INTEGER NOT NULL REFERENCES pilots(id),
  seed INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (event_id, pilot_id));
CREATE TABLE IF NOT EXISTS heats (
  id INTEGER PRIMARY KEY, event_id INTEGER NOT NULL REFERENCES events(id) ON DELETE CASCADE,
  kind TEXT NOT NULL DEFAULT 'qualifying', round INTEGER NOT NULL DEFAULT 1, number INTEGER NOT NULL DEFAULT 1,
  status TEXT NOT NULL DEFAULT 'pending');
CREATE TABLE IF NOT EXISTS heat_pilots (
  heat_id INTEGER NOT NULL REFERENCES heats(id) ON DELETE CASCADE, slot INTEGER NOT NULL,
  pilot_id INTEGER NOT NULL REFERENCES pilots(id), channel TEXT NOT NULL DEFAULT '', PRIMARY KEY (heat_id, slot));
CREATE TABLE IF NOT EXISTS races (
  id INTEGER PRIMARY KEY, heat_id INTEGER, event_id INTEGER, mode TEXT NOT NULL, laps INTEGER, time_s REAL,
  started TEXT, confirmed TEXT NOT NULL DEFAULT (datetime('now', 'localtime')));
CREATE TABLE IF NOT EXISTS results (
  race_id INTEGER NOT NULL REFERENCES races(id) ON DELETE CASCADE, slot INTEGER NOT NULL, pilot_id INTEGER,
  name TEXT, channel TEXT, position INTEGER, laps INTEGER, total_s REAL, best_s REAL, best3_s REAL, holeshot_s REAL,
  finished INTEGER, status TEXT, penalty_s REAL, PRIMARY KEY (race_id, slot));
CREATE TABLE IF NOT EXISTS passes (
  race_id INTEGER NOT NULL REFERENCES races(id) ON DELETE CASCADE, slot INTEGER NOT NULL, t REAL NOT NULL,
  manual INTEGER NOT NULL DEFAULT 0, removed INTEGER NOT NULL DEFAULT 0);
CREATE TABLE IF NOT EXISTS leagues (
  id INTEGER PRIMARY KEY, name TEXT NOT NULL, season TEXT NOT NULL DEFAULT '',
  points TEXT NOT NULL DEFAULT '10, 8, 6, 4, 3, 2, 1', fastest_bonus INTEGER NOT NULL DEFAULT 1,
  basis TEXT NOT NULL DEFAULT 'event', created TEXT NOT NULL DEFAULT (datetime('now', 'localtime')));
CREATE TABLE IF NOT EXISTS bracket_slots (
  heat_id INTEGER NOT NULL REFERENCES heats(id) ON DELETE CASCADE, slot INTEGER NOT NULL, seed INTEGER NOT NULL DEFAULT 0,
  from_heat INTEGER REFERENCES heats(id) ON DELETE SET NULL, from_pos INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (heat_id, slot));
CREATE INDEX IF NOT EXISTS results_pilot ON results(pilot_id);
CREATE INDEX IF NOT EXISTS races_heat ON races(heat_id);
)SQL";

std::string jesc(const char *s) {
  std::string o = "\"";
  for (; s && *s; s++) {
    const unsigned char c = static_cast<unsigned char>(*s);
    if (c == '"' || c == '\\') o += '\\', o += static_cast<char>(c);
    else if (c == '\n') o += "\\n";
    else if (c == '\t') o += "\\t";
    else if (c < 0x20) continue;
    else o += static_cast<char>(c);
  }
  return o + "\"";
}

const std::string kNull = "null";  // an argument that binds SQL NULL

bool is_int(const std::string &s) {
  if (s.empty() || s.size() > 17) return false;
  for (size_t i = 0; i < s.size(); i++)
    if (!(std::isdigit(static_cast<unsigned char>(s[i])) || (i == 0 && s[i] == '-' && s.size() > 1))) return false;
  return true;
}

struct Stmt {
  sqlite3_stmt *s = nullptr;
  Stmt(sqlite3 *db, const std::string &sql, const std::vector<std::string> &args, std::string &err) {
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) != SQLITE_OK) {
      err = sqlite3_errmsg(db);
      s = nullptr;
      return;
    }
    for (size_t i = 0; i < args.size(); i++) {
      const int k = static_cast<int>(i) + 1;
      if (args[i] == kNull) sqlite3_bind_null(s, k);
      else if (is_int(args[i])) sqlite3_bind_int64(s, k, std::strtoll(args[i].c_str(), nullptr, 10));
      else sqlite3_bind_text(s, k, args[i].c_str(), -1, SQLITE_TRANSIENT);
    }
  }
  ~Stmt() { sqlite3_finalize(s); }
  explicit operator bool() const { return s != nullptr; }
};

std::string id_s(int64_t v) { return std::to_string(v); }
std::string num_s(double v) {
  char b[40];
  std::snprintf(b, sizeof b, "%.4f", std::isfinite(v) ? v : 0.0);
  return b;
}

std::string kind_label(const std::string &k) {
  if (k == "main") return "Main";
  if (k == "practice") return "Practice";
  if (k == "round") return "Round";
  return "Qualifying";
}
}  // namespace

Store::~Store() { close(); }
void Store::close() {
  if (_db) sqlite3_close(_db);
  _db = nullptr;
}

bool Store::open(const std::string &path, std::string &err) {
  if (sqlite3_open_v2(path.c_str(), &_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
    err = _db ? sqlite3_errmsg(_db) : "out of memory";
    sqlite3_close(_db);
    _db = nullptr;
    return false;
  }
  sqlite3_busy_timeout(_db, 2000);
  exec("PRAGMA journal_mode = WAL;");
  if (!exec(kSchema)) {
    err = _err;
    sqlite3_close(_db);
    _db = nullptr;
    return false;
  }
  // added later: which league an event counts toward (fails harmlessly once the column is there)
  exec("ALTER TABLE events ADD COLUMN league_id INTEGER REFERENCES leagues(id) ON DELETE SET NULL");
  // brackets (phase 3): each fails harmlessly once its column exists
  for (const char *a : {"ALTER TABLE events ADD COLUMN bracket_type TEXT NOT NULL DEFAULT ''",
                        "ALTER TABLE events ADD COLUMN bracket_size INTEGER NOT NULL DEFAULT 0",
                        "ALTER TABLE events ADD COLUMN ace INTEGER NOT NULL DEFAULT 1",
                        "ALTER TABLE heats ADD COLUMN bracket_label TEXT NOT NULL DEFAULT ''",
                        "ALTER TABLE heats ADD COLUMN places TEXT NOT NULL DEFAULT ''",
                        "ALTER TABLE heats ADD COLUMN final INTEGER NOT NULL DEFAULT 0",
                        "ALTER TABLE heats ADD COLUMN ace INTEGER NOT NULL DEFAULT 0",
                        // event types (standard | round_robin | duel), round-robin points, event DQ, walkovers
                        "ALTER TABLE events ADD COLUMN format TEXT NOT NULL DEFAULT 'standard'",
                        "ALTER TABLE events ADD COLUMN rr_points TEXT NOT NULL DEFAULT '4, 3, 2, 1'",
                        "ALTER TABLE entrants ADD COLUMN dq INTEGER NOT NULL DEFAULT 0",
                        "ALTER TABLE heats ADD COLUMN walkover INTEGER",
                        // gate passes inside the minimum lap time (logged, not laps unless used)
                        "ALTER TABLE passes ADD COLUMN early INTEGER NOT NULL DEFAULT 0",
                        // a bracket place set by hand (pilot id; -1 = nobody); NULL = filled automatically
                        "ALTER TABLE bracket_slots ADD COLUMN pilot_id INTEGER",
                        // how many qualifying rounds the event runs (made together, opponents mixed)
                        "ALTER TABLE events ADD COLUMN qual_rounds INTEGER NOT NULL DEFAULT 3",
                        // elimination: the round the pilot went out in (0 = still in, or not elimination)
                        "ALTER TABLE results ADD COLUMN out_round INTEGER NOT NULL DEFAULT 0",
                        // relay, pursuit: the pilot's team; target time: the lap time they called
                        "ALTER TABLE results ADD COLUMN team INTEGER NOT NULL DEFAULT 0",
                        "ALTER TABLE results ADD COLUMN target_s REAL NOT NULL DEFAULT 0",
                        // pit stop: the pilot's video watched, and when it was gone (off_text)
                        "ALTER TABLE results ADD COLUMN pit_off TEXT NOT NULL DEFAULT ''",
                        // relay: how many rounds
                        "ALTER TABLE races ADD COLUMN rounds INTEGER NOT NULL DEFAULT 1",
                        // streak, pit stop, beat the clock: the limit; beat the clock: how much it shrinks a lap
                        "ALTER TABLE races ADD COLUMN limit_s REAL NOT NULL DEFAULT 0",
                        "ALTER TABLE races ADD COLUMN step_s REAL NOT NULL DEFAULT 1",
                        // elimination: the grace laps (nobody out in them)
                        "ALTER TABLE races ADD COLUMN grace INTEGER NOT NULL DEFAULT 0",
                        // quad profiles: each pilot's quads with their gate timing; the one flying now; their RotorHazard node
                        "CREATE TABLE IF NOT EXISTS quads (id INTEGER PRIMARY KEY, pilot_id INTEGER NOT NULL REFERENCES pilots(id) ON DELETE CASCADE,"
                        " name TEXT NOT NULL, gate TEXT NOT NULL DEFAULT '', updated TEXT NOT NULL DEFAULT (datetime('now', 'localtime')))",
                        "ALTER TABLE pilots ADD COLUMN quad_id INTEGER NOT NULL DEFAULT 0",
                        // the quad's RotorHazard node levels (0: none saved)
                        "ALTER TABLE quads ADD COLUMN rh_enter REAL NOT NULL DEFAULT 0",
                        "ALTER TABLE quads ADD COLUMN rh_exit REAL NOT NULL DEFAULT 0",
                        "ALTER TABLE pilots ADD COLUMN rh_node INTEGER NOT NULL DEFAULT 0"})
    exec(a);
  // duel brackets keep the names their template gives ("Upper · Round 2 · Duel 1"): 0.9.2.09 briefly renamed
  // them (quarter-finals, semi-finals); this puts the template's names back. Heats are numbered in template
  // order, so the k-th heat takes the k-th name.
  {
    std::vector<std::tuple<std::string, std::string, int>> evs;  // event id, type, size
    {
      Stmt st(_db, "SELECT id, bracket_type, bracket_size FROM events WHERE bracket_type LIKE 'duel_%'", {}, _err);
      while (st && sqlite3_step(st.s) == SQLITE_ROW)
        evs.emplace_back(std::to_string(sqlite3_column_int64(st.s, 0)), reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1)) + 5,
                         sqlite3_column_int(st.s, 2));
    }
    for (const auto &[ev, type, size] : evs) {
      const auto tpl = duel_template(type, size);
      for (size_t k = 0; k < tpl.size(); k++) {
        Stmt u(_db, "UPDATE heats SET bracket_label = ? WHERE event_id = ? AND kind = 'main' AND number = ? AND bracket_label <> ?"
                    " AND id IN (SELECT heat_id FROM bracket_slots)", {tpl[k].label, ev, std::to_string(k + 1), tpl[k].label}, _err);
        if (u) sqlite3_step(u.s);
      }
    }
  }
  _err.clear();
  return true;
}

bool Store::exec(const std::string &sql) {
  char *msg = nullptr;
  if (sqlite3_exec(_db, sql.c_str(), nullptr, nullptr, &msg) != SQLITE_OK) {
    _err = msg ? msg : "sqlite error";
    sqlite3_free(msg);
    return false;
  }
  return true;
}

std::string Store::rows_json(const std::string &sql, const std::vector<std::string> &args) {
  if (!_db) return "[]";
  Stmt st(_db, sql, args, _err);
  if (!st) return "[]";
  std::string o = "[";
  bool first = true;
  while (sqlite3_step(st.s) == SQLITE_ROW) {
    o += first ? "{" : ",{";
    first = false;
    const int n = sqlite3_column_count(st.s);
    for (int c = 0; c < n; c++) {
      if (c) o += ",";
      o += jesc(sqlite3_column_name(st.s, c)) + ":";
      switch (sqlite3_column_type(st.s, c)) {
      case SQLITE_INTEGER: o += std::to_string(sqlite3_column_int64(st.s, c)); break;
      case SQLITE_FLOAT: o += num_s(sqlite3_column_double(st.s, c)); break;
      case SQLITE_NULL: o += "null"; break;
      default: o += jesc(reinterpret_cast<const char *>(sqlite3_column_text(st.s, c)));
      }
    }
    o += "}";
  }
  return o + "]";
}

int64_t Store::insert(const std::string &sql, const std::vector<std::string> &args) {
  if (!_db) return 0;
  Stmt st(_db, sql, args, _err);
  if (!st) return 0;
  if (sqlite3_step(st.s) != SQLITE_DONE) {
    _err = sqlite3_errmsg(_db);
    return 0;
  }
  return sqlite3_last_insert_rowid(_db);
}

bool Store::update(const char *table, int64_t id, const Fields &f, const std::vector<std::string> &allowed) {
  if (!_db) return false;
  std::string sql = std::string("UPDATE ") + table + " SET ";
  std::vector<std::string> args;
  for (const auto &[k, v] : f) {
    if (std::find(allowed.begin(), allowed.end(), k) == allowed.end()) continue;
    sql += (args.empty() ? "" : ", ") + k + " = ?";
    args.push_back(v);
  }
  if (args.empty()) return true;
  sql += " WHERE id = ?";
  args.push_back(id_s(id));
  Stmt st(_db, sql, args, _err);
  return st && sqlite3_step(st.s) == SQLITE_DONE && sqlite3_changes(_db) > 0;
}

// ---------------------------------------------------------------- pilots
static const std::vector<std::string> kPilotCols = {"name", "callsign", "club", "bands", "channel"};

std::string Store::pilots_json() {
  return rows_json(
      "SELECT p.id, p.name, p.callsign, p.club, p.bands, p.channel,"
      " (SELECT COUNT(*) FROM results r WHERE r.pilot_id = p.id) AS races"
      " FROM pilots p WHERE archived = 0 ORDER BY p.name COLLATE NOCASE");
}

int64_t Store::add_pilot(const Fields &f) {
  std::string name;
  for (const auto &[k, v] : f)
    if (k == "name") name = v;
  if (name.empty()) return 0;
  const int64_t id = insert("INSERT INTO pilots (name) VALUES (?)", {name});
  if (id) update("pilots", id, f, kPilotCols);
  return id;
}

bool Store::update_pilot(int64_t id, const Fields &f) {
  for (const auto &[k, v] : f)
    if (k == "name" && v.empty()) return false;
  return update("pilots", id, f, kPilotCols);
}

bool Store::archive_pilot(int64_t id) { return update("pilots", id, {{"archived", "1"}}, {"archived"}); }

// ---------------------------------------------------------------- events
static const std::vector<std::string> kEventCols = {"name", "date", "heat_size", "qual_mode", "qual_time_s",
                                                    "main_mode", "main_laps", "status", "league_id", "format", "rr_points", "qual_rounds"};

std::string Store::events_json() {
  return rows_json(
      "SELECT e.*, (SELECT COUNT(*) FROM entrants WHERE event_id = e.id) AS entrants,"
      " (SELECT COUNT(*) FROM heats WHERE event_id = e.id) AS heats,"
      " (SELECT COUNT(*) FROM heats WHERE event_id = e.id AND status = 'done') AS heats_done"
      " FROM events e ORDER BY e.date DESC, e.id DESC");
}

int64_t Store::add_event(const Fields &f) {
  std::string name;
  for (const auto &[k, v] : f)
    if (k == "name") name = v;
  if (name.empty()) return 0;
  const int64_t id = insert("INSERT INTO events (name, qual_mode, main_mode) VALUES (?, 'laps', 'laps')", {name});
  if (id) update_event(id, f);
  return id;
}

bool Store::update_event(int64_t id, const Fields &f) {
  Fields g;
  for (const auto &[k, v] : f) {
    if (k == "name" && v.empty()) continue;
    if (k == "heat_size") g.push_back({k, std::to_string(std::clamp(std::atoi(v.c_str()), 1, 8))});
    else if (k == "main_laps") g.push_back({k, std::to_string(std::clamp(std::atoi(v.c_str()), 1, 20))});
    else if (k == "qual_rounds") g.push_back({k, std::to_string(std::clamp(std::atoi(v.c_str()), 1, 10))});
    else if (k == "qual_time_s") g.push_back({k, num_s(std::clamp(std::atof(v.c_str()), 10.0, 900.0))});
    else if (k == "qual_mode" || k == "main_mode") g.push_back({k, mode_name(mode_from(v))});
    else if (k == "league_id") g.push_back({k, std::atoll(v.c_str()) > 0 ? v : kNull});
    else if (k == "format") g.push_back({k, v == "round_robin" || v == "duel" ? v : "standard"});
    else if (k == "rr_points") {
      const std::vector<int> t = parse_points(v);
      if (!t.empty()) g.push_back({k, points_text(t)});
    }
    else g.push_back({k, v});
  }
  return update("events", id, g, kEventCols);
}

bool Store::remove_event(int64_t id) {
  if (!_db) return false;
  // its races go too (their results and passes cascade): pilot profiles and league tables stop counting them
  exec("BEGIN");
  exec("DELETE FROM races WHERE event_id = " + id_s(id) + " OR heat_id IN (SELECT id FROM heats WHERE event_id = " + id_s(id) + ")");
  Stmt st(_db, "DELETE FROM events WHERE id = ?", {id_s(id)}, _err);
  const bool ok = st && sqlite3_step(st.s) == SQLITE_DONE && sqlite3_changes(_db) > 0;
  exec(ok ? "COMMIT" : "ROLLBACK");
  return ok;
}

std::string Store::event_json(int64_t id) {
  const std::string e = rows_json("SELECT * FROM events WHERE id = ?", {id_s(id)});
  if (e == "[]") return "null";
  std::string o = "{\"event\":" + e.substr(1, e.size() - 2);
  o += ",\"entrants\":" + rows_json(
      "SELECT p.id, p.name, p.callsign, p.club, p.bands, p.channel, en.seed, en.dq FROM entrants en"
      " JOIN pilots p ON p.id = en.pilot_id WHERE en.event_id = ? ORDER BY en.seed, p.name", {id_s(id)});
  o += ",\"heats\":[";
  {
    Stmt st(_db, "SELECT id FROM heats WHERE event_id = ? ORDER BY kind = 'main', kind = 'qualifying', round, number",
            {id_s(id)}, _err);
    std::vector<int64_t> ids;
    while (st && sqlite3_step(st.s) == SQLITE_ROW) ids.push_back(sqlite3_column_int64(st.s, 0));
    for (size_t i = 0; i < ids.size(); i++) {
      const std::string h = rows_json("SELECT * FROM heats WHERE id = ?", {id_s(ids[i])});
      o += (i ? ",{" : "{") + std::string("\"heat\":") + h.substr(1, h.size() - 2);
      o += ",\"pilots\":" + rows_json(
          "SELECT hp.slot, hp.pilot_id, p.name, p.callsign, p.bands, hp.channel FROM heat_pilots hp"
          " JOIN pilots p ON p.id = hp.pilot_id WHERE hp.heat_id = ? ORDER BY hp.slot", {id_s(ids[i])});
      o += ",\"result\":" + rows_json(
          "SELECT slot, pilot_id, name, channel, position, laps, total_s, best_s, best3_s, holeshot_s, finished, status, penalty_s"
          " FROM results WHERE race_id = (SELECT MAX(id) FROM races WHERE heat_id = ?) ORDER BY position", {id_s(ids[i])});
      o += ",\"sources\":" + rows_json(
          "SELECT bs.slot, bs.seed, fh.id AS from_heat, fh.number AS from_number, fh.bracket_label AS from_label, bs.from_pos,"
          " bs.pilot_id AS hand, hp.name AS hand_name FROM bracket_slots bs LEFT JOIN pilots hp ON hp.id = bs.pilot_id"
          " LEFT JOIN heats fh ON fh.id = bs.from_heat WHERE bs.heat_id = ? ORDER BY bs.slot", {id_s(ids[i])});
      o += ",\"wins\":" + rows_json(
          "SELECT r.pilot_id, COUNT(*) AS wins FROM results r JOIN races ra ON ra.id = r.race_id WHERE ra.heat_id = ?"
          " AND r.position = 1 AND r.status = 'ok' AND r.pilot_id IS NOT NULL GROUP BY r.pilot_id", {id_s(ids[i])});
      o += ",\"race_ids\":" + rows_json("SELECT id FROM races WHERE heat_id = ? ORDER BY id", {id_s(ids[i])});  // its saved races: the lap breakdown
      o += ",\"races\":" + rows_json("SELECT COUNT(*) AS n FROM races WHERE heat_id = ?", {id_s(ids[i])}).substr(6);
      o.erase(o.size() - 2);  // [{"n":3}] -> 3
      o += "}";
    }
  }
  o += "],\"ranking\":" + rows_json(
      "SELECT p.id AS pilot_id, p.name, p.callsign,"
      " MIN(CASE WHEN r.best3_s > 0 THEN r.best3_s END) AS best3_s, MAX(r.laps) AS laps,"
      " MIN(CASE WHEN r.best_s > 0 THEN r.best_s END) AS best_s, COUNT(r.race_id) AS races"
      " FROM entrants en JOIN pilots p ON p.id = en.pilot_id"
      " LEFT JOIN results r ON r.pilot_id = p.id AND r.status = 'ok' AND r.race_id IN"
      "  (SELECT ra.id FROM races ra JOIN heats h ON h.id = ra.heat_id WHERE h.event_id = ?1 AND h.kind = 'qualifying')"
      " WHERE en.event_id = ?1 AND en.dq = 0 GROUP BY p.id"
      " ORDER BY best3_s IS NULL, best3_s, laps DESC, best_s IS NULL, best_s, p.name COLLATE NOCASE", {id_s(id)});
  o += ",\"practice\":" + rows_json(
      "SELECT r.pilot_id, MAX(r.name) AS name, MIN(CASE WHEN r.best_s > 0 THEN r.best_s END) AS best_s,"
      " MIN(CASE WHEN r.best3_s > 0 THEN r.best3_s END) AS best3_s, SUM(r.laps) AS laps, COUNT(*) AS races"
      " FROM results r JOIN races ra ON ra.id = r.race_id JOIN heats h ON h.id = ra.heat_id"
      " WHERE h.event_id = ? AND h.kind = 'practice' AND r.status = 'ok' AND r.pilot_id IS NOT NULL"
      " GROUP BY r.pilot_id HAVING best_s IS NOT NULL ORDER BY best_s", {id_s(id)});
  {
    bool complete = false;
    const auto bp = bracket_places(id, complete);
    o += ",\"bracket_complete\":" + std::string(complete ? "true" : "false") + ",\"places\":[";
    for (size_t i = 0; i < bp.size(); i++) {
      Stmt st(_db, "SELECT name, callsign FROM pilots WHERE id = ?", {id_s(bp[i].first)}, _err);
      std::string nm, cs;
      if (st && sqlite3_step(st.s) == SQLITE_ROW) {
        nm = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0));
        cs = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1));
      }
      o += (i ? ",{" : "{") + std::string("\"place\":") + std::to_string(bp[i].second) + ",\"pilot_id\":" + id_s(bp[i].first) +
           ",\"name\":" + jesc(nm.c_str()) + ",\"callsign\":" + jesc(cs.c_str()) + "}";
    }
    o += "]";
  }
  const std::string lg = rows_json("SELECT l.id, l.name, l.season, l.points, l.fastest_bonus, l.basis FROM leagues l"
                                   " JOIN events e ON e.league_id = l.id WHERE e.id = ?", {id_s(id)});
  o += ",\"league\":" + (lg == "[]" ? std::string("null") : lg.substr(1, lg.size() - 2));
  o += ",\"rr\":[";
  {
    const std::vector<Standing> rr = round_robin(id);
    for (size_t i = 0; i < rr.size(); i++) {
      Stmt st(_db, "SELECT name, callsign FROM pilots WHERE id = ?", {id_s(rr[i].pilot_id)}, _err);
      std::string nm, cs;
      if (st && sqlite3_step(st.s) == SQLITE_ROW) {
        nm = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0));
        cs = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1));
      }
      o += (i ? ",{" : "{") + std::string("\"position\":") + std::to_string(i + 1) + ",\"pilot_id\":" + id_s(rr[i].pilot_id) +
           ",\"name\":" + jesc(nm.c_str()) + ",\"callsign\":" + jesc(cs.c_str()) + ",\"points\":" + std::to_string(rr[i].points) +
           ",\"heats\":" + std::to_string(rr[i].units) + ",\"wins\":" + std::to_string(rr[i].wins) +
           ",\"podiums\":" + std::to_string(rr[i].podiums) + ",\"best_s\":" + num_s(rr[i].best_s) + "}";
    }
  }
  return o + "]}";
}

bool Store::set_entrants(int64_t event_id, const std::vector<int64_t> &pilots) {
  const std::set<int64_t> dq = dq_of(event_id);
  if (!_db || !exec("BEGIN")) return false;
  bool ok = true;
  {
    Stmt d(_db, "DELETE FROM entrants WHERE event_id = ?", {id_s(event_id)}, _err);
    ok = d && sqlite3_step(d.s) == SQLITE_DONE;
  }
  for (size_t i = 0; ok && i < pilots.size(); i++)
    ok = insert("INSERT OR IGNORE INTO entrants (event_id, pilot_id, seed, dq) VALUES (?, ?, ?, ?)",
                {id_s(event_id), id_s(pilots[i]), std::to_string(i + 1), dq.count(pilots[i]) ? "1" : "0"}) != 0 || sqlite3_changes(_db) == 0;
  exec(ok ? "COMMIT" : "ROLLBACK");
  return ok;
}

// ---------------------------------------------------------------- heats
Format Store::event_format(int64_t event_id, const std::string &kind) {
  Format f;
  if (!_db || kind == "practice") return f;
  Stmt st(_db, "SELECT qual_mode, qual_time_s, main_mode, main_laps FROM events WHERE id = ?", {id_s(event_id)}, _err);
  if (!st || sqlite3_step(st.s) != SQLITE_ROW) return f;
  const char *qm = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0));
  const char *mm = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2));
  f.mode = mode_from(kind == "main" || kind == "round" ? (mm ? mm : "") : (qm ? qm : ""));  // round robin: the mains format
  f.time_s = sqlite3_column_double(st.s, 1);
  f.laps = sqlite3_column_int(st.s, 3);
  return f;
}

// each pilot's own channel (the one last picked for them on the Slots page), "" if none
std::vector<std::string> Store::usual_channels(const std::vector<int64_t> &pilots) {
  std::vector<std::string> v;
  for (int64_t p : pilots) {
    Stmt st(_db, "SELECT channel FROM pilots WHERE id = ?", {id_s(p)}, _err);
    const unsigned char *t = st && sqlite3_step(st.s) == SQLITE_ROW ? sqlite3_column_text(st.s, 0) : nullptr;
    v.push_back(t ? reinterpret_cast<const char *>(t) : "");
  }
  return v;
}

bool Store::set_usual_channel(int64_t pilot, const std::string &channel) { return update_pilot(pilot, {{"channel", channel}}); }

// ---- quad profiles
std::string Store::quads_json(int64_t pilot) {
  if (!_db) return "[]";
  return rows_json("SELECT q.id, q.name, q.gate, q.rh_enter, q.rh_exit, q.updated, (q.id = p.quad_id) AS active FROM quads q JOIN pilots p ON p.id = q.pilot_id"
                   " WHERE q.pilot_id = ? ORDER BY q.id", {id_s(pilot)});
}
bool Store::active_quad(int64_t pilot, int64_t &quad, std::string &name, std::string &gate, double *rh_enter, double *rh_exit) {
  if (!_db || pilot <= 0) return false;
  Stmt st(_db, "SELECT q.id, q.name, q.gate, q.rh_enter, q.rh_exit FROM pilots p JOIN quads q ON q.id = p.quad_id AND q.pilot_id = p.id WHERE p.id = ?", {id_s(pilot)}, _err);
  if (!st || sqlite3_step(st.s) != SQLITE_ROW) return false;
  quad = sqlite3_column_int64(st.s, 0);
  name = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1));
  gate = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2));
  if (rh_enter) *rh_enter = sqlite3_column_double(st.s, 3);
  if (rh_exit) *rh_exit = sqlite3_column_double(st.s, 4);
  return true;
}
int64_t Store::add_quad(int64_t pilot, const std::string &name, const std::string &gate) {
  if (!_db || pilot <= 0) return 0;
  std::string nm = name;
  if (nm.empty()) {  // "Quad 1", "Quad 2" ...
    Stmt st(_db, "SELECT COUNT(*) FROM quads WHERE pilot_id = ?", {id_s(pilot)}, _err);
    nm = "Quad " + std::to_string((st && sqlite3_step(st.s) == SQLITE_ROW ? sqlite3_column_int(st.s, 0) : 0) + 1);
  }
  const int64_t id = insert("INSERT INTO quads (pilot_id, name, gate) VALUES (?, ?, ?)", {id_s(pilot), nm, gate});
  if (id) set_active_quad(pilot, id);
  return id;
}
bool Store::set_active_quad(int64_t pilot, int64_t quad) {
  if (!_db) return false;
  Stmt st(_db, "UPDATE pilots SET quad_id = ? WHERE id = ? AND (? = 0 OR EXISTS (SELECT 1 FROM quads WHERE id = ? AND pilot_id = ?))",
          {id_s(quad), id_s(pilot), id_s(quad), id_s(quad), id_s(pilot)}, _err);
  return st && sqlite3_step(st.s) == SQLITE_DONE && sqlite3_changes(_db) > 0;
}
bool Store::rename_quad(int64_t quad, const std::string &name) {
  if (!_db || name.empty()) return false;
  return exec_args("UPDATE quads SET name = ? WHERE id = ?", {name, id_s(quad)});
}
bool Store::remove_quad(int64_t quad) {
  if (!_db) return false;
  return exec_args("UPDATE pilots SET quad_id = 0 WHERE quad_id = ?", {id_s(quad)}) && exec_args("DELETE FROM quads WHERE id = ?", {id_s(quad)});
}
bool Store::save_quad_gate(int64_t quad, const std::string &gate) {
  if (!_db) return false;
  return exec_args("UPDATE quads SET gate = ?, updated = datetime('now', 'localtime') WHERE id = ?", {gate, id_s(quad)});
}
bool Store::save_quad_rh(int64_t quad, double enter, double exit) {
  if (!_db) return false;
  return exec_args("UPDATE quads SET rh_enter = ?, rh_exit = ?, updated = datetime('now', 'localtime') WHERE id = ?", {num_s(enter), num_s(exit), id_s(quad)});
}
std::vector<std::pair<int64_t, int>> Store::rh_nodes() {
  std::vector<std::pair<int64_t, int>> v;
  if (!_db) return v;
  Stmt st(_db, "SELECT id, rh_node FROM pilots WHERE rh_node > 0", {}, _err);
  while (st && sqlite3_step(st.s) == SQLITE_ROW) v.emplace_back(sqlite3_column_int64(st.s, 0), sqlite3_column_int(st.s, 1));
  return v;
}
bool Store::set_rh_node(int64_t pilot, int node) {
  if (!_db || pilot <= 0) return false;
  return exec_args("UPDATE pilots SET rh_node = ? WHERE id = ?", {std::to_string(node), id_s(pilot)});
}
bool Store::exec_args(const std::string &sql, const std::vector<std::string> &args) {
  Stmt st(_db, sql, args, _err);
  return st && sqlite3_step(st.s) == SQLITE_DONE;
}

int Store::generate_round(int64_t event_id, const std::string &kind, const Planner &plan) {
  if (!_db) return 0;
  std::vector<std::pair<int64_t, std::string>> who;  // pilot, bands
  {
    Stmt st(_db, "SELECT p.id, p.bands FROM entrants en JOIN pilots p ON p.id = en.pilot_id WHERE en.event_id = ? AND en.dq = 0"
                 " ORDER BY en.seed, p.name", {id_s(event_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW)
      who.push_back({sqlite3_column_int64(st.s, 0), reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1))});
  }
  int size = 4, round = 1;
  {
    Stmt st(_db, "SELECT heat_size, (SELECT COALESCE(MAX(round), 0) + 1 FROM heats WHERE event_id = ?1 AND kind = ?2)"
                 " FROM events WHERE id = ?1", {id_s(event_id), kind}, _err);
    if (!st || sqlite3_step(st.s) != SQLITE_ROW) return 0;
    size = std::max(1, sqlite3_column_int(st.s, 0));
    round = sqlite3_column_int(st.s, 1);
  }
  if (who.empty()) return 0;
  const int n = static_cast<int>(who.size()), heats = (n + size - 1) / size;
  if ((kind == "round" || round > 1) && heats > 1) {
    // round robin, and every qualifying / practice round after the first: the grouping that repeats the fewest
    // meetings from this kind of round so far (random restarts, greedy fill)
    std::map<std::pair<int64_t, int64_t>, int> met;
    {
      std::map<int64_t, std::vector<int64_t>> past;
      Stmt st(_db, "SELECT hp.heat_id, hp.pilot_id FROM heat_pilots hp JOIN heats h ON h.id = hp.heat_id"
                   " WHERE h.event_id = ? AND h.kind = ?", {id_s(event_id), kind}, _err);
      while (st && sqlite3_step(st.s) == SQLITE_ROW) past[sqlite3_column_int64(st.s, 0)].push_back(sqlite3_column_int64(st.s, 1));
      for (const auto &[hid, ps] : past)
        for (size_t a = 0; a < ps.size(); a++)
          for (size_t b = a + 1; b < ps.size(); b++) met[{std::min(ps[a], ps[b]), std::max(ps[a], ps[b])}]++;
    }
    auto m = [&](int64_t a, int64_t b) { auto it = met.find({std::min(a, b), std::max(a, b)}); return it == met.end() ? 0 : it->second; };
    std::vector<int> cap(static_cast<size_t>(heats));
    for (int g = 0; g < heats; g++) cap[static_cast<size_t>(g)] = n / heats + (g < n % heats ? 1 : 0);
    std::mt19937 rng(static_cast<unsigned>(event_id * 7919 + round));
    std::vector<size_t> perm(who.size());
    for (size_t i = 0; i < perm.size(); i++) perm[i] = i;
    std::vector<std::vector<size_t>> best;
    long best_cost = -1;
    for (int it = 0; it < 400 && best_cost != 0; it++) {
      std::shuffle(perm.begin(), perm.end(), rng);
      std::vector<std::vector<size_t>> g(static_cast<size_t>(heats));
      long cost = 0;
      for (size_t p : perm) {
        size_t pick = 0;
        long pc = -1;
        for (size_t k = 0; k < g.size(); k++) {
          if (static_cast<int>(g[k].size()) >= cap[k]) continue;
          long c = 0;
          for (size_t q2 : g[k]) c += m(who[p].first, who[q2].first);
          c = c * 100 + static_cast<long>(g[k].size());  // then the emptier heat
          if (pc < 0 || c < pc) pc = c, pick = k;
        }
        cost += pc / 100;
        g[pick].push_back(p);
      }
      if (best_cost < 0 || cost < best_cost) best_cost = cost, best = g;
    }
    std::vector<std::pair<int64_t, std::string>> ordered;
    for (const auto &g : best)
      for (size_t p : g) ordered.push_back(who[p]);
    who = ordered;  // heat by heat, filled in that order below
    std::vector<int> sizes;
    for (const auto &g : best) sizes.push_back(static_cast<int>(g.size()));
    if (!exec("BEGIN")) return 0;
    size_t k = 0;
    bool ok = true;
    for (int hh = 0; ok && hh < heats; hh++) {
      std::vector<std::string> bands;
      std::vector<int64_t> ids;
      for (int i = 0; i < sizes[static_cast<size_t>(hh)]; i++, k++) ids.push_back(who[k].first), bands.push_back(who[k].second);
      const std::vector<std::string> ch = plan(bands, usual_channels(ids));
      const int64_t heat = insert("INSERT INTO heats (event_id, kind, round, number) VALUES (?, ?, ?, ?)",
                                  {id_s(event_id), kind, std::to_string(round), std::to_string(hh + 1)});
      ok = heat != 0;
      for (size_t i = 0; ok && i < ids.size(); i++)
        ok = insert("INSERT INTO heat_pilots (heat_id, slot, pilot_id, channel) VALUES (?, ?, ?, ?)",
                    {id_s(heat), std::to_string(i + 1), id_s(ids[i]), i < ch.size() ? ch[i] : ""}) != 0;
    }
    exec(ok ? "COMMIT" : "ROLLBACK");
    return ok ? heats : 0;
  }
  if (!exec("BEGIN")) return 0;
  size_t k = 0;
  bool ok = true;
  for (int h = 0; ok && h < heats; h++) {
    const int count = n / heats + (h < n % heats ? 1 : 0);  // as even as possible
    std::vector<std::string> bands;
    std::vector<int64_t> ids;
    for (int i = 0; i < count; i++, k++) ids.push_back(who[k].first), bands.push_back(who[k].second);
    const std::vector<std::string> ch = plan(bands, usual_channels(ids));
    const int64_t heat = insert("INSERT INTO heats (event_id, kind, round, number) VALUES (?, ?, ?, ?)",
                                {id_s(event_id), kind, std::to_string(round), std::to_string(h + 1)});
    ok = heat != 0;
    for (size_t i = 0; ok && i < ids.size(); i++)
      ok = insert("INSERT INTO heat_pilots (heat_id, slot, pilot_id, channel) VALUES (?, ?, ?, ?)",
                  {id_s(heat), std::to_string(i + 1), id_s(ids[i]), i < ch.size() ? ch[i] : ""}) != 0;
  }
  exec(ok ? "COMMIT" : "ROLLBACK");
  return ok ? heats : 0;
}

int64_t Store::add_heat(int64_t event_id, const std::string &kind, const std::vector<int64_t> &pilots, const Planner &plan) {
  if (!_db) return 0;
  int round = 1, number = 1;
  {
    Stmt st(_db, "SELECT COALESCE(MAX(round), 1) FROM heats WHERE event_id = ? AND kind = ?", {id_s(event_id), kind}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) round = sqlite3_column_int(st.s, 0);
  }
  {
    Stmt st(_db, "SELECT COALESCE(MAX(number), 0) + 1 FROM heats WHERE event_id = ? AND kind = ? AND round = ?",
            {id_s(event_id), kind, std::to_string(round)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) number = sqlite3_column_int(st.s, 0);
  }
  const int64_t id = insert("INSERT INTO heats (event_id, kind, round, number) VALUES (?, ?, ?, ?)",
                            {id_s(event_id), kind, std::to_string(round), std::to_string(number)});
  if (id && !pilots.empty()) set_heat_pilots(id, pilots, {}, plan);
  return id;
}

bool Store::set_heat_pilots(int64_t heat_id, const std::vector<int64_t> &pilots, const std::vector<std::string> &channels,
                            const Planner &plan) {
  if (!_db || pilots.size() > 8) return false;
  std::vector<std::string> ch = channels;
  if (ch.size() != pilots.size()) {
    std::vector<std::string> bands;
    for (int64_t p : pilots) {
      Stmt st(_db, "SELECT bands FROM pilots WHERE id = ?", {id_s(p)}, _err);
      bands.push_back(st && sqlite3_step(st.s) == SQLITE_ROW ? reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0)) : "");
    }
    ch = plan(bands, usual_channels(pilots));
  }
  if (!exec("BEGIN")) return false;
  bool ok;
  {
    Stmt d(_db, "DELETE FROM heat_pilots WHERE heat_id = ?", {id_s(heat_id)}, _err);
    ok = d && sqlite3_step(d.s) == SQLITE_DONE;
  }
  for (size_t i = 0; ok && i < pilots.size(); i++)
    ok = insert("INSERT INTO heat_pilots (heat_id, slot, pilot_id, channel) VALUES (?, ?, ?, ?)",
                {id_s(heat_id), std::to_string(i + 1), id_s(pilots[i]), i < ch.size() ? ch[i] : ""}) != 0;
  exec(ok ? "COMMIT" : "ROLLBACK");
  return ok;
}

bool Store::remove_heat(int64_t heat_id) {
  if (!_db) return false;
  Stmt st(_db, "DELETE FROM heats WHERE id = ?", {id_s(heat_id)}, _err);
  return st && sqlite3_step(st.s) == SQLITE_DONE && sqlite3_changes(_db) > 0;
}

bool Store::heat(int64_t heat_id, Heat &out) {
  if (!_db) return false;
  {
    Stmt st(_db, "SELECT h.event_id, h.kind, h.round, h.number, e.name, h.bracket_label FROM heats h"
                 " JOIN events e ON e.id = h.event_id WHERE h.id = ?", {id_s(heat_id)}, _err);
    if (!st || sqlite3_step(st.s) != SQLITE_ROW) return false;
    out = Heat{};
    out.id = heat_id;
    out.event_id = sqlite3_column_int64(st.s, 0);
    out.kind = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1));
    out.round = sqlite3_column_int(st.s, 2);
    out.number = sqlite3_column_int(st.s, 3);
    out.event_name = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 4));
    out.label = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 5));
  }
  if (out.label.empty()) out.label = kind_label(out.kind) + " " + std::to_string(out.round) + " · Heat " + std::to_string(out.number);
  else out.label = "Mains · " + out.label;
  out.format = event_format(out.event_id, out.kind);
  Stmt st(_db, "SELECT hp.slot, hp.pilot_id, p.name, hp.channel FROM heat_pilots hp JOIN pilots p ON p.id = hp.pilot_id"
               " WHERE hp.heat_id = ? ORDER BY hp.slot", {id_s(heat_id)}, _err);
  while (st && sqlite3_step(st.s) == SQLITE_ROW) {
    HeatPilot p;
    p.slot = sqlite3_column_int(st.s, 0);
    p.pilot_id = sqlite3_column_int64(st.s, 1);
    p.name = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2));
    p.channel = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 3));
    out.pilots.push_back(p);
  }
  return true;
}

int64_t Store::next_heat(int64_t event_id, int64_t after) {
  if (!_db) return 0;
  std::string kind;
  {
    Stmt st(_db, "SELECT status, kind FROM heats WHERE id = ?", {id_s(after)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) {
      if (std::string(reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0))) != "done") return 0;
      kind = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1));
    }
  }
  // the event page's order: practice, qualifying, then the mains; by round and number
  Stmt st(_db, "SELECT h.id FROM heats h WHERE h.event_id = ? AND h.id != ? AND h.status != 'done'"
               " AND EXISTS (SELECT 1 FROM heat_pilots hp WHERE hp.heat_id = h.id)"
               " ORDER BY h.kind != ?, h.kind = 'main', h.kind = 'qualifying', h.round, h.number LIMIT 1",
          {id_s(event_id), id_s(after), kind}, _err);
  return st && sqlite3_step(st.s) == SQLITE_ROW ? sqlite3_column_int64(st.s, 0) : 0;
}

// A pilot's channel changed by hand on a heat: it goes into their other heats of the event not yet raced. In a
// heat where it now clashes with another pilot's, that pilot is planned again (the changed pilot keeps it).
// Returns the heats changed.
std::vector<int64_t> Store::carry_channel(int64_t heat_id, int64_t pilot, const std::string &channel, const Planner &plan) {
  std::vector<int64_t> changed, heats;
  if (!_db || channel.empty()) return changed;
  {
    Stmt st(_db, "SELECT h.id FROM heats h JOIN heat_pilots hp ON hp.heat_id = h.id WHERE hp.pilot_id = ? AND h.id != ?"
                 " AND h.status != 'done' AND h.event_id = (SELECT event_id FROM heats WHERE id = ?)",
            {id_s(pilot), id_s(heat_id), id_s(heat_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW) heats.push_back(sqlite3_column_int64(st.s, 0));
  }
  for (int64_t id : heats) {
    Heat h;
    if (!heat(id, h)) continue;
    size_t me = h.pilots.size();
    for (size_t i = 0; i < h.pilots.size(); i++)
      if (h.pilots[i].pilot_id == pilot) me = i;
    if (me == h.pilots.size() || h.pilots[me].channel == channel) continue;
    // the planner keeps the first of two clashing channels: the changed pilot goes first, the others after
    std::vector<size_t> order = {me};
    for (size_t i = 0; i < h.pilots.size(); i++)
      if (i != me) order.push_back(i);
    std::vector<int64_t> ids;
    for (size_t i : order) ids.push_back(h.pilots[i].pilot_id);
    std::vector<std::string> bands, pref;
    for (size_t k = 0; k < order.size(); k++) {
      Stmt st(_db, "SELECT bands FROM pilots WHERE id = ?", {id_s(ids[k])}, _err);
      bands.push_back(st && sqlite3_step(st.s) == SQLITE_ROW ? reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0)) : "");
      pref.push_back(k == 0 ? channel : h.pilots[order[k]].channel);
    }
    const std::vector<std::string> got = plan(bands, pref);
    std::vector<int64_t> pilots(h.pilots.size());
    std::vector<std::string> chans(h.pilots.size());
    for (size_t k = 0; k < order.size(); k++) {
      pilots[order[k]] = ids[k];
      chans[order[k]] = k < got.size() && !got[k].empty() ? got[k] : h.pilots[order[k]].channel;
    }
    if (set_heat_pilots(id, pilots, chans, plan)) changed.push_back(id);
  }
  return changed;
}

// ---------------------------------------------------------------- leagues
static const std::vector<std::string> kLeagueCols = {"name", "season", "points", "fastest_bonus", "basis"};

std::string Store::leagues_json() {
  return rows_json("SELECT l.*, (SELECT COUNT(*) FROM events WHERE league_id = l.id) AS events FROM leagues l ORDER BY l.id DESC");
}

int64_t Store::add_league(const Fields &f) {
  std::string name;
  for (const auto &[k, v] : f)
    if (k == "name") name = v;
  if (name.empty()) return 0;
  const int64_t id = insert("INSERT INTO leagues (name) VALUES (?)", {name});
  if (id) update_league(id, f);
  return id;
}

bool Store::update_league(int64_t id, const Fields &f) {
  Fields g;
  for (const auto &[k, v] : f) {
    if (k == "name" && v.empty()) continue;
    if (k == "points") {
      const std::vector<int> t = parse_points(v);
      if (!t.empty()) g.push_back({k, points_text(t)});
    } else if (k == "fastest_bonus") {
      g.push_back({k, std::to_string(std::clamp(std::atoi(v.c_str()), 0, 100))});
    } else if (k == "basis") {
      g.push_back({k, v == "heat" ? "heat" : "event"});
    } else {
      g.push_back({k, v});
    }
  }
  return update("leagues", id, g, kLeagueCols);
}

bool Store::remove_league(int64_t id) {
  if (!_db) return false;
  {
    Stmt u(_db, "UPDATE events SET league_id = NULL WHERE league_id = ?", {id_s(id)}, _err);
    if (u) sqlite3_step(u.s);
  }
  Stmt st(_db, "DELETE FROM leagues WHERE id = ?", {id_s(id)}, _err);
  return st && sqlite3_step(st.s) == SQLITE_DONE && sqlite3_changes(_db) > 0;
}

PointsRule Store::league_rule(int64_t id) {
  PointsRule r;
  Stmt st(_db, "SELECT points, fastest_bonus, basis FROM leagues WHERE id = ?", {id_s(id)}, _err);
  if (!st || sqlite3_step(st.s) != SQLITE_ROW) return r;
  const std::vector<int> t = parse_points(reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0)));
  if (!t.empty()) r.table = t;
  r.fastest_bonus = sqlite3_column_int(st.s, 1);
  r.basis = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2));
  return r;
}

// An event's final order (the qualifying ranking until brackets decide the mains), with each pilot's best lap
// of the event's races (practice left out).
std::vector<std::pair<int64_t, double>> Store::ranking(int64_t event_id) {
  std::vector<std::pair<int64_t, double>> v;
  if (!_db) return v;
  std::map<int64_t, double> best;  // each pilot's best lap of the event's races (practice left out)
  {
    Stmt st(_db, "SELECT r.pilot_id, MIN(CASE WHEN r.best_s > 0 THEN r.best_s END) FROM results r"
                 " JOIN races ra ON ra.id = r.race_id JOIN heats h ON h.id = ra.heat_id"
                 " WHERE h.event_id = ? AND h.kind != 'practice' AND r.status = 'ok' AND r.pilot_id IS NOT NULL"
                 " GROUP BY r.pilot_id", {id_s(event_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW) best[sqlite3_column_int64(st.s, 0)] = sqlite3_column_double(st.s, 1);
  }
  std::vector<int64_t> order;
  std::string fmt;
  {
    Stmt st(_db, "SELECT format FROM events WHERE id = ?", {id_s(event_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) fmt = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0));
  }
  if (fmt == "round_robin")
    for (const Standing &s : round_robin(event_id)) order.push_back(s.pilot_id);
  bool complete = false;
  const auto bp = bracket_places(event_id, complete);
  if (complete)
    for (const auto &[pid, place] : bp) order.push_back(pid);
  for (int64_t pid : qualifying_order(event_id))
    if (std::find(order.begin(), order.end(), pid) == order.end()) order.push_back(pid);
  const std::set<int64_t> dq = dq_of(event_id);
  for (int64_t pid : order)
    if (!dq.count(pid)) v.push_back({pid, best.count(pid) ? best[pid] : 0});
  return v;
}

// ---------------------------------------------------------------- brackets
std::vector<int64_t> Store::qualifying_order(int64_t event_id) {
  std::vector<int64_t> v;
  if (!_db) return v;
  Stmt st(_db,
          "SELECT p.id, MIN(CASE WHEN r.best3_s > 0 THEN r.best3_s END) AS best3_s, MAX(r.laps) AS laps,"
          " MIN(CASE WHEN r.best_s > 0 THEN r.best_s END) AS best_s, COUNT(r.race_id) AS races"
          " FROM entrants en JOIN pilots p ON p.id = en.pilot_id"
          " LEFT JOIN results r ON r.pilot_id = p.id AND r.status = 'ok' AND r.race_id IN"
          "  (SELECT ra.id FROM races ra JOIN heats h ON h.id = ra.heat_id WHERE h.event_id = ?1 AND h.kind = 'qualifying')"
          " WHERE en.event_id = ?1 AND en.dq = 0 GROUP BY p.id HAVING races > 0"
          " ORDER BY best3_s IS NULL, best3_s, laps DESC, best_s IS NULL, best_s, p.name COLLATE NOCASE",
          {id_s(event_id)}, _err);
  while (st && sqlite3_step(st.s) == SQLITE_ROW) v.push_back(sqlite3_column_int64(st.s, 0));
  return v;
}

std::vector<int64_t> Store::heat_order(int64_t heat_id) {
  std::vector<int64_t> order;
  if (!_db) return order;
  int64_t event_id = 0, walkover = 0;
  {
    Stmt st(_db, "SELECT event_id, COALESCE(walkover, 0) FROM heats WHERE id = ?", {id_s(heat_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) event_id = sqlite3_column_int64(st.s, 0), walkover = sqlite3_column_int64(st.s, 1);
  }
  const std::set<int64_t> dq = dq_of(event_id);
  {
    Stmt st(_db, "SELECT pilot_id FROM results WHERE race_id = (SELECT MAX(id) FROM races WHERE heat_id = ?)"
                 " AND pilot_id IS NOT NULL ORDER BY position", {id_s(heat_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW)
      if (!dq.count(sqlite3_column_int64(st.s, 0))) order.push_back(sqlite3_column_int64(st.s, 0));
  }
  if (order.empty() && walkover && !dq.count(walkover) && !latest_race(heat_id)) order.push_back(walkover);  // a bye
  bool ace = false;
  {
    Stmt st(_db, "SELECT ace FROM heats WHERE id = ?", {id_s(heat_id)}, _err);
    ace = st && sqlite3_step(st.s) == SQLITE_ROW && sqlite3_column_int(st.s, 0);
  }
  if (ace && !order.empty()) {  // chase the ace: most wins first, then the deciding race's order
    std::map<int64_t, int> wins;
    Stmt st(_db, "SELECT r.pilot_id, COUNT(*) FROM results r JOIN races ra ON ra.id = r.race_id WHERE ra.heat_id = ?"
                 " AND r.position = 1 AND r.status = 'ok' AND r.pilot_id IS NOT NULL GROUP BY r.pilot_id", {id_s(heat_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW) wins[sqlite3_column_int64(st.s, 0)] = sqlite3_column_int(st.s, 1);
    std::stable_sort(order.begin(), order.end(), [&](int64_t a, int64_t b) { return wins[a] > wins[b]; });
  }
  return order;
}

void Store::after_race(int64_t heat_id) {
  if (!_db) return;
  {
    Stmt st(_db, "SELECT ace FROM heats WHERE id = ?", {id_s(heat_id)}, _err);
    if (!st || sqlite3_step(st.s) != SQLITE_ROW || !sqlite3_column_int(st.s, 0)) return;
  }
  int most = 0;
  {
    Stmt st(_db, "SELECT MAX(c) FROM (SELECT COUNT(*) AS c FROM results r JOIN races ra ON ra.id = r.race_id"
                 " WHERE ra.heat_id = ? AND r.position = 1 AND r.status = 'ok' AND r.pilot_id IS NOT NULL GROUP BY r.pilot_id)",
            {id_s(heat_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) most = sqlite3_column_int(st.s, 0);
  }
  if (most < 2) exec("UPDATE heats SET status = 'pending' WHERE id = " + id_s(heat_id));  // fly it again
}

int Store::generate_bracket(int64_t event_id, const std::string &type, int size, bool ace, const Planner &plan, std::string &err) {
  if (!_db) return 0;
  {
    Stmt st(_db, "SELECT COUNT(*) FROM bracket_slots bs JOIN heats h ON h.id = bs.heat_id WHERE h.event_id = ?", {id_s(event_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW && sqlite3_column_int(st.s, 0) > 0) {
      err = "This event already has a bracket";
      return 0;
    }
  }
  const std::vector<int64_t> q = qualifying_order(event_id);
  if (q.size() < 2) {
    err = "Run qualifying first: the bracket is seeded from its ranking";
    return 0;
  }
  std::string fmt;
  int heat_size = 4;
  {
    Stmt st(_db, "SELECT format, heat_size FROM events WHERE id = ?", {id_s(event_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW)
      fmt = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0)), heat_size = sqlite3_column_int(st.s, 1);
  }
  // heats of 2 or 3 pilots cannot fly the 4-pilot templates: head-to-head duels instead
  const bool duel = fmt == "duel" || (heat_size > 0 && heat_size < 4);
  if (size <= 0) size = duel ? duel_size_for(static_cast<int>(q.size())) : bracket_size_for(static_cast<int>(q.size()));
  const std::string t = duel ? (size == 2 ? "final" : type) : size == 4 ? "final" : type;
  const std::vector<BracketHeat> tpl = duel ? duel_template(t, size) : bracket_template(t, size);
  if (tpl.empty()) {
    err = "There is no " + type + " bracket for " + std::to_string(size) + " pilots";
    return 0;
  }
  if (!exec("BEGIN")) return 0;
  bool ok = true;
  std::vector<int64_t> ids;
  for (size_t k = 0; ok && k < tpl.size(); k++) {
    std::vector<int> pl = tpl[k].places;
    const int64_t h = insert("INSERT INTO heats (event_id, kind, round, number, bracket_label, places, final, ace)"
                             " VALUES (?, 'main', ?, ?, ?, ?, ?, ?)",
                             {id_s(event_id), std::to_string(tpl[k].round), std::to_string(k + 1), tpl[k].label,
                              points_text(pl), tpl[k].final ? "1" : "0", (duel || tpl[k].final) && ace ? "1" : "0"});
    ok = h != 0;
    ids.push_back(h);
  }
  for (size_t k = 0; ok && k < tpl.size(); k++)
    for (size_t s = 0; ok && s < tpl[k].from.size(); s++) {
      const BracketSource &f = tpl[k].from[s];
      ok = insert("INSERT INTO bracket_slots (heat_id, slot, seed, from_heat, from_pos) VALUES (?, ?, ?, ?, ?)",
                  {id_s(ids[k]), std::to_string(s + 1), std::to_string(f.heat ? 0 : f.pos),
                   f.heat ? id_s(ids[static_cast<size_t>(f.heat - 1)]) : kNull, std::to_string(f.heat ? f.pos : 0)}) != 0;
    }
  if (ok) {
    Stmt u(_db, "UPDATE events SET bracket_type = ?, bracket_size = ?, ace = ? WHERE id = ?",
           {duel ? "duel_" + t : t, std::to_string(size), ace ? "1" : "0", id_s(event_id)}, _err);
    ok = u && sqlite3_step(u.s) == SQLITE_DONE;
  }
  exec(ok ? "COMMIT" : "ROLLBACK");
  if (!ok) {
    err = "Could not save the bracket: " + _err;
    return 0;
  }
  resolve(event_id, plan);
  return static_cast<int>(tpl.size());
}

bool Store::remove_bracket(int64_t event_id, std::string &err) {
  if (!_db) return false;
  {
    Stmt st(_db, "SELECT COUNT(*) FROM races WHERE heat_id IN (SELECT bs.heat_id FROM bracket_slots bs"
                 " JOIN heats h ON h.id = bs.heat_id WHERE h.event_id = ?)", {id_s(event_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW && sqlite3_column_int(st.s, 0) > 0) {
      err = "Bracket heats have already been raced; delete them one by one if you really mean to";
      return false;
    }
  }
  Stmt d(_db, "DELETE FROM heats WHERE id IN (SELECT bs.heat_id FROM bracket_slots bs JOIN heats h ON h.id = bs.heat_id"
              " WHERE h.event_id = ?)", {id_s(event_id)}, _err);
  if (!d || sqlite3_step(d.s) != SQLITE_DONE) return false;
  Stmt u(_db, "UPDATE events SET bracket_type = '', bracket_size = 0 WHERE id = ?", {id_s(event_id)}, _err);
  return u && sqlite3_step(u.s) == SQLITE_DONE;
}

void Store::resolve(int64_t event_id, const Planner &plan) {
  for (int pass = 0; pass < 40 && resolve_once(event_id, plan); pass++) {
  }
}

std::vector<int64_t> Store::open_bracket_heats(int64_t event_id) {
  std::vector<int64_t> heats;
  Stmt st(_db, "SELECT DISTINCT h.id FROM heats h JOIN bracket_slots bs ON bs.heat_id = h.id WHERE h.event_id = ?"
               " AND NOT EXISTS (SELECT 1 FROM races WHERE heat_id = h.id) ORDER BY h.number", {id_s(event_id)}, _err);
  while (st && sqlite3_step(st.s) == SQLITE_ROW) heats.push_back(sqlite3_column_int64(st.s, 0));
  return heats;
}

std::vector<Store::Place> Store::places_of(int64_t heat_id, const std::vector<int64_t> &q) {
  struct Src {
    int slot, seed;
    int64_t from;
    int pos;
    bool has_hand;
    int64_t hand;
  };
  std::vector<Src> src;
  {
    Stmt st(_db, "SELECT slot, seed, from_heat, from_pos, pilot_id FROM bracket_slots WHERE heat_id = ? ORDER BY slot", {id_s(heat_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW)
      src.push_back({sqlite3_column_int(st.s, 0), sqlite3_column_int(st.s, 1),
                     sqlite3_column_type(st.s, 2) == SQLITE_NULL ? 0 : sqlite3_column_int64(st.s, 2), sqlite3_column_int(st.s, 3),
                     sqlite3_column_type(st.s, 4) != SQLITE_NULL, sqlite3_column_int64(st.s, 4)});
  }
  std::vector<Place> out;
  for (const Src &s : src) {
    Place p;
    p.slot = s.slot;
    if (!s.from) {
      if (s.seed >= 1 && static_cast<size_t>(s.seed) <= q.size()) p.automatic = q[static_cast<size_t>(s.seed - 1)];
    } else {
      std::string status;
      {
        Stmt st(_db, "SELECT status FROM heats WHERE id = ?", {id_s(s.from)}, _err);
        if (st && sqlite3_step(st.s) == SQLITE_ROW) status = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0));
      }
      if (status != "done") {
        p.decided = false;
      } else {
        const std::vector<int64_t> ord = heat_order(s.from);
        if (s.pos >= 1 && static_cast<size_t>(s.pos) <= ord.size()) p.automatic = ord[static_cast<size_t>(s.pos - 1)];
      }
    }
    p.hand = s.has_hand;
    p.now = s.has_hand ? (s.hand > 0 ? s.hand : 0) : p.automatic;
    out.push_back(p);
  }
  return out;
}

bool Store::set_hand(int64_t heat_id, int slot, int64_t pilot) {
  Stmt u(_db, "UPDATE bracket_slots SET pilot_id = ? WHERE heat_id = ? AND slot = ?",
         {pilot ? id_s(pilot) : kNull, id_s(heat_id), std::to_string(slot)}, _err);
  return u && sqlite3_step(u.s) == SQLITE_DONE;
}

bool Store::resolve_once(int64_t event_id, const Planner &plan) {
  if (!_db) return false;
  bool changed = false;
  const std::vector<int64_t> q = qualifying_order(event_id);
  for (int64_t h : open_bracket_heats(event_id)) {
    // every place known (from the bracket or set by hand), else the heat waits; each pilot once
    bool decided = true;
    std::vector<int64_t> pilots;
    for (const Place &p : places_of(h, q)) {
      if (!p.hand && !p.decided) {
        decided = false;
        break;
      }
      if (p.now && std::find(pilots.begin(), pilots.end(), p.now) == pilots.end()) pilots.push_back(p.now);
    }
    std::vector<int64_t> cur;
    {
      Stmt st(_db, "SELECT pilot_id FROM heat_pilots WHERE heat_id = ? ORDER BY slot", {id_s(h)}, _err);
      while (st && sqlite3_step(st.s) == SQLITE_ROW) cur.push_back(sqlite3_column_int64(st.s, 0));
    }
    std::string status;
    int64_t walk = 0;
    {
      Stmt st(_db, "SELECT status, COALESCE(walkover, 0) FROM heats WHERE id = ?", {id_s(h)}, _err);
      if (st && sqlite3_step(st.s) == SQLITE_ROW) status = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0)), walk = sqlite3_column_int64(st.s, 1);
    }
    if (!decided) {  // an earlier heat not confirmed yet (or reopened): wait for it
      if (!cur.empty()) exec("DELETE FROM heat_pilots WHERE heat_id = " + id_s(h)), changed = true;
      if (status == "done") exec("UPDATE heats SET status = 'pending', walkover = NULL WHERE id = " + id_s(h)), changed = true;
      continue;
    }
    if (pilots != cur) set_heat_pilots(h, pilots, {}, plan), changed = true;
    if (pilots.size() <= 1) {  // a bye (or nobody): decided without flying
      const int64_t w = pilots.empty() ? 0 : pilots[0];
      if (status != "done" || walk != w) {
        exec("UPDATE heats SET status = 'done', walkover = " + (w ? id_s(w) : std::string("NULL")) + " WHERE id = " + id_s(h));
        changed = true;
      }
    } else if (status == "done") {
      exec("UPDATE heats SET status = 'pending', walkover = NULL WHERE id = " + id_s(h));
      changed = true;
    }
  }
  return changed;
}

bool Store::set_bracket_pilot(int64_t heat_id, int64_t replace, int64_t with, const Planner &plan, std::string &err) {
  if (!_db) return false;
  int64_t event_id = 0;
  {
    Stmt st(_db, "SELECT event_id FROM heats WHERE id = ?", {id_s(heat_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) event_id = sqlite3_column_int64(st.s, 0);
  }
  const std::vector<int64_t> open = event_id ? open_bracket_heats(event_id) : std::vector<int64_t>{};
  if (std::find(open.begin(), open.end(), heat_id) == open.end()) {
    err = "Only bracket heats that have not been raced yet can change pilots";
    return false;
  }
  if (replace == with) return true;
  const std::vector<int64_t> q = qualifying_order(event_id);
  const std::vector<Place> here = places_of(heat_id, q);
  const Place *at = nullptr;
  for (const Place &p : here)
    if (p.now == replace && (replace || p.hand || p.decided)) {
      at = &p;
      break;
    }
  if (!at) {
    err = replace ? "That pilot is not in this heat" : "This heat has no empty place";
    return false;
  }
  // set by hand to what the bracket gives anyway: that is just "automatic"
  auto value = [](const Place &p, int64_t pilot) -> int64_t { return pilot == p.automatic && p.decided ? 0 : pilot ? pilot : -1; };
  if (!exec("BEGIN")) return false;
  bool ok = true;
  if (with) {  // already placed in an open bracket heat: the two swap
    for (int64_t h : open)
      for (const Place &p : places_of(h, q))
        if (p.now == with && !(h == heat_id && p.slot == at->slot)) ok = ok && set_hand(h, p.slot, value(p, replace));
  }
  ok = ok && set_hand(heat_id, at->slot, value(*at, with));
  exec(ok ? "COMMIT" : "ROLLBACK");
  if (!ok) {
    err = "Not saved: " + _err;
    return false;
  }
  resolve(event_id, plan);
  return true;
}

bool Store::reset_bracket_heat(int64_t heat_id, const Planner &plan, std::string &err) {
  if (!_db) return false;
  int64_t event_id = 0;
  {
    Stmt st(_db, "SELECT event_id FROM heats WHERE id = ?", {id_s(heat_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) event_id = sqlite3_column_int64(st.s, 0);
  }
  const std::vector<int64_t> open = event_id ? open_bracket_heats(event_id) : std::vector<int64_t>{};
  if (std::find(open.begin(), open.end(), heat_id) == open.end()) {
    err = "Only bracket heats that have not been raced yet can change pilots";
    return false;
  }
  const std::vector<int64_t> q = qualifying_order(event_id);
  // the pilots this heat gave away by hand go back too: wherever they were put returns to automatic
  std::set<int64_t> given;
  bool ok = exec("BEGIN");
  for (const Place &p : places_of(heat_id, q))
    if (p.hand) {
      if (p.automatic) given.insert(p.automatic);
      ok = ok && set_hand(heat_id, p.slot, 0);
    }
  for (int64_t h : open)
    for (const Place &p : places_of(h, q))
      if (p.hand && given.count(p.now)) ok = ok && set_hand(h, p.slot, 0);
  exec(ok ? "COMMIT" : "ROLLBACK");
  if (!ok) {
    err = "Not saved: " + _err;
    return false;
  }
  resolve(event_id, plan);
  return true;
}

std::vector<std::pair<int64_t, int>> Store::bracket_places(int64_t event_id, bool &complete) {
  complete = false;
  std::vector<std::pair<int64_t, int>> out;
  if (!_db) return out;
  std::vector<std::tuple<int64_t, std::string, bool>> heats;
  {
    Stmt st(_db, "SELECT id, places, final FROM heats WHERE event_id = ? AND kind = 'main' AND places != '' AND status = 'done'",
            {id_s(event_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW)
      heats.emplace_back(sqlite3_column_int64(st.s, 0), reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1)),
                         sqlite3_column_int(st.s, 2) != 0);
  }
  for (const auto &[h, places, final] : heats) {
    const std::vector<int> pl = parse_points(places);
    const std::vector<int64_t> ord = heat_order(h);
    for (size_t i = 0; i < ord.size() && i < pl.size(); i++)
      if (pl[i] > 0) out.push_back({ord[i], pl[i]});
    if (final) complete = true;
  }
  std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
  // a pilot put back into the bracket by hand after being knocked out keeps only their best place
  std::set<int64_t> seen;
  out.erase(std::remove_if(out.begin(), out.end(), [&](const auto &x) { return !seen.insert(x.first).second; }), out.end());
  return out;
}

std::string Store::league_json(int64_t id) {
  const std::string l = rows_json("SELECT * FROM leagues WHERE id = ?", {id_s(id)});
  if (l == "[]") return "null";
  const PointsRule rule = league_rule(id);
  std::string o = "{\"league\":" + l.substr(1, l.size() - 2);
  o += ",\"events\":" + rows_json(
      "SELECT e.id, e.name, e.date, (SELECT COUNT(*) FROM heats WHERE event_id = e.id) AS heats,"
      " (SELECT COUNT(*) FROM heats WHERE event_id = e.id AND status = 'done') AS heats_done"
      " FROM events e WHERE e.league_id = ? ORDER BY e.date, e.id", {id_s(id)});

  // the scoring units: each event's final order, or each heat's latest result
  std::vector<Placing> units;
  std::vector<std::string> labels;
  if (rule.basis == "heat") {
    std::vector<std::pair<int64_t, std::string>> heats;
    {
      Stmt st(_db, "SELECT h.id, e.name, h.kind, h.round, h.number FROM heats h JOIN events e ON e.id = h.event_id"
                   " WHERE e.league_id = ? AND h.kind != 'practice' AND EXISTS (SELECT 1 FROM races WHERE heat_id = h.id)"
                   " ORDER BY e.date, e.id, h.kind = 'main', h.round, h.number", {id_s(id)}, _err);
      while (st && sqlite3_step(st.s) == SQLITE_ROW)
        heats.push_back({sqlite3_column_int64(st.s, 0),
                         std::string(reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1))) + " · " +
                             kind_label(reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2))) + " " +
                             std::to_string(sqlite3_column_int(st.s, 3)) + " · Heat " + std::to_string(sqlite3_column_int(st.s, 4))});
    }
    for (const auto &[h, label] : heats) {
      Placing p;
      Stmt st(_db, "SELECT pilot_id, best_s FROM results WHERE race_id = (SELECT MAX(id) FROM races WHERE heat_id = ?1)"
                   " AND status = 'ok' AND pilot_id IS NOT NULL AND pilot_id NOT IN (SELECT en.pilot_id FROM entrants en"
                   " JOIN heats hh ON hh.event_id = en.event_id WHERE hh.id = ?1 AND en.dq = 1) ORDER BY position", {id_s(h)}, _err);
      while (st && sqlite3_step(st.s) == SQLITE_ROW) {
        p.order.push_back(sqlite3_column_int64(st.s, 0));
        p.best_s.push_back(sqlite3_column_double(st.s, 1));
      }
      units.push_back(p);
      labels.push_back(label);
    }
  } else {
    std::vector<std::pair<int64_t, std::string>> evs;
    {
      Stmt st(_db, "SELECT id, name FROM events WHERE league_id = ? ORDER BY date, id", {id_s(id)}, _err);
      while (st && sqlite3_step(st.s) == SQLITE_ROW)
        evs.push_back({sqlite3_column_int64(st.s, 0), reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1))});
    }
    for (const auto &[e, name] : evs) {
      Placing p;
      for (const auto &[pid, best] : ranking(e)) {
        p.order.push_back(pid);
        p.best_s.push_back(best);
      }
      units.push_back(p);
      labels.push_back(name);
    }
  }

  std::map<int64_t, std::pair<std::string, std::string>> names;
  {
    Stmt st(_db, "SELECT id, name, callsign FROM pilots", {}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW)
      names[sqlite3_column_int64(st.s, 0)] = {reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1)),
                                              reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2))};
  }
  o += ",\"units\":[";
  for (size_t i = 0; i < labels.size(); i++) o += (i ? "," : "") + jesc(labels[i].c_str());
  o += "],\"standings\":[";
  const std::vector<Standing> t = tally(rule, units);
  for (size_t i = 0; i < t.size(); i++) {
    const Standing &s = t[i];
    const auto &nm = names[s.pilot_id];
    o += (i ? ",{" : "{") + std::string("\"position\":") + std::to_string(i + 1) + ",\"pilot_id\":" + id_s(s.pilot_id) +
         ",\"name\":" + jesc(nm.first.c_str()) + ",\"callsign\":" + jesc(nm.second.c_str()) +
         ",\"points\":" + std::to_string(s.points) + ",\"units\":" + std::to_string(s.units) + ",\"wins\":" + std::to_string(s.wins) +
         ",\"podiums\":" + std::to_string(s.podiums) + ",\"bonuses\":" + std::to_string(s.bonuses) +
         ",\"best_s\":" + num_s(s.best_s) + ",\"per_unit\":[";
    for (size_t k = 0; k < s.per_unit.size(); k++) o += (k ? "," : "") + std::to_string(s.per_unit[k]);
    o += "]}";
  }
  return o + "]}";
}

// ---------------------------------------------------------------- pilot profile, backup
std::string Store::pilot_json(int64_t id) {
  const std::string p = rows_json("SELECT id, name, callsign, club, bands, channel, archived, created FROM pilots WHERE id = ?", {id_s(id)});
  if (p == "[]") return "null";
  std::string o = "{\"pilot\":" + p.substr(1, p.size() - 2);
  const std::string tot = rows_json(
      "SELECT COUNT(*) AS races, SUM(r.position = 1 AND r.status = 'ok') AS wins, SUM(r.position <= 3 AND r.status = 'ok') AS podiums,"
      " MIN(CASE WHEN r.best_s > 0 AND r.status = 'ok' THEN r.best_s END) AS best_s,"
      " MIN(CASE WHEN r.best3_s > 0 AND r.status = 'ok' THEN r.best3_s END) AS best3_s, SUM(r.laps) AS laps"
      " FROM results r WHERE r.pilot_id = ?", {id_s(id)});
  o += ",\"totals\":" + tot.substr(1, tot.size() - 2);
  o += ",\"results\":" + rows_json(
      "SELECT ra.id AS race_id, ra.confirmed, e.id AS event_id, e.name AS event, h.kind, h.round, h.number, h.bracket_label,"
      " r.position, (SELECT COUNT(*) FROM results x WHERE x.race_id = r.race_id) AS pilots, r.laps, r.best_s, r.best3_s,"
      " r.total_s, r.status, ra.mode"
      " FROM results r JOIN races ra ON ra.id = r.race_id LEFT JOIN heats h ON h.id = ra.heat_id LEFT JOIN events e ON e.id = ra.event_id"
      " WHERE r.pilot_id = ? ORDER BY ra.id DESC LIMIT 5000", {id_s(id)});
  // events entered, with where they finished (the event's final order: bracket places, then qualifying)
  std::vector<std::tuple<int64_t, std::string, std::string>> evs;
  {
    Stmt st(_db, "SELECT e.id, e.name, e.date FROM entrants en JOIN events e ON e.id = en.event_id WHERE en.pilot_id = ?"
                 " ORDER BY e.date DESC, e.id DESC", {id_s(id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW)
      evs.emplace_back(sqlite3_column_int64(st.s, 0), reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1)),
                       reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2)));
  }
  o += ",\"events\":[";
  for (size_t i = 0; i < evs.size(); i++) {
    const auto &[eid, name, date] = evs[i];
    const auto rk = ranking(eid);
    int place = 0;
    for (size_t k = 0; k < rk.size(); k++)
      if (rk[k].first == id) place = static_cast<int>(k) + 1;
    bool complete = false;
    bracket_places(eid, complete);
    o += (i ? ",{" : "{") + std::string("\"event_id\":") + id_s(eid) + ",\"name\":" + jesc(name.c_str()) + ",\"date\":" + jesc(date.c_str()) +
         ",\"place\":" + (place ? std::to_string(place) : "null") + ",\"of\":" + std::to_string(rk.size()) +
         ",\"final\":" + (complete ? "true" : "false") + "}";
  }
  return o + "]}";
}

bool Store::pilot_brief(int64_t id, std::string &name, std::string &bands, std::string &channel) {
  if (!_db) return false;
  Stmt st(_db, "SELECT name, bands, channel FROM pilots WHERE id = ?", {id_s(id)}, _err);
  if (!st || sqlite3_step(st.s) != SQLITE_ROW) return false;
  name = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0));
  bands = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 1));
  channel = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2));
  return true;
}

void Store::personal_best(int64_t id, double &best_s, double &best3_s) {
  best_s = best3_s = 0;
  if (!_db || !id) return;
  Stmt st(_db, "SELECT MIN(CASE WHEN best_s > 0 THEN best_s END), MIN(CASE WHEN best3_s > 0 THEN best3_s END) FROM results"
               " WHERE pilot_id = ? AND status = 'ok'", {id_s(id)}, _err);
  if (st && sqlite3_step(st.s) == SQLITE_ROW) {
    best_s = sqlite3_column_double(st.s, 0);
    best3_s = sqlite3_column_double(st.s, 1);
  }
}

bool Store::backup(const std::string &path, std::string &err) {
  if (!_db) {
    err = "the database is not open";
    return false;
  }
  std::string lit = "'";
  for (char c : path) lit += c == '\'' ? std::string("''") : std::string(1, c);
  lit += "'";
  std::remove(path.c_str());  // VACUUM INTO will not overwrite
  if (!exec("VACUUM INTO " + lit)) {
    err = _err;
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- event DQ, round robin, reopening a result
bool Store::set_dq(int64_t event_id, int64_t pilot_id, bool on) {
  if (!_db) return false;
  Stmt st(_db, "UPDATE entrants SET dq = ? WHERE event_id = ? AND pilot_id = ?", {on ? "1" : "0", id_s(event_id), id_s(pilot_id)}, _err);
  return st && sqlite3_step(st.s) == SQLITE_DONE && sqlite3_changes(_db) > 0;
}

std::set<int64_t> Store::dq_of(int64_t event_id) {
  std::set<int64_t> v;
  if (!_db) return v;
  Stmt st(_db, "SELECT pilot_id FROM entrants WHERE event_id = ? AND dq = 1", {id_s(event_id)}, _err);
  while (st && sqlite3_step(st.s) == SQLITE_ROW) v.insert(sqlite3_column_int64(st.s, 0));
  return v;
}

std::vector<Standing> Store::round_robin(int64_t event_id) {
  PointsRule r;
  r.fastest_bonus = 0;
  {
    Stmt st(_db, "SELECT rr_points FROM events WHERE id = ?", {id_s(event_id)}, _err);
    if (st && sqlite3_step(st.s) == SQLITE_ROW) {
      const std::vector<int> t = parse_points(reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0)));
      r.table = t.empty() ? std::vector<int>{4, 3, 2, 1} : t;
    }
  }
  const std::set<int64_t> dq = dq_of(event_id);
  std::vector<int64_t> heats;
  {
    Stmt st(_db, "SELECT h.id FROM heats h WHERE h.event_id = ? AND h.kind = 'round' AND EXISTS (SELECT 1 FROM races WHERE heat_id = h.id)"
                 " ORDER BY h.round, h.number", {id_s(event_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW) heats.push_back(sqlite3_column_int64(st.s, 0));
  }
  std::vector<Placing> units;
  for (int64_t h : heats) {
    Placing p;
    Stmt st(_db, "SELECT pilot_id, best_s FROM results WHERE race_id = (SELECT MAX(id) FROM races WHERE heat_id = ?)"
                 " AND status = 'ok' AND pilot_id IS NOT NULL ORDER BY position", {id_s(h)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW) {
      const int64_t pid = sqlite3_column_int64(st.s, 0);
      if (dq.count(pid)) continue;
      p.order.push_back(pid);
      p.best_s.push_back(sqlite3_column_double(st.s, 1));
    }
    units.push_back(p);
  }
  std::vector<Standing> out = tally(r, units);
  // pilots who flew round heats but have no points yet (DNS, DNF, last places past the table) still get a line
  Stmt st(_db, "SELECT DISTINCT r.pilot_id FROM results r JOIN races ra ON ra.id = r.race_id JOIN heats h ON h.id = ra.heat_id"
               " WHERE h.event_id = ? AND h.kind = 'round' AND r.pilot_id IS NOT NULL", {id_s(event_id)}, _err);
  while (st && sqlite3_step(st.s) == SQLITE_ROW) {
    const int64_t pid = sqlite3_column_int64(st.s, 0);
    if (dq.count(pid) || std::any_of(out.begin(), out.end(), [&](const Standing &x) { return x.pilot_id == pid; })) continue;
    Standing z;
    z.pilot_id = pid;
    out.push_back(z);
  }
  return out;
}

int64_t Store::latest_race(int64_t heat_id) {
  if (!_db) return 0;
  Stmt st(_db, "SELECT MAX(id) FROM races WHERE heat_id = ?", {id_s(heat_id)}, _err);
  return st && sqlite3_step(st.s) == SQLITE_ROW && sqlite3_column_type(st.s, 0) != SQLITE_NULL ? sqlite3_column_int64(st.s, 0) : 0;
}

bool Store::load_race(int64_t race_id, Format &f, std::string &started, std::vector<Run> &runs) {
  if (!_db) return false;
  {
    Stmt st(_db, "SELECT mode, laps, time_s, COALESCE(started, ''), COALESCE(rounds, 1), COALESCE(limit_s, 0), COALESCE(step_s, 1), COALESCE(grace, 0) FROM races WHERE id = ?", {id_s(race_id)}, _err);
    if (!st || sqlite3_step(st.s) != SQLITE_ROW) return false;
    const std::string mode = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 0));
    f.mode = mode_from(mode);
    f.grace = sqlite3_column_int(st.s, 7);
    f.laps = sqlite3_column_int(st.s, 1);
    f.time_s = sqlite3_column_double(st.s, 2);
    f.rounds = std::max(1, sqlite3_column_int(st.s, 4));
    f.limit_s = sqlite3_column_double(st.s, 5);
    f.step_s = sqlite3_column_double(st.s, 6);
    started = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 3));
    if (f.mode == Mode::elimination) f.every_s = f.time_s;  // saved as the race's time: each round's length (0: by laps)
    if (mode == "missout") f.laps = 1, f.every_s = 0;  // miss and out (before 0.9.3.11): one out every lap
  }
  runs.clear();
  {
    Stmt st(_db, "SELECT slot, COALESCE(pilot_id, 0), COALESCE(name, ''), COALESCE(channel, ''), COALESCE(status, 'ok'),"
                 " COALESCE(penalty_s, 0), COALESCE(out_round, 0), COALESCE(team, 0), COALESCE(target_s, 0), COALESCE(pit_off, '') FROM results WHERE race_id = ? ORDER BY slot", {id_s(race_id)}, _err);
    while (st && sqlite3_step(st.s) == SQLITE_ROW) {
      Run r;
      r.slot = sqlite3_column_int(st.s, 0);
      r.pilot_id = sqlite3_column_int64(st.s, 1);
      r.name = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 2));
      r.channel = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 3));
      r.status = reinterpret_cast<const char *>(sqlite3_column_text(st.s, 4));
      r.penalty_s = sqlite3_column_double(st.s, 5);
      r.out_round = sqlite3_column_int(st.s, 6);
      r.team = sqlite3_column_int(st.s, 7);
      r.target_s = sqlite3_column_double(st.s, 8);
      off_parse(r, reinterpret_cast<const char *>(sqlite3_column_text(st.s, 9)));
      runs.push_back(r);
    }
  }
  Stmt st(_db, "SELECT slot, t, manual, removed, early FROM passes WHERE race_id = ? ORDER BY slot, t", {id_s(race_id)}, _err);
  while (st && sqlite3_step(st.s) == SQLITE_ROW) {
    const int slot = sqlite3_column_int(st.s, 0);
    for (Run &r : runs)
      if (r.slot == slot) {
        Pass p;
        p.t = sqlite3_column_double(st.s, 1);
        p.manual = sqlite3_column_int(st.s, 2) != 0;
        p.removed = sqlite3_column_int(st.s, 3) != 0;
        p.early = sqlite3_column_int(st.s, 4) != 0;
        r.passes.push_back(p);
      }
  }
  return !runs.empty();
}

int64_t Store::race_heat(int64_t race_id) {
  if (!_db) return -1;
  Stmt st(_db, "SELECT COALESCE(heat_id, 0) FROM races WHERE id = ?", {id_s(race_id)}, _err);
  if (!st || sqlite3_step(st.s) != SQLITE_ROW) return -1;
  return sqlite3_column_int64(st.s, 0);
}

std::string Store::races_json(int limit) {
  return rows_json(
      "SELECT r.id, r.heat_id, r.event_id, r.mode, r.laps, COALESCE(r.rounds, 1) AS rounds, r.time_s, COALESCE(r.started, '') AS started, r.confirmed,"
      " COALESCE(e.name, '') AS event, COALESCE(e.status, '') AS event_status, COALESCE(h.kind, '') AS kind, h.round, h.number,"
      " COALESCE(h.bracket_label, '') AS bracket_label,"
      " (SELECT MAX(id) FROM races WHERE heat_id = r.heat_id) AS latest,"
      " (SELECT GROUP_CONCAT(name, ' v ') FROM (SELECT name FROM results WHERE race_id = r.id ORDER BY slot)) AS pilots"
      " FROM races r LEFT JOIN events e ON e.id = r.event_id LEFT JOIN heats h ON h.id = r.heat_id"
      " ORDER BY r.id DESC LIMIT ?",
      {std::to_string(std::max(1, std::min(limit, 500)))});
}

std::string Store::race_detail_json(int64_t race_id) {
  const std::string id = id_s(race_id);
  const std::string race = rows_json(
      "SELECT r.id, r.heat_id, r.event_id, r.mode, r.laps, COALESCE(r.rounds, 1) AS rounds, r.time_s, COALESCE(r.started, '') AS started, r.confirmed,"
      " COALESCE(e.name, '') AS event, COALESCE(e.status, '') AS event_status, COALESCE(h.kind, '') AS kind, h.round, h.number,"
      " COALESCE(h.bracket_label, '') AS bracket_label, (SELECT MAX(id) FROM races WHERE heat_id = r.heat_id) AS latest"
      " FROM races r LEFT JOIN events e ON e.id = r.event_id LEFT JOIN heats h ON h.id = r.heat_id WHERE r.id = ?", {id});
  if (race == "[]") return "";
  const std::string results = rows_json("SELECT slot, pilot_id, name, channel, position, laps, total_s, best_s, best3_s, holeshot_s, finished, status, penalty_s, team, target_s"
                                        " FROM results WHERE race_id = ? ORDER BY slot", {id});
  const std::string passes = rows_json("SELECT slot, t, manual, removed, early FROM passes WHERE race_id = ? ORDER BY slot, t", {id});
  return "{\"race\":" + race.substr(1, race.size() - 2) + ",\"results\":" + results + ",\"passes\":" + passes + "}";
}

bool Store::write_results(int64_t race, const std::vector<Run> &runs, const std::vector<Outcome> &out) {
  bool ok = true;
  for (size_t i = 0; ok && i < runs.size(); i++) {
    const Run &r = runs[i];
    const Outcome &o = out[i];
    ok = insert("INSERT INTO results (race_id, slot, pilot_id, name, channel, position, laps, total_s, best_s, best3_s,"
                " holeshot_s, finished, status, penalty_s, out_round, team, target_s, pit_off) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                {id_s(race), std::to_string(r.slot), r.pilot_id ? id_s(r.pilot_id) : kNull, r.name, r.channel,
                 std::to_string(o.position), std::to_string(o.laps), num_s(o.total_s), num_s(o.best_s), num_s(o.best3_s),
                 num_s(o.holeshot_s), o.finished ? "1" : "0", r.status, num_s(r.penalty_s), std::to_string(r.out_round),
                 std::to_string(r.team), num_s(r.target_s), off_text(r)}) != 0;
    for (const Pass &p : r.passes)
      if (ok)
        ok = insert("INSERT INTO passes (race_id, slot, t, manual, removed, early) VALUES (?, ?, ?, ?, ?, ?)",
                    {id_s(race), std::to_string(r.slot), num_s(p.t), p.manual ? "1" : "0", p.removed ? "1" : "0", p.early ? "1" : "0"}) != 0;
  }
  return ok;
}

bool Store::update_race(int64_t race_id, const Heat *heat, const std::vector<Run> &runs, const std::vector<Outcome> &out) {
  if (!_db || !exec("BEGIN")) return false;
  bool ok = exec("DELETE FROM results WHERE race_id = " + id_s(race_id)) && exec("DELETE FROM passes WHERE race_id = " + id_s(race_id));
  ok = ok && write_results(race_id, runs, out);
  ok = ok && exec("UPDATE races SET confirmed = datetime('now', 'localtime') WHERE id = " + id_s(race_id));
  if (ok && heat) ok = exec("UPDATE heats SET status = 'done' WHERE id = " + id_s(heat->id));
  exec(ok ? "COMMIT" : "ROLLBACK");
  if (ok && heat) after_race(heat->id);
  return ok;
}

int64_t Store::save_race(const Heat *heat, const Format &f, const std::string &started, const std::vector<Run> &runs,
                         const std::vector<Outcome> &out) {
  if (!_db || !exec("BEGIN")) return 0;
  const int64_t race = insert("INSERT INTO races (heat_id, event_id, mode, laps, time_s, started, rounds, limit_s, step_s, grace) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                              {heat ? id_s(heat->id) : kNull, heat ? id_s(heat->event_id) : kNull, mode_name(f.mode),
                               std::to_string(f.laps), num_s(f.time_s), started, std::to_string(f.rounds), num_s(f.limit_s), num_s(f.step_s),
                               std::to_string(f.grace)});
  bool ok = race != 0 && write_results(race, runs, out);
  if (ok && heat) ok = exec("UPDATE heats SET status = 'done' WHERE id = " + id_s(heat->id));
  exec(ok ? "COMMIT" : "ROLLBACK");
  if (ok && heat) after_race(heat->id);
  return ok ? race : 0;
}

}  // namespace arx::league
