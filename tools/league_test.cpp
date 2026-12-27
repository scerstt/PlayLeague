// Checks of the race scoring (src/league): finish rules, positions, marshalling. Prints failures; exit 1 on any.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <cstdio>
#include <string>

#include "league.h"
#include "zipfile.h"
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace arx::league;

static int fails = 0;
#define CHECK(c)                                                    \
  do {                                                              \
    if (!(c)) {                                                     \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);      \
      fails++;                                                      \
    }                                                               \
  } while (0)

static Run run(int slot, std::initializer_list<double> ts, const char *status = "ok") {
  Run r;
  r.slot = slot;
  r.name = "P" + std::to_string(slot);
  for (double t : ts) {
    Pass p;
    p.t = t;
    r.passes.push_back(p);
  }
  r.status = status;
  return r;
}
static bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

int main() {
  {  // first to 3 laps: finish order by the 3rd lap's pass; extra passes after the finish do not count
    Format f;
    f.mode = Mode::laps;
    f.laps = 3;
    std::vector<Run> rs = {run(1, {2, 12, 22, 33, 40}), run(2, {1.5, 11, 21, 31}), run(3, {2, 14, 26})};
    auto o = score(f, rs);
    CHECK(o[1].position == 1 && o[0].position == 2 && o[2].position == 3);
    CHECK(o[0].laps == 3 && o[0].finished && near(o[0].finish_s, 33));
    CHECK(!o[0].counted[4]);
    CHECK(o[2].laps == 2 && !o[2].finished);
    CHECK(!over(f, rs, o, 40));  // pilot 3 still racing
    rs[2].status = "dnf";
    o = score(f, rs);
    CHECK(over(f, rs, o, 40) && o[2].position == 3);
  }
  {  // a struck-out pass (double count) and a penalty change the order
    Format f;
    f.mode = Mode::laps;
    f.laps = 2;
    std::vector<Run> rs = {run(1, {1, 5, 20, 30}), run(2, {1, 11, 22})};
    auto o = score(f, rs);
    CHECK(o[0].position == 1 && near(o[0].finish_s, 20));
    rs[0].passes[1].removed = true;  // 5 s was a ghost
    o = score(f, rs);
    CHECK(near(o[0].finish_s, 30) && o[1].position == 1);
    rs[0].passes[1].removed = false;
    rs[0].penalty_s = 5;
    o = score(f, rs);
    CHECK(o[0].position == 2);  // 20 + 5 > 22
  }
  {  // MultiGP qualifying: best 3 consecutive laps in 120 s, the lap at the horn counts
    Format f;
    f.mode = Mode::best3;
    f.time_s = 60;
    std::vector<Run> rs = {run(1, {2, 12, 22, 32, 40, 48, 57, 66, 80}), run(2, {2, 11, 20, 29}), run(3, {2, 12})};
    auto o = score(f, rs);
    CHECK(near(o[0].best3_s, 25));  // 32 -> 40 -> 48 -> 57: 8 + 8 + 9
    CHECK(o[0].counted[7] && !o[0].counted[8]);  // 66 is the lap at the horn; 80 is after
    CHECK(o[0].finished);
    CHECK(near(o[1].best3_s, 27) && !o[1].finished);
    CHECK(o[0].position == 1 && o[1].position == 2 && o[2].position == 3);
    CHECK(!over(f, rs, o, 70) && over(f, rs, o, 60 + kGraceS + 1));
  }
  {  // timed: most laps, then who got there first; DQ goes last
    Format f;
    f.mode = Mode::timed;
    f.time_s = 30;
    std::vector<Run> rs = {run(1, {1, 10, 20, 31}), run(2, {1, 9, 18, 27, 36}), run(3, {1, 8, 15, 22, 29, 36}, "dq")};
    auto o = score(f, rs);
    CHECK(o[1].laps == 4 && o[0].laps == 3);
    CHECK(o[1].position == 1 && o[0].position == 2 && o[2].position == 3);
  }
  {  // channels: Raceband sets, and spreading over other bands; a pilot limited to one band
    std::vector<Channel> all;
    const char *names[] = {"R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8"};
    const double mhz[] = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917, 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880};
    for (int i = 0; i < 16; i++) all.push_back({names[i], mhz[i]});
    auto c = plan_channels({"", "", "", ""}, "R", all);
    CHECK(c[0] == "R1" && c[1] == "R3" && c[2] == "R6" && c[3] == "R8");
    c = plan_channels({"", "F"}, "RF", all);
    CHECK(c[1][0] == 'F');
    c = plan_channels({"", "", ""}, "F", all);
    CHECK(c[0][0] == 'F' && c[0] != c[1] && c[1] != c[2]);
    // the pilots' own channels (picked on the Slots page) stay: R2 + R5, not the standard R1 + R8
    c = plan_channels({"", ""}, "R", all, {"R2", "R5"});
    CHECK(c[0] == "R2" && c[1] == "R5");
    // one has a channel: kept, the other as far from it as can be
    c = plan_channels({"", ""}, "R", all, {"R2", ""});
    CHECK(c[0] == "R2" && c[1] == "R8");
    // a clash (the same channel, or within 15 MHz): the first keeps it, the second is planned away from it
    c = plan_channels({"", ""}, "R", all, {"R5", "R5"});
    CHECK(c[0] == "R5" && c[1] != "R5" && c[1] != "F4" && c[1] != "F5");
    // a channel the pilot's transmitter can't do: planned
    c = plan_channels({"F", ""}, "RF", all, {"R2", "R5"});
    CHECK(c[0][0] == 'F' && c[1] == "R5");
    // everyone on one adapter: F1..F4, whatever they usually fly; a set that fits already stays; 5 pilots: none
    using V = std::vector<std::string>;
    CHECK(plan_one_adapter({"", "", "", ""}, all, {"R1", "R3", "R6", "R8"}, 64) == V({"F1", "F2", "F3", "F4"}));
    CHECK(plan_one_adapter({"", "", "", ""}, all, {}, 64) == V({"F1", "F2", "F3", "F4"}));
    CHECK(plan_one_adapter({"", ""}, all, {"R2", "R3"}, 64) == V({"R2", "R3"}));
    CHECK(plan_one_adapter({"", ""}, all, {"R1", "R3"}, 64) == V({"F1", "F4"}));
    CHECK(plan_one_adapter({"F", "", "R"}, all, {}, 64) == V({"F1", "F4", "R4"}));
    CHECK(plan_one_adapter({"R", "R", "R"}, all, {}, 64).empty());
    CHECK(plan_one_adapter({"R", "R", "R"}, all, {}, 76).size() == 3);
    {  // one Raceband-only pilot among four: still a set that fits
      const V v = plan_one_adapter({"R", "", "", ""}, all, {}, 64);
      CHECK(v.size() == 4 && v[0][0] == 'R');
    }
    CHECK(plan_one_adapter({"", "", "", "", ""}, all, {}, 64).empty());
    // generated qualifying heats keep each pilot's channel (the bug: R2 + R5 on the Slots page became R1 + R8)
    const std::string path = std::string(std::getenv("TEMP") ? std::getenv("TEMP") : ".") + "\\league_test_ch.db";
    std::remove(path.c_str());
    {
      Store db;
      std::string err;
      CHECK(db.open(path, err));
      const int64_t a = db.add_pilot({{"name", "Ann"}}), b = db.add_pilot({{"name", "Bob"}});
      CHECK(db.set_usual_channel(a, "R2") && db.set_usual_channel(b, "R5"));
      const int64_t ev = db.add_event({{"name", "Ch"}, {"heat_size", "4"}});
      CHECK(db.set_entrants(ev, {a, b}));
      auto plan = [&](const std::vector<std::string> &bands, const std::vector<std::string> &pref) { return plan_channels(bands, "R", all, pref); };
      CHECK(db.generate_round(ev, "qualifying", plan) == 1);
      const std::string ej = db.event_json(ev);
      CHECK(ej.find("\"name\":\"Ann\",\"callsign\":\"\",\"bands\":\"\",\"channel\":\"R2\"") != std::string::npos);
      CHECK(ej.find("\"name\":\"Bob\",\"callsign\":\"\",\"bands\":\"\",\"channel\":\"R5\"") != std::string::npos);
      // a channel changed by hand on one heat goes into the pilot's other unraced heats; a pilot it now clashes
      // with there is planned again, the changed pilot keeps it
      CHECK(db.generate_round(ev, "qualifying", plan) == 1);  // round 2: Ann R2, Bob R5 again
      std::vector<int64_t> hs;
      const std::string ej2 = db.event_json(ev);
      for (size_t p = ej2.find("\"heat\":{\"id\":"); p != std::string::npos; p = ej2.find("\"heat\":{\"id\":", p + 1)) hs.push_back(std::atoll(ej2.c_str() + p + 13));
      CHECK(hs.size() == 2);
      Heat h1, h2;
      CHECK(db.heat(hs[0], h1) && db.heat(hs[1], h2));
      // Ann moves to Bob's R5 in heat 1 (Bob to R7 there): in heat 2 Ann takes R5 and Bob is planned away from it
      std::vector<int64_t> ids1;
      std::vector<std::string> ch1;
      for (const auto &p : h1.pilots) ids1.push_back(p.pilot_id), ch1.push_back(p.pilot_id == a ? "R5" : "R7");
      CHECK(db.set_heat_pilots(hs[0], ids1, ch1, plan));
      const auto moved = db.carry_channel(hs[0], a, "R5", plan);
      CHECK(moved.size() == 1 && moved[0] == hs[1]);
      CHECK(db.heat(hs[1], h2));
      for (const auto &p : h2.pilots) {
        if (p.pilot_id == a) CHECK(p.channel == "R5");
        if (p.pilot_id == b) CHECK(p.channel != "R5" && !p.channel.empty());
      }
      CHECK(db.carry_channel(hs[0], a, "R5", plan).empty());  // already there: nothing to change
    }
    std::remove(path.c_str());
  }
  {  // league points: position table + fastest-lap bonus, ties broken by wins
    PointsRule r;
    r.table = parse_points("10, 8 ,6");
    CHECK(r.table.size() == 3 && r.table[1] == 8);
    r.fastest_bonus = 2;
    Placing e1, e2;
    e1.order = {1, 2, 3, 4};
    e1.best_s = {10.0, 9.5, 11.0, 0};  // pilot 2 has the fastest lap
    e2.order = {2, 1};
    e2.best_s = {9.9, 10.1};
    auto t = tally(r, {e1, e2});
    // 1: 10 + 8 = 18; 2: 8 + 2 + 10 + 2 = 22; 3: 6; 4: 0 (past the table)
    CHECK(t[0].pilot_id == 2 && t[0].points == 22 && t[0].bonuses == 2 && t[0].wins == 1);
    CHECK(t[1].pilot_id == 1 && t[1].points == 18 && t[1].per_unit[0] == 10 && t[1].per_unit[1] == 8);
    CHECK(t[3].pilot_id == 4 && t[3].points == 0 && t[3].units == 1);
    CHECK(near(t[0].best_s, 9.5));
    r.fastest_bonus = 0;
    Placing a, b;
    a.order = {5, 6};
    b.order = {6, 5};
    r.table = {3, 3};
    t = tally(r, {a, b});
    CHECK(t[0].points == 6 && t[1].points == 6);  // level on points and wins: the order is stable
    CHECK(points_text(parse_points("x5;4 3")) == "5, 4, 3");
  }
  {  // the store: pilots, an event in a league, a generated round, a confirmed race, the league table
    const std::string path = std::string(std::getenv("TEMP") ? std::getenv("TEMP") : ".") + "\\league_test.db";
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
    {
      Store db;
      std::string err;
      CHECK(db.open(path, err));
      const int64_t a = db.add_pilot({{"name", "Alex"}}), b = db.add_pilot({{"name", "Bea"}}), c = db.add_pilot({{"name", "Chris"}, {"bands", "R"}});
      CHECK(a && b && c);
      const int64_t lg = db.add_league({{"name", "Club"}, {"points", "10, 8, 6"}, {"fastest_bonus", "2"}});
      const int64_t ev = db.add_event({{"name", "Night 1"}, {"heat_size", "4"}, {"qual_mode", "best3"}, {"league_id", std::to_string(lg)}});  // qualifying on best 3 laps (the default is first to N)
      CHECK(lg && ev);
      CHECK(db.set_entrants(ev, {a, b, c}));
      std::vector<Channel> all = {{"R1", 5658}, {"R2", 5695}, {"R3", 5732}, {"R4", 5769}, {"R5", 5806}, {"R6", 5843}, {"R7", 5880}, {"R8", 5917}};
      auto plan = [&](const std::vector<std::string> &bands, const std::vector<std::string> &pref) { return plan_channels(bands, "R", all, pref); };
      CHECK(db.generate_round(ev, "qualifying", plan) == 1);
      const std::string ej = db.event_json(ev);
      CHECK(ej.find("\"R5\"") != std::string::npos && ej.find("\"league\":{") != std::string::npos);
      // the heat: Bea wins on best 3 laps, Alex has the fastest single lap
      Heat h;
      const size_t hid = ej.find("\"heat\":{\"id\":");
      CHECK(hid != std::string::npos && db.heat(std::atoll(ej.c_str() + hid + 13), h) && h.pilots.size() == 3);
      std::vector<Run> rs;
      for (const auto &p : h.pilots) {
        Run r = run(p.slot, {});
        r.pilot_id = p.pilot_id;
        r.name = p.name;
        rs.push_back(r);
      }
      auto laps = [](Run &r, std::initializer_list<double> ts) { for (double t : ts) { Pass p; p.t = t; r.passes.push_back(p); } };
      laps(rs[0], {1, 9, 21, 33, 45, 125});   // Alex: 8 12 12 12 -> best 3 = 32, best lap 8
      laps(rs[1], {1, 11, 21, 31, 41, 126});  // Bea: 10 10 10 10 -> best 3 = 30
      laps(rs[2], {1, 13, 25, 37, 121});      // Chris: 12 12 12 -> best 3 = 36
      auto out = score(h.format, rs);
      CHECK(h.format.mode == Mode::best3 && out[1].position == 1 && out[0].position == 2);
      CHECK(db.save_race(&h, h.format, "2026-11-12 20:00:00", rs, out) > 0);
      const std::string lj = db.league_json(lg);
      // event ranking Bea, Alex, Chris: 10, 8, 6; Alex's 8 s lap is the event's fastest: +2
      CHECK(lj.find("\"name\":\"Bea\",\"callsign\":\"\",\"points\":10") != std::string::npos);
      CHECK(lj.find("\"name\":\"Alex\",\"callsign\":\"\",\"points\":10") != std::string::npos);
      CHECK(lj.find("\"name\":\"Chris\",\"callsign\":\"\",\"points\":6") != std::string::npos);
      CHECK(lj.find("\"position\":1,\"pilot_id\":" + std::to_string(b)) != std::string::npos);  // level on 10: Bea has the win
      CHECK(db.update_league(lg, {{"basis", "heat"}}));
      CHECK(db.league_json(lg).find("Night 1 · Qualifying 1 · Heat 1") != std::string::npos);
      CHECK(db.remove_league(lg) && db.event_json(ev).find("\"league\":null") != std::string::npos);
      if (fails) std::printf("event: %s\nleague: %s\n", ej.c_str(), lj.c_str());
    }
    {  // an elimination race keeps who went out in which round, and its round length, through save and load
      Store db;
      std::string err;
      CHECK(db.open(path, err));
      Format ef;
      ef.mode = Mode::elimination;
      ef.every_s = ef.time_s = 60;
      std::vector<Run> rs = {run(1, {1, 20, 40}), run(2, {1, 30}), run(3, {1, 15, 30, 45, 75})};
      rs[1].out_round = 1, rs[0].out_round = 2;
      const int64_t id = db.save_race(nullptr, ef, "", rs, score(ef, rs));
      Format f2;
      std::string st;
      std::vector<Run> back;
      CHECK(id > 0 && db.load_race(id, f2, st, back) && back.size() == 3);
      CHECK(f2.mode == Mode::elimination && f2.every_s == 60);
      CHECK(back.size() == 3 && back[0].out_round == 2 && back[1].out_round == 1 && back[2].out_round == 0);
    }
    std::remove(path.c_str());
  }
  // ---- brackets: every template is consistent
  for (const auto &[type, size] : std::vector<std::pair<std::string, int>>{{"final", 4}, {"single", 8}, {"single", 16}, {"double", 8}, {"double", 16}}) {
    const auto t = bracket_template(type, size);
    CHECK(!t.empty());
    std::vector<int> seeds(size + 1, 0), places(size + 1, 0);
    std::map<std::pair<int, int>, int> used;  // (heat, pos) -> times taken by a later heat
    int finals = 0;
    for (size_t k = 0; k < t.size(); k++) {
      finals += t[k].final;
      CHECK(t[k].from.size() == 4 && t[k].places.size() == 4);
      for (const auto &f : t[k].from) {
        if (!f.heat) seeds[f.pos]++;
        else {
          CHECK(f.heat >= 1 && static_cast<size_t>(f.heat) <= k);  // only from earlier heats
          used[{f.heat, f.pos}]++;
        }
      }
      for (int p : t[k].places)
        if (p) places[p]++;
    }
    CHECK(finals == 1 && t.back().final);
    for (int i = 1; i <= size; i++) CHECK(seeds[i] == 1 && places[i] == 1);
    for (size_t k = 0; k < t.size(); k++)  // each finishing position: goes on to exactly one heat, or is a place
      for (int pos = 1; pos <= 4; pos++) CHECK((used[{static_cast<int>(k) + 1, pos}] + (t[k].places[pos - 1] ? 1 : 0) == 1));
  }
  CHECK(bracket_size_for(3) == 4 && bracket_size_for(6) == 8 && bracket_size_for(12) == 16 && bracket_size_for(30) == 16);

  {  // a whole 8-pilot double elimination with a chase-the-ace final, through the store
    // ARX_DEMO_DB=path: leave a half-run bracket there (to look at in the app) instead of finishing the test
    const char *demo = std::getenv("ARX_DEMO_DB");
    const std::string path = demo ? std::string(demo)
                                  : std::string(std::getenv("TEMP") ? std::getenv("TEMP") : ".") + "\\league_bracket_test.db";
    for (const char *x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
    {
      Store db;
      std::string err;
      CHECK(db.open(path, err));
      std::vector<int64_t> p;  // seeded in this order: pilot k is the k-th best qualifier
      for (int k = 1; k <= 8; k++) p.push_back(db.add_pilot({{"name", "P" + std::to_string(k)}}));
      const int64_t ev = db.add_event({{"name", "Bracket night"}});
      CHECK(db.set_entrants(ev, p));
      std::vector<Channel> all = {{"R1", 5658}, {"R2", 5695}, {"R3", 5732}, {"R4", 5769}, {"R5", 5806}, {"R6", 5843}, {"R7", 5880}, {"R8", 5917}};
      auto plan = [&](const std::vector<std::string> &bands, const std::vector<std::string> &pref) { return plan_channels(bands, "R", all, pref); };
      CHECK(db.generate_bracket(ev, "double", 0, true, plan, err) == 0 && !err.empty());  // no qualifying yet
      // qualifying: one heat, best 3 laps in pilot order (P1 fastest)
      const int64_t qh = db.add_heat(ev, "qualifying", p, plan);
      Heat h;
      CHECK(db.heat(qh, h));
      auto race = [&](int64_t heat_id, const std::vector<int64_t> &finish_order) {  // a race finishing in this order
        Heat x;
        db.heat(heat_id, x);
        std::vector<Run> rs;
        for (const auto &hp : x.pilots) {
          Run r = run(hp.slot, {});
          r.pilot_id = hp.pilot_id;
          r.name = hp.name;
          const size_t rank = std::find(finish_order.begin(), finish_order.end(), hp.pilot_id) - finish_order.begin();
          const double lap = 10 + rank;  // the k-th finisher laps 1 s slower
          for (int i = 0; i <= 13; i++) {
            Pass q;
            q.t = 1 + i * lap;
            r.passes.push_back(q);
          }
          rs.push_back(r);
        }
        db.save_race(&x, x.format, "", rs, score(x.format, rs));
        db.resolve(ev, plan);
      };
      race(qh, p);
      err.clear();
      CHECK(db.generate_bracket(ev, "double", 0, true, plan, err) == 6);
      auto heat_ids = [&] {  // bracket heats in template order
        std::vector<int64_t> ids;
        const std::string ej = db.event_json(ev);
        for (size_t at = ej.find("\"kind\":\"main\""); at != std::string::npos; at = ej.find("\"kind\":\"main\"", at + 1)) {
          const size_t idp = ej.rfind("\"heat\":{\"id\":", at);
          ids.push_back(std::atoll(ej.c_str() + idp + 13));
        }
        return ids;
      };
      std::vector<int64_t> b = heat_ids();
      CHECK(b.size() == 6);
      Heat h1, h2;
      db.heat(b[0], h1);
      db.heat(b[1], h2);
      auto ids_of = [](const Heat &x) { std::vector<int64_t> v; for (auto &hp : x.pilots) v.push_back(hp.pilot_id); return v; };
      CHECK((ids_of(h1) == std::vector<int64_t>{p[0], p[3], p[4], p[7]}));  // seeds 1 4 5 8
      CHECK((ids_of(h2) == std::vector<int64_t>{p[1], p[2], p[5], p[6]}));  // seeds 2 3 6 7
      CHECK(h1.format.mode == Mode::laps && h1.label == "Mains · Upper · Heat 1");
      {  // pilots changed by hand: kept when the bracket fills in again, swaps, empty places, reset
        using V = std::vector<int64_t>;
        CHECK(db.set_bracket_pilot(b[0], p[7], p[6], plan, err));  // P7 into P8's place: they swap
        db.resolve(ev, plan);
        db.heat(b[0], h1), db.heat(b[1], h2);
        CHECK((ids_of(h1) == V{p[0], p[3], p[4], p[6]}));
        CHECK((ids_of(h2) == V{p[1], p[2], p[5], p[7]}));
        CHECK(db.event_json(ev).find("\"hand\":" + std::to_string(p[6])) != std::string::npos);
        CHECK(!db.set_bracket_pilot(b[3], p[0], p[1], plan, err));  // upper heat 4: not decided, P1 is not in it
        CHECK(!db.set_bracket_pilot(b[0], p[1], p[2], plan, err));  // P2 is not in heat 1
        CHECK(db.set_bracket_pilot(b[1], p[5], 0, plan, err));      // P6 out of heat 2 ...
        db.heat(b[1], h2);
        CHECK((ids_of(h2) == V{p[1], p[2], p[7]}));
        CHECK(db.set_bracket_pilot(b[1], 0, p[5], plan, err));  // ... and back into the empty place
        db.heat(b[1], h2);
        CHECK((ids_of(h2) == V{p[1], p[2], p[5], p[7]}));
        CHECK(db.reset_bracket_heat(b[0], plan, err));  // heat 1 back to automatic, and P8's place in heat 2 with it
        db.heat(b[0], h1), db.heat(b[1], h2);
        CHECK((ids_of(h1) == V{p[0], p[3], p[4], p[7]}));
        CHECK((ids_of(h2) == V{p[1], p[2], p[5], p[6]}));
        CHECK(db.event_json(ev).find("\"hand\":" + std::to_string(p[6])) == std::string::npos);
        err.clear();
      }
      race(b[0], {p[4], p[0], p[3], p[7]});  // upset: seed 5 wins heat 1
      race(b[1], {p[1], p[2], p[5], p[6]});
      Heat lower, upper;
      db.heat(b[2], lower);
      db.heat(b[3], upper);
      CHECK((ids_of(lower) == std::vector<int64_t>{p[3], p[7], p[5], p[6]}));
      CHECK((ids_of(upper) == std::vector<int64_t>{p[4], p[0], p[1], p[2]}));
      race(b[2], {p[5], p[3], p[7], p[6]});  // places 7, 8: P8, P7
      race(b[3], {p[0], p[1], p[4], p[2]});
      if (!demo) {
      Heat lf;
      db.heat(b[4], lf);
      CHECK((ids_of(lf) == std::vector<int64_t>{p[5], p[3], p[4], p[2]}));
      race(b[4], {p[4], p[2], p[5], p[3]});  // places 5, 6: P6, P4
      Heat fin;
      db.heat(b[5], fin);
      CHECK((ids_of(fin) == std::vector<int64_t>{p[0], p[1], p[4], p[2]}));
      bool complete = true;
      db.bracket_places(ev, complete);
      CHECK(!complete);
      race(b[5], {p[1], p[0], p[4], p[2]});  // chase the ace: P2 wins once, the final stays open
      db.bracket_places(ev, complete);
      CHECK(!complete && db.event_json(ev).find("\"status\":\"pending\",\"bracket_label\":\"Final\"") != std::string::npos);
      race(b[5], {p[0], p[1], p[2], p[4]});  // P1 wins once
      db.bracket_places(ev, complete);
      CHECK(!complete);
      race(b[5], {p[0], p[4], p[1], p[2]});  // P1's second win: decided
      const auto places = db.bracket_places(ev, complete);
      CHECK(complete && places.size() == 8);
      // P1 2 wins, P2 1 win, then the deciding race's order: P5, P3
      std::vector<int64_t> want = {p[0], p[1], p[4], p[2], p[5], p[3], p[7], p[6]};
      for (size_t i = 0; i < places.size() && i < want.size(); i++) CHECK(places[i].first == want[i] && places[i].second == static_cast<int>(i) + 1);
      const auto rk = db.ranking(ev);  // the event's final order for league points follows the bracket
      CHECK(rk.size() == 8 && rk[0].first == p[0] && rk[2].first == p[4] && rk[7].first == p[6]);
      CHECK(!db.remove_bracket(ev, err));  // raced: refused
      // P1's profile: won the event (bracket place 1), 2 chase-the-ace wins among their race wins
      const std::string pj = db.pilot_json(p[0]);
      CHECK(pj.find("\"name\":\"Bracket night\",\"date\"") != std::string::npos && pj.find("\"place\":1,\"of\":8,\"final\":true") != std::string::npos);
      CHECK(pj.find("\"totals\":{\"races\":6,\"wins\":") != std::string::npos);  // qualifying, upper heats 1 and 4, 3 finals
      CHECK(db.pilot_json(999999) == "null");
      // a backup copy opens on its own and holds the event
      const std::string bk = path + ".backup.db";
      CHECK(db.backup(bk, err));
      {
        Store copy;
        std::string e2;
        CHECK(copy.open(bk, e2) && copy.events_json().find("Bracket night") != std::string::npos);
      }
      CHECK(db.backup(bk, err));  // again over the same file
      std::remove(bk.c_str());
      }
      if (fails) std::printf("event: %s\n", db.event_json(ev).c_str());
    }
    if (!demo)
      for (const char *x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
  }
  // ---- 1v1 duel brackets: every generated layout is consistent
  for (const char *type : {"single", "double"})
    for (int size : {2, 4, 8, 16, 32}) {
      const auto t = duel_template(type, size);
      CHECK(!t.empty());
      std::vector<int> seeds(size + 1, 0), places(size + 1, 0);
      std::map<std::pair<int, int>, int> used;
      int finals = 0;
      for (size_t k = 0; k < t.size(); k++) {
        finals += t[k].final;
        CHECK(t[k].from.size() == 2 && t[k].places.size() == 2);
        for (const auto &f : t[k].from) {
          if (!f.heat) seeds[f.pos]++;
          else {
            CHECK(f.heat >= 1 && static_cast<size_t>(f.heat) <= k);
            used[{f.heat, f.pos}]++;
          }
        }
        for (int p : t[k].places)
          if (p) places[p]++;
      }
      CHECK(finals == 1 && t.back().final);
      for (int i = 1; i <= size; i++) CHECK(seeds[i] == 1 && places[i] == 1);
      for (size_t k = 0; k < t.size(); k++)
        for (int pos = 1; pos <= 2; pos++) CHECK((used[{static_cast<int>(k) + 1, pos}] + (t[k].places[pos - 1] ? 1 : 0) == 1));
      // a double bracket has 2n - 2 duels (n - 1 upper, n - 2 lower, the grand final; no reset), a single one n - 1
      CHECK(static_cast<int>(t.size()) == (std::string(type) == "double" && size >= 4 ? 2 * size - 2 : size - 1));
    }
  CHECK(duel_size_for(5) == 8 && duel_size_for(2) == 2 && duel_size_for(40) == 32);
  {  // DNS sits between DNF and DQ
    Format f;
    f.mode = Mode::laps;
    f.laps = 2;
    std::vector<Run> rs = {run(1, {}, "dq"), run(2, {}, "dns"), run(3, {1, 9}, "dnf"), run(4, {1, 11, 21})};
    auto o = score(f, rs);
    CHECK(o[3].position == 1 && o[2].position == 2 && o[1].position == 3 && o[0].position == 4);
  }
  std::vector<Channel> rb = {{"R1", 5658}, {"R2", 5695}, {"R3", 5732}, {"R4", 5769}, {"R5", 5806}, {"R6", 5843}, {"R7", 5880}, {"R8", 5917}};
  auto rbplan = [&](const std::vector<std::string> &bands, const std::vector<std::string> &pref) { return plan_channels(bands, "R", rb, pref); };
  // a race of `heat_id` finishing in `finish_order` (the k-th finisher laps 1 s slower)
  auto race_in = [&](Store &db, int64_t heat_id, const std::vector<int64_t> &finish_order) {
    Heat x;
    db.heat(heat_id, x);
    std::vector<Run> rs;
    for (const auto &hp : x.pilots) {
      Run r = run(hp.slot, {});
      r.pilot_id = hp.pilot_id;
      r.name = hp.name;
      const size_t rank = std::find(finish_order.begin(), finish_order.end(), hp.pilot_id) - finish_order.begin();
      for (int i = 0; i <= 13; i++) {
        Pass q;
        q.t = 1 + i * (10.0 + rank);
        r.passes.push_back(q);
      }
      rs.push_back(r);
    }
    db.save_race(&x, x.format, "", rs, score(x.format, rs));
    return x;
  };
  auto main_heats = [](Store &db, int64_t ev) {
    std::vector<int64_t> ids;
    const std::string ej = db.event_json(ev);
    for (size_t at = ej.find("\"kind\":\"main\""); at != std::string::npos; at = ej.find("\"kind\":\"main\"", at + 1))
      ids.push_back(std::atoll(ej.c_str() + ej.rfind("\"heat\":{\"id\":", at) + 13));
    return ids;
  };
  {  // a 1v1 event: 6 pilots in an 8-duel double bracket (two byes), the favourite always wins
    const std::string path = std::string(std::getenv("TEMP") ? std::getenv("TEMP") : ".") + "\\league_duel_test.db";
    for (const char *x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
    {
      Store db;
      std::string err;
      CHECK(db.open(path, err));
      std::vector<int64_t> p;
      for (int k = 1; k <= 6; k++) p.push_back(db.add_pilot({{"name", "D" + std::to_string(k)}}));
      const int64_t ev = db.add_event({{"name", "Duels"}, {"format", "duel"}, {"heat_size", "6"}});
      CHECK(db.set_entrants(ev, p));
      race_in(db, db.add_heat(ev, "qualifying", p, rbplan), p);
      CHECK(db.generate_bracket(ev, "double", 0, false, rbplan, err) == 14);  // 8: 7 upper + 6 lower + grand final
      std::vector<int64_t> b = main_heats(db, ev);
      Heat first;
      db.heat(b[0], first);
      CHECK(first.pilots.size() == 1 && first.pilots[0].pilot_id == p[0]);  // seed 1 v seed 8: a bye
      auto better = [&](const Heat &x) {
        std::vector<int64_t> o;
        for (auto &hp : x.pilots) o.push_back(hp.pilot_id);
        std::sort(o.begin(), o.end());  // lower pilot id = better seed
        return o;
      };
      for (int pass = 0; pass < 3; pass++)
        for (int64_t h : b) {
          Heat x;
          db.heat(h, x);
          if (x.pilots.size() == 2 && !db.latest_race(h)) race_in(db, h, better(x)), db.resolve(ev, rbplan);
        }
      bool complete = false;
      const auto pl = db.bracket_places(ev, complete);
      CHECK(complete && pl.size() == 6);
      for (size_t i = 0; i < pl.size() && i < 6; i++) CHECK(pl[i].first == p[i] && pl[i].second == static_cast<int>(i) + 1);
      // reopen the grand final: strike the winner's laps after the holeshot -> D2 wins it instead
      const int64_t gf = b.back(), race_id = db.latest_race(gf);
      Format f;
      std::string started;
      std::vector<Run> rs;
      CHECK(race_id && db.load_race(race_id, f, started, rs) && rs.size() == 2);
      for (Run &r : rs)
        if (r.pilot_id == p[0])
          for (size_t i = 1; i < r.passes.size(); i++) r.passes[i].removed = true;
      Heat gfh;
      db.heat(gf, gfh);
      CHECK(db.update_race(race_id, &gfh, rs, score(f, rs)));
      const auto pl2 = db.bracket_places(ev, complete);
      CHECK(pl2.size() >= 2 && pl2[0].first == p[1] && pl2[1].first == p[0]);
      CHECK(db.latest_race(gf) == race_id);  // the same race, edited (not a new one)
      // event DQ: D2 out of the event's final order
      CHECK(db.set_dq(ev, p[1], true));
      const auto rk = db.ranking(ev);
      CHECK(rk.size() == 5 && std::none_of(rk.begin(), rk.end(), [&](auto &x) { return x.first == p[1]; }));
      CHECK(db.set_entrants(ev, p) && db.dq_of(ev).count(p[1]));  // the DQ survives editing the entrants
      if (fails) std::printf("duel event: %s\n", db.event_json(ev).c_str());
    }
    for (const char *x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
  }
  {  // round robin: 6 pilots, heats of 3; reshuffled rounds; points for each heat finish
    const std::string path = std::string(std::getenv("TEMP") ? std::getenv("TEMP") : ".") + "\\league_rr_test.db";
    for (const char *x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
    {
      Store db;
      std::string err;
      CHECK(db.open(path, err));
      std::vector<int64_t> p;
      for (int k = 1; k <= 6; k++) p.push_back(db.add_pilot({{"name", "R" + std::to_string(k)}}));
      const int64_t ev = db.add_event({{"name", "RR"}, {"format", "round_robin"}, {"heat_size", "3"}, {"rr_points", "3, 2, 1"}});
      CHECK(db.set_entrants(ev, p));
      std::map<std::pair<int64_t, int64_t>, int> met;
      int repeats = 0;
      for (int round = 1; round <= 3; round++) {
        CHECK(db.generate_round(ev, "round", rbplan) == 2);
        const std::string ej = db.event_json(ev);
        std::vector<int64_t> hs;
        for (size_t at = ej.find("\"kind\":\"round\",\"round\":" + std::to_string(round)); at != std::string::npos;
             at = ej.find("\"kind\":\"round\",\"round\":" + std::to_string(round), at + 1))
          hs.push_back(std::atoll(ej.c_str() + ej.rfind("\"heat\":{\"id\":", at) + 13));
        CHECK(hs.size() == 2);
        for (int64_t h : hs) {
          Heat x;
          db.heat(h, x);
          CHECK(x.pilots.size() == 3 && x.format.mode == Mode::laps);
          std::vector<int64_t> ids;
          for (auto &hp : x.pilots) ids.push_back(hp.pilot_id);
          for (size_t a = 0; a < ids.size(); a++)
            for (size_t c = a + 1; c < ids.size(); c++) {
              const auto key = std::make_pair(std::min(ids[a], ids[c]), std::max(ids[a], ids[c]));
              if (round == 2 && met[key]) repeats++;
              met[key]++;
            }
          std::sort(ids.begin(), ids.end());
          race_in(db, h, ids);  // lower id wins
        }
      }
      CHECK(repeats == 2);  // 6 in heats of 3: two repeated pairs is the least possible in round 2
      const auto rr = db.round_robin(ev);
      CHECK(rr.size() == 6 && rr[0].pilot_id == p[0] && rr[0].points == 9 && rr[0].units == 3);  // R1 won all 3 heats
      const auto rk = db.ranking(ev);
      CHECK(rk.size() == 6 && rk[0].first == p[0]);
      db.set_dq(ev, p[0], true);
      CHECK(db.round_robin(ev).size() == 5 && db.ranking(ev)[0].first != p[0]);
      if (fails) std::printf("rr event: %s\n", db.event_json(ev).c_str());
    }
    for (const char *x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
  }
  {  // qualifying rounds after the first mix the pilots: 4 pilots in heats of 2 meet someone new each round
    const std::string path = std::string(std::getenv("TEMP") ? std::getenv("TEMP") : ".") + "\\league_mix_test.db";
    for (const char *x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
    Store db;
    std::string err;
    CHECK(db.open(path, err));
    std::vector<int64_t> p;
    for (int k = 1; k <= 4; k++) p.push_back(db.add_pilot({{"name", "Q" + std::to_string(k)}}));
    const int64_t ev = db.add_event({{"name", "Mix"}, {"heat_size", "2"}});
    CHECK(db.set_entrants(ev, p));
    std::vector<Channel> all = {{"R1", 5658}, {"R8", 5917}};
    auto plan = [&](const std::vector<std::string> &bands, const std::vector<std::string> &pref) { return plan_channels(bands, "R", all, pref); };
    std::set<std::pair<int64_t, int64_t>> seen;
    size_t from = 0;
    for (int r = 1; r <= 3; r++) {
      CHECK(db.generate_round(ev, "qualifying", plan) == 2);
      const std::string ej = db.event_json(ev);
      std::vector<int64_t> ids;
      for (size_t at = ej.find("\"kind\":\"qualifying\""); at != std::string::npos; at = ej.find("\"kind\":\"qualifying\"", at + 1))
        ids.push_back(std::atoll(ej.c_str() + ej.rfind("\"heat\":{\"id\":", at) + 13));
      CHECK(ids.size() == static_cast<size_t>(2 * r));
      for (size_t i = from; i < ids.size(); i++) {
        Heat h;
        CHECK(db.heat(ids[i], h) && h.pilots.size() == 2);
        if (h.pilots.size() != 2) continue;
        const auto pr = std::minmax(h.pilots[0].pilot_id, h.pilots[1].pilot_id);
        CHECK(seen.insert({pr.first, pr.second}).second);  // a pairing never repeats in 3 rounds
      }
      from = ids.size();
    }
    // race the qualifying (pilot order = speed), then the bracket: heats of 2 means head-to-head duels, not one
    // 4-pilot final
    for (size_t i = 0; i < from; i++) {
      const std::string ej = db.event_json(ev);
      size_t at = ej.find("\"kind\":\"qualifying\"");
      for (size_t k = 0; k < i; k++) at = ej.find("\"kind\":\"qualifying\"", at + 1);
      Heat x;
      db.heat(std::atoll(ej.c_str() + ej.rfind("\"heat\":{\"id\":", at) + 13), x);
      std::vector<Run> rs;
      for (const auto &hp : x.pilots) {
        Run r = run(hp.slot, {});
        r.pilot_id = hp.pilot_id;
        r.name = hp.name;
        const double lap = 10 + static_cast<double>(std::find(p.begin(), p.end(), hp.pilot_id) - p.begin());
        for (int j = 0; j <= 4; j++) {
          Pass q;
          q.t = 1 + j * lap;
          r.passes.push_back(q);
        }
        rs.push_back(r);
      }
      db.save_race(&x, x.format, "", rs, score(x.format, rs));
    }
    err.clear();
    const int made = db.generate_bracket(ev, "double", 0, false, plan, err);
    CHECK(made == 6);  // 4 pilots, double elimination duels: 2 + upper final + lower 2 + grand final
    const std::string ej = db.event_json(ev);
    CHECK(ej.find("\"bracket_type\":\"duel_double\"") != std::string::npos);
    for (size_t at = ej.find("\"kind\":\"main\""); at != std::string::npos; at = ej.find("\"kind\":\"main\"", at + 1)) {
      Heat x;
      CHECK(db.heat(std::atoll(ej.c_str() + ej.rfind("\"heat\":{\"id\":", at) + 13), x) && x.pilots.size() <= 2);
    }
  }
  {  // king of the hill: a new fastest lap takes the crown; time as king counts to the horn
    Format f;
    f.mode = Mode::koth;
    f.time_s = 60;
    std::vector<Run> rs = {run(1, {0, 20, 38}), run(2, {0, 19, 39, 70})};  // B 19 at 19 s; A 18 at 38 s; B's 70 s pass is after the horn
    auto o = score(f, rs);
    CHECK(std::fabs(o[0].crown_s - 22) < 1e-9 && std::fabs(o[1].crown_s - 19) < 1e-9);
    CHECK(o[0].position == 1 && o[0].king && !o[1].king && o[1].laps == 2);
    o = score(f, rs, 30);  // 30 s in: B is king, 11 s so far
    CHECK(o[1].king && std::fabs(o[1].crown_s - 11) < 1e-9 && o[0].crown_s == 0 && o[1].position == 1);
    CHECK(!over(f, rs, o, 59) && over(f, rs, o, 60));
  }
  {  // target time: the closest average to each pilot's own target wins
    Format f;
    f.mode = Mode::target;
    f.laps = 3;
    std::vector<Run> rs = {run(1, {0, 21, 40, 60}), run(2, {0, 15, 30, 46}), run(3, {0, 20, 40, 60})};
    rs[0].target_s = 20, rs[1].target_s = 15;  // Chris called no target: last
    const auto o = score(f, rs);
    CHECK(std::fabs(o[0].score_s - 2.0 / 3) < 1e-9 && std::fabs(o[1].score_s - 1.0 / 3) < 1e-9);
    CHECK(o[1].position == 1 && o[0].position == 2 && o[2].position == 3);
    CHECK(over(f, rs, o, 61));
  }
  {  // consistency: the smallest spread between best and worst lap
    Format f;
    f.mode = Mode::consistency;
    f.laps = 3;
    std::vector<Run> rs = {run(1, {0, 20, 40.5, 61.5}), run(2, {0, 18, 40, 59}), run(3, {0, 20, 40})};
    const auto o = score(f, rs);
    CHECK(std::fabs(o[0].score_s - 1) < 1e-9 && std::fabs(o[1].score_s - 4) < 1e-9);
    CHECK(o[0].position == 1 && o[1].position == 2 && o[2].position == 3);  // Chris did not finish: after those who did
  }
  {  // relay: each leg starts when the teammate before finishes; passes before the handover do not count
    Format f;
    f.mode = Mode::relay;
    f.laps = 2;
    std::vector<Run> rs = {run(1, {1, 21, 41}), run(2, {10, 45, 65, 85}), run(3, {1, 20, 40}), run(4, {42, 60, 78})};
    rs[0].team = rs[1].team = 1, rs[2].team = rs[3].team = 2;
    auto o = score(f, rs);
    CHECK(o[1].from_s == 41 && !o[1].counted[0] && o[1].holeshot_s == 45 && o[1].finish_s == 85);
    CHECK(o[3].from_s == 40 && o[3].finish_s == 78);
    CHECK(o[2].position == 1 && o[3].position == 1 && o[0].position == 2 && o[1].position == 2);
    CHECK(o[3].team_done && o[3].team_s == 78 && o[0].team_s == 85 && o[0].leg == 2);
    CHECK(over(f, rs, o, 86));
    rs[1].passes.pop_back();  // B not home yet: team A still flying, B on its leg
    o = score(f, rs);
    CHECK(!o[1].team_done && o[1].leg == 1 && o[0].position == 2 && !over(f, rs, o, 100));
    std::vector<Run> early = {run(1, {1, 21}), run(2, {5, 30})};  // A not done yet: B waits, nothing of B's counts
    early[0].team = early[1].team = 1;
    o = score(f, early);
    CHECK(o[1].leg == 0 && o[1].laps == 0 && o[1].from_s < 0);
  }
  {  // relay, 2 rounds of 1 lap: A, B, A, B; the time between a pilot's legs is not a lap; a stray pass while waiting does not count
    Format f;
    f.mode = Mode::relay;
    f.laps = 1;
    f.rounds = 2;
    std::vector<Run> rs = {run(1, {0, 10, 15, 25, 33}), run(2, {12, 20, 35, 44})};
    rs[0].team = rs[1].team = 1;
    auto o = score(f, rs);
    CHECK(o[0].laps == 2 && std::fabs(o[0].lap_times[0] - 10) < 1e-9 && std::fabs(o[0].lap_times[1] - 8) < 1e-9 && !o[0].counted[2]);
    CHECK(o[0].legs_done == 2 && o[0].finished && o[0].finish_s == 33 && o[0].from_s == 20);
    CHECK(o[1].laps == 2 && o[1].finished && o[1].finish_s == 44 && o[1].from_s == 33);
    CHECK(o[0].team_done && o[0].team_s == 44 && over(f, rs, o, 45));
    rs[1].passes.resize(2);  // Bea has done her first leg only, Alex is out on his second (took off at 25): Bea waits
    rs[0].passes.resize(4);
    o = score(f, rs);
    CHECK(o[0].leg == 1 && o[0].from_s == 20 && !o[0].finished && o[0].legs_done == 1 && o[0].laps == 1);
    CHECK(o[1].leg == 0 && o[1].from_s < 0 && o[1].legs_done == 1 && !o[1].team_done);
  }
  {  // team pursuit: a team's time is its second pilot home; teammates share the place
    Format f;
    f.mode = Mode::pursuit;
    f.laps = 2;
    std::vector<Run> rs = {run(1, {0, 20, 40}), run(2, {0, 21, 42}), run(3, {0, 25}), run(4, {0, 19, 39}), run(5, {0, 22, 45})};
    rs[0].team = rs[1].team = rs[2].team = 1, rs[3].team = rs[4].team = 2;
    const auto o = score(f, rs);
    CHECK(o[0].team_s == 42 && o[3].team_s == 45 && o[0].team_done && o[3].team_done);
    CHECK(o[0].position == 1 && o[1].position == 1 && o[2].position == 1 && o[3].position == 2 && o[4].position == 2);
    CHECK(over(f, rs, o, 46));  // both teams home: the race is over though the third pilot of team A is not
  }
  {  // streak: the longest run of laps under the limit, decided at the horn
    Format f;
    f.mode = Mode::streak;
    f.time_s = 100;
    f.limit_s = 10;
    // A: 9 9 12 9 9 9 -> best 3; B: 9 9 9 9 then 11 -> best 4, now 0; B's pass at 110 is after the horn
    std::vector<Run> rs = {run(1, {0, 9, 18, 30, 39, 48, 57}), run(2, {0, 9, 18, 27, 36, 47, 110})};
    const auto o = score(f, rs);
    CHECK(o[0].streak == 3 && o[0].streak_now == 3 && o[1].streak == 4 && o[1].streak_now == 0);
    CHECK(o[1].position == 1 && o[1].laps == 5 && !over(f, rs, o, 99) && over(f, rs, o, 100));
  }
  {  // elimination by laps (was miss and out): grace laps first, then one out every N laps
    Format f;
    f.mode = Mode::elimination;
    f.every_s = 0;
    f.laps = 1;
    f.grace = 1;  // lap 1 free: lap 2's last (C, 22) is out, then lap 3's (B, 31)
    std::vector<Run> rs = {run(1, {0, 10, 20, 30}), run(2, {0, 11, 21, 31}), run(3, {0, 12, 22, 25})};
    auto o = score(f, rs);
    CHECK(o[2].out_lap == 2 && o[1].out_lap == 3 && o[0].out_lap == 0 && o[0].position == 1 && over(f, rs, o, 32));
    CHECK(grace_t0(f, rs, o) == 10);  // A flew lap 1 first
    f.grace = 0, f.laps = 2;  // one out every 2 laps: lap 2's last (C, 22) is out; lap 4 not flown yet: B still in
    o = score(f, rs);
    CHECK(o[2].out_lap == 2 && o[1].out_lap == 0 && !over(f, rs, o, 32) && grace_t0(f, rs, o) == 0);
    f.grace = 3;  // C flew lap 3 first (25): t0 = 25; with 3 grace and every 2, the first out is lap 5
    o = score(f, rs);
    CHECK(grace_t0(f, rs, o) == 25 && o[1].out_lap == 0 && o[2].out_lap == 0);
    std::vector<Run> none = {run(1, {0, 10}), run(2, {0, 11})};
    CHECK(grace_t0(f, none, score(f, none)) == -1);
    CHECK(mode_from("missout") == Mode::elimination);  // a race saved as miss and out (before 0.9.3.11) reads back as this
  }
  {  // miss and out: the last to complete each lap is out (or the one who has not when all the others have)
    Format f;
    f.mode = Mode::elimination;
    f.every_s = 0;
    f.laps = 1;
    std::vector<Run> rs = {run(1, {0, 10, 20, 30}), run(2, {0, 11, 21, 29}), run(3, {0, 12})};
    auto o = score(f, rs);  // lap 1: C last (12) -> out; lap 2: B last (21) -> out; A wins
    CHECK(o[2].out_lap == 1 && o[1].out_lap == 2 && o[0].out_lap == 0);
    CHECK(o[0].position == 1 && o[1].position == 2 && o[2].position == 3 && over(f, rs, o, 31));
    std::vector<Run> two = {run(1, {0, 10}), run(2, {0})};  // B has not completed lap 1 when A has: B is out
    o = score(f, two);
    CHECK(o[1].out_lap == 1 && o[0].position == 1 && over(f, two, o, 11));
    std::vector<Run> three = {run(1, {0, 10}), run(2, {0}), run(3, {0})};  // two still on lap 1: nobody out yet
    o = score(f, three);
    CHECK(o[1].out_lap == 0 && o[2].out_lap == 0 && !over(f, three, o, 11));
  }
  {  // mirror: lap for lap against the leader; the leader is not ranked with the others
    Format f;
    f.mode = Mode::mirror;
    f.laps = 2;
    std::vector<Run> rs = {run(1, {0, 20, 42}), run(2, {0, 21, 44}), run(3, {0, 20.5, 42.5})};
    rs[0].team = -1;
    const auto o = score(f, rs);  // leader 20, 22; B 21, 23 -> off 1; C 20.5, 22 -> off 0.25
    CHECK(o[0].leader && std::fabs(o[1].score_s - 1) < 1e-9 && std::fabs(o[2].score_s - 0.25) < 1e-9 && o[2].compared == 2);
    CHECK(o[2].position == 1 && o[1].position == 2 && o[0].position == 3 && over(f, rs, o, 45));
  }
  {  // pit stop: the long lap is the stop; over the limit costs the excess; no stop: behind those who stopped
    Format f;
    f.mode = Mode::pitstop;
    f.laps = 3;
    f.limit_s = 10;
    // A: 10, 25 (stop 15 -> 5 over), 10 -> home 45 + 5 = 50; B: 10, 10, 18 (stop 8) -> home 38; C: 10 10 10, no stop -> 30
    std::vector<Run> rs = {run(1, {0, 10, 35, 45}), run(2, {0, 10, 20, 38}), run(3, {0, 10, 20, 30})};
    const auto o = score(f, rs);
    CHECK(o[0].pit_lap == 2 && std::fabs(o[0].stop_s - 15) < 1e-9 && std::fabs(o[0].stop_pen_s - 5) < 1e-9);
    CHECK(o[1].pit_lap == 3 && std::fabs(o[1].stop_s - 8) < 1e-9 && o[1].stop_pen_s == 0 && o[2].pit_lap == 0);
    CHECK(o[1].position == 1 && o[0].position == 2 && o[2].position == 3);
  }
  {  // pit stop with the video watched: the stop is the video gone (battery out) soon after a gate pass
    Format f;
    f.mode = Mode::pitstop;
    f.laps = 3;
    f.limit_s = 10;
    // A: off 12-24 (2 s after the lap 1 pass at 10; 12 s -> 2 over); B: off 25-27 (too short: a flicker) and
    // 60-70 after a pass at 20? no: 40 s after it -> a crash, not a stop; C: off 33-41 after the lap 3 pass (30):
    // after the last lap, not a stop
    std::vector<Run> rs = {run(1, {0, 10, 35, 45}), run(2, {0, 10, 20, 75}), run(3, {0, 10, 20, 30})};
    for (auto &r : rs) r.watched = true;
    rs[0].off = {{12, 24}};
    rs[1].off = {{25, 27}, {60, 70}};
    rs[2].off = {{33, 41}};
    const auto o = score(f, rs);
    CHECK(o[0].pit_lap == 2 && std::fabs(o[0].stop_s - 12) < 1e-9 && std::fabs(o[0].stop_pen_s - 2) < 1e-9);
    CHECK(o[1].pit_lap == 0 && o[2].pit_lap == 0 && o[0].position == 1);  // B's long lap is no stop when watched
    Run back;
    off_parse(back, off_text(rs[1]));
    CHECK(back.watched && back.off.size() == 2 && back.off[1].first == 60 && back.off[1].second == 70);
    off_parse(back, "");
    CHECK(!back.watched && back.off.empty() && off_text(back).empty());
  }
  {  // beat the clock: lap k under limit - (k-1) * step; too slow, or not back in time, is out
    Format f;
    f.mode = Mode::clock;
    f.limit_s = 10;
    f.step_s = 1;
    // limits 10, 9, 8: A 9.5, 8.5, 7.5 -> in; B 9.5, 9.5 -> out on lap 2; C took off at 0, no lap by 11 s -> out on lap 1
    std::vector<Run> rs = {run(1, {0, 9.5, 18, 25.5}), run(2, {0, 9.5, 19}), run(3, {0})};
    auto o = score(f, rs, 26);
    CHECK(o[0].out_lap == 0 && o[1].out_lap == 2 && o[2].out_lap == 1 && std::fabs(o[0].limit_next - 7) < 1e-9);
    CHECK(o[0].position == 1 && o[1].position == 2 && o[2].position == 3 && over(f, rs, o, 26));
    o = score(f, rs, 5);  // 5 s in: C still has time for lap 1
    CHECK(o[2].out_lap == 0 && o[1].out_lap == 2);
  }
  {  // the full backup's zip: written, listed, read back; a damaged one refused
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(std::getenv("TEMP") ? std::getenv("TEMP") : ".") / "league_test_zip";
    fs::create_directories(dir);
    const fs::path src = dir / "big.bin", zp = dir / "t.zip", outp = dir / "out.bin";
    std::string big(3 << 20, '\0');
    for (size_t i = 0; i < big.size(); i++) big[i] = static_cast<char>((i * 2654435761u) >> 13);
    { std::ofstream(src, std::ios::binary) << big; }
    std::string err;
    {
      arx::zip::Writer w;
      CHECK(w.open(zp, err));
      CHECK(w.add_data("playleague-backup.json", "{\"product\":\"Play League\"}", err));
      CHECK(w.add_data("overlays/a b.json", "", err));  // empty, with a space
      CHECK(w.add_file("dvr/2026-11-29/pilot 1.mp4", src, err));
      CHECK(!w.add_data("../evil", "x", err));  // names that leave the folder are refused
      CHECK(w.finish(err));
    }
    std::vector<arx::zip::Entry> es;
    CHECK(arx::zip::list(zp, es, err) && es.size() == 3);
    if (es.size() == 3) {
      std::string m;
      CHECK(arx::zip::read(zp, es[0], m, err) && m == "{\"product\":\"Play League\"}");
      CHECK(es[1].name == "overlays/a b.json" && es[1].size == 0 && arx::zip::read(zp, es[1], m, err) && m.empty());
      CHECK(es[2].name == "dvr/2026-11-29/pilot 1.mp4" && es[2].size == big.size());
      CHECK(arx::zip::extract(zp, es[2], outp, err));
      std::ifstream in(outp, std::ios::binary);
      std::string back((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      CHECK(back == big);
      in.close();
      // flip one byte of the video: its checksum fails
      {
        std::fstream f(zp, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(static_cast<std::streamoff>(es[2].header + 30 + es[2].name.size() + 1000));
        f.put('\x5a' ^ big[1000]);
      }
      CHECK(!arx::zip::extract(zp, es[2], outp, err) && err.find("checksum") != std::string::npos);
    }
    { std::ofstream(dir / "not.zip", std::ios::binary) << "hello"; }
    CHECK(!arx::zip::list(dir / "not.zip", es, err));
    CHECK(arx::zip::crc32(0, "123456789", 9) == 0xCBF43926u);  // the standard check value
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  std::printf(fails ? "%d check(s) failed\n" : "all checks passed\n", fails);
  return fails ? 1 : 0;
}
