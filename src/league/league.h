// Play League's racing layer: the pilot list, events, heats and confirmed race results (one SQLite file next
// to the exe), how a race is scored from its gate passes, and channel planning for a heat.
//
//   Pilot   a person, kept across events: name, callsign, club, the bands their video transmitter can do
//   Event   a race day: entrants, heat size, the qualifying and mains formats
//   Heat    up to `heat_size` pilots flying together, each on a channel; loading it puts them in slots 1..N
//   Race    one run of a heat: its passes (from the gate or entered by hand), marshalling, the result
//
// Scoring follows MultiGP by default: qualifying is ranked by the fastest 3 consecutive laps in a time window,
// mains are first to N laps. Brackets advance by finishing position; league points are worked out separately.
#pragma once
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;

namespace arx::league {

// ---------------------------------------------------------------- race formats and scoring
enum class Mode {
  practice,  // open flying: lap times only, no finish
  laps,      // first to `laps` laps
  timed,     // most laps in `time_s` (the lap in progress at the horn counts)
  best3,     // fastest 3 consecutive laps within `time_s` (MultiGP qualifying)
  unlimited,   // casual open flying: no start, no finish; pilots come and go; a gap over `max_lap_s` is a break, not a lap
  // elimination, down to a winner. By time (every_s > 0): every `every_s` the pilot with the fewest laps in that
  // round is out. By laps (every_s == 0, what was "miss and out"): every `laps` laps, the last pilot to complete
  // that lap is out. Either way nobody goes out until the first pilot has flown `grace` laps (grace_t0).
  elimination,
  // fun modes (Race page): whoever is in the slots
  koth,         // king of the hill: whoever holds the fastest lap is king; the most time as king in `time_s` wins
  target,       // target time: each pilot calls a lap time (Run::target_s), flies `laps` laps; the closest average wins
  consistency,  // `laps` laps; the smallest spread between the pilot's best and worst lap wins
  relay,        // teams (Run::team): each pilot flies `laps` laps, then the next teammate (slot order); first team home wins
  pursuit,      // teams fly together, `laps` laps each; a team's time is when its second pilot finishes
  streak,       // most laps in a row under `limit_s` within `time_s`; one slower lap ends the run
  mirror,       // one leader (Run::team == -1); the others match the leader's lap times, lap for lap, over `laps` laps
  pitstop,      // first to `laps` laps with one stop (the one long lap); a stop longer than `limit_s` costs the excess
  clock,        // beat the clock: lap k must be under `limit_s` - (k-1) * `step_s`; slower (or not back in time) is out
};
Mode mode_from(const std::string &s);
const char *mode_name(Mode m);
inline bool team_mode(Mode m) { return m == Mode::relay || m == Mode::pursuit; }
std::string team_name(int team);  // 1 -> "Team A"

struct Format {
  Mode mode = Mode::practice;
  int laps = 3;
  double time_s = 120;
  double max_lap_s = 0;  // unlimited: longer than this between passes = landed and took off again (0 = no limit)
  double every_s = 0;    // elimination: the length of each round (0: out by laps, one every `laps` laps)
  int grace = 0;         // elimination: laps nobody goes out in (0..3), counted by the first pilot to fly them
  double cap_s = 0;      // laps: a time limit (0 = none). At it the race stops: unfinished pilots are placed by laps done
  int rounds = 1;        // relay: how many times the legs go round the team (each pilot flies `laps` laps that many times)
  double limit_s = 0;    // streak: the lap time to beat; pit stop: the longest stop without a penalty; beat the clock: lap 1's limit
  double step_s = 1;     // beat the clock: how much the limit shrinks every lap
};
constexpr double kPitMinS = 5;  // pit stop (video not watched): a lap this much over the pilot's usual lap is the stop

struct Pass {
  double t = 0;          // seconds since the start tone
  bool manual = false;   // entered by the director (a lap button, or added in review)
  bool removed = false;  // struck out in review (a double count, a pass by another quad)
  bool early = false;    // the gate saw it inside the minimum lap time: logged, struck out unless the marshal uses it
};

struct Run {
  int slot = 0;
  int64_t pilot_id = 0;  // 0: a pilot typed into a slot, not from the pilot list
  std::string name, channel;
  std::vector<Pass> passes;   // in time order; the first is the holeshot (the start gate)
  std::string status = "ok";  // ok | dnf | dq
  double penalty_s = 0;       // added to the pilot's time
  int out_round = 0;          // elimination: the round they were eliminated in (0 = still in)
  int team = 0;               // relay, pursuit: 1.. (0 = a team of their own); mirror: -1 = the leader
  double target_s = 0;        // target time: the lap time the pilot called (0 = none)
  // pit stop: the pilot's video was watched (an adapter received it), and when it was gone (s since the start):
  // a battery out is the transmitter off, so its picture goes. Not watched: the stop is found from the lap times.
  bool watched = false;
  std::vector<std::pair<double, double>> off;
};
// pit stop: the video gone at least this long, starting at most kPitNearGateS after a gate pass (the pit box is by
// the gate), is the stop. A crash keeps the transmitter on (and is seldom by the gate).
constexpr double kPitOffMinS = 3, kPitNearGateS = 20;
std::string off_text(const Run &r);           // "" not watched; "w" watched; "w;12.3-18.9;..." with the gaps
void off_parse(Run &r, const std::string &s);

struct Outcome {
  int position = 0;  // 1 = winner
  int laps = 0;
  double holeshot_s = 0, total_s = 0, best_s = 0, best3_s = 0, last_s = 0;
  bool finished = false;  // completed the race by its format (laps done, or the lap after the horn)
  double finish_s = 0;
  std::vector<double> lap_times;
  std::vector<double> lap_at;  // when each lap ended (s since the start), aligned with lap_times
  int round_laps = 0;          // elimination: laps in the current round (an eliminated pilot: their last round)
  std::vector<bool> counted;  // per pass of the run: did it count (not removed, not after the finish)
  double crown_s = 0;          // king of the hill: time spent as king
  bool king = false;           // king of the hill: holds the crown now
  double score_s = 0;          // target time: average distance from the target; consistency: best-to-worst spread
  // relay, pursuit: the pilot's team (its position is the pilot's position, shared by teammates)
  double team_s = 0;           // the team's time once it is home (relay: last leg in; pursuit: second pilot in)
  int team_laps = 0;           // laps flown by the team so far
  bool team_done = false;
  int leg = 0;                 // relay: 0 waiting for the handover, 1 flying their leg, 2 done
  double from_s = 0;           // relay: when their leg flying now (or their last) started; -1 = waiting for a handover
  int legs_done = 0;           // relay: legs flown (of Format::rounds)
  int streak = 0, streak_now = 0;  // streak: the longest run of laps under the limit, and the run going now
  int out_lap = 0;             // elimination by laps, beat the clock: the lap they went out on (0 = still in)
  double limit_next = 0;       // beat the clock: the limit for the lap flying now
  int compared = 0;            // mirror: laps compared with the leader's (score_s: the average difference)
  bool leader = false;         // mirror: the leader
  int pit_lap = 0;             // pit stop: the lap with the stop (0 = no stop yet)
  double stop_s = 0, stop_pen_s = 0;  // pit stop: how long the stop took (that lap minus the usual lap), over the limit
};

// Each run's outcome, positions included (DNF, then DQ, last). `now_s`: how far the race has run (king of the
// hill counts the king's time up to it; the default: to the end).
std::vector<Outcome> score(const Format &f, const std::vector<Run> &runs, double now_s = 1e18);
// The race is over by its format at `t` s after the start: every pilot still racing has finished, or (timed
// formats) the grace time after the horn is up. Practice never ends by itself.
bool over(const Format &f, const std::vector<Run> &runs, const std::vector<Outcome> &out, double t);
constexpr double kGraceS = 60;  // timed formats: the most a pilot gets to finish the lap in progress
// Elimination: when the grace laps ended, i.e. when the first pilot completed lap `grace` (s since the start);
// 0 with no grace laps, -1 while nobody has flown them yet. Rounds (by time) are counted from it.
double grace_t0(const Format &f, const std::vector<Run> &runs, const std::vector<Outcome> &out);
inline bool elim_by_laps(const Format &f) { return f.mode == Mode::elimination && f.every_s <= 0; }

// ---------------------------------------------------------------- channels
struct Channel {
  std::string name;  // "R1"
  double mhz = 0;
};
// Channels for a heat of `pilot_bands.size()` pilots, well spaced, from the bands enabled in Settings, and each
// within the bands that pilot's transmitter can do ("" = any). Raceband uses the usual sets (R1 R3 R6 R8 ...).
// `preferred`: each pilot's own channel ("" = none), kept unless it clashes; only the others are planned.
std::vector<std::string> plan_channels(const std::vector<std::string> &pilot_bands, const std::string &enabled_bands,
                                       const std::vector<Channel> &all, const std::vector<std::string> &preferred = {});

// Timing only, everyone on ONE adapter: channels that all fit in its view (at most "span_mhz" from the lowest to the
// highest), as far apart as that allows: F1 + F4, F1 + R4 + F4, F1..F4. Channels the pilots already have stay if they
// fit as they are (15 MHz apart or more). For 1..4 pilots; empty: no such set (more pilots, or transmitters that can't).
std::vector<std::string> plan_one_adapter(const std::vector<std::string> &pilot_bands, const std::vector<Channel> &all,
                                          const std::vector<std::string> &preferred, double span_mhz);

// ---------------------------------------------------------------- league points
// Points go to pilots for where they finish (an event's final ranking, or each heat: the league's choice),
// plus a bonus for the fastest lap. Brackets themselves advance by position, never by points.
struct PointsRule {
  std::vector<int> table = {10, 8, 6, 4, 3, 2, 1};  // 1st, 2nd, ...; places past the end score 0
  int fastest_bonus = 1;                            // to the fastest lap of each event (or heat)
  std::string basis = "event";                      // event | heat
};
std::vector<int> parse_points(const std::string &s);  // "10, 8, 6" -> {10, 8, 6}
std::string points_text(const std::vector<int> &t);

// One scoring unit (an event or a heat): the pilots in finishing order, and each one's best lap in it.
struct Placing {
  std::vector<int64_t> order;
  std::vector<double> best_s;  // aligned with order; 0 = no lap
};
struct Standing {
  int64_t pilot_id = 0;
  int points = 0, units = 0, wins = 0, podiums = 0, bonuses = 0;
  double best_s = 0;
  std::vector<int> per_unit;  // points from each unit, in the order given (0 when absent)
};
// The league table, best first: points, then wins, podiums, best lap.
std::vector<Standing> tally(const PointsRule &r, const std::vector<Placing> &units);

// ---------------------------------------------------------------- brackets
// Mains: heats of 4, the top 2 go through. Each place in a bracket heat comes from a qualifying seed or from a
// finishing position in an earlier heat; positions that go nowhere are final places in the event.
//   double  MultiGP double elimination: losers of the upper bracket get a second chance below (8 or 16)
//   single  single elimination (8 or 16)
//   final   4 pilots or fewer: the final alone
// The final may be chase the ace: flown again until a pilot has won it twice.
struct BracketSource {
  int heat = 0;  // 0: a qualifying seed (`pos` = the seed); else the template heat number (1-based) ...
  int pos = 0;   // ... and the finishing position taken from it
};
struct BracketHeat {
  int round = 1;
  std::string label;                  // "Upper · Heat 4", "Lower final", "Final"
  std::vector<BracketSource> from;    // one per place in the heat (up to 4)
  std::vector<int> places;            // per finishing position: the event place it means, 0 = goes on
  bool final = false;
};
// "double" | "single" | "final", for `size` pilots (4, 8 or 16). Empty when there is no such template.
std::vector<BracketHeat> bracket_template(const std::string &type, int size);
int bracket_size_for(int pilots);  // the template size that holds them: 4, 8, then 16 (the top 16 race)
// 1v1: duels (heats of 2, the winner goes through), "single" or "double" (with a grand final), any power of two
// from 2 to 32. A duel left with one pilot (a bye) is a walkover.
std::vector<BracketHeat> duel_template(const std::string &type, int size);
int duel_size_for(int pilots);  // the next power of two (2 .. 32)

// ---------------------------------------------------------------- the store
// key -> value pairs from a request body, for the columns a table allows to change
using Fields = std::vector<std::pair<std::string, std::string>>;

struct HeatPilot {
  int slot = 0;
  int64_t pilot_id = 0;
  std::string name, channel;
};
struct Heat {
  int64_t id = 0, event_id = 0;
  std::string kind, event_name, label;  // kind: qualifying | main | practice; label "Qualifying 1 · Heat 2"
  int round = 0, number = 0;
  Format format;
  std::vector<HeatPilot> pilots;
};

class Store {
public:
  ~Store();
  bool open(const std::string &path_utf8, std::string &err);
  bool is_open() const { return _db != nullptr; }
  void close();  // (a restore replaces the file: Settings -> Backup)

  // pilots
  std::string pilots_json();
  int64_t add_pilot(const Fields &f);
  bool update_pilot(int64_t id, const Fields &f);
  bool archive_pilot(int64_t id);  // kept for past results, hidden from the list
  // one pilot's profile: details, totals (races, wins, podiums, best lap, best 3 laps), every confirmed result,
  // and each event entered with the place they finished
  std::string pilot_json(int64_t id);
  // Replay: the latest confirmed races (newest first), and one race with its results and every gate pass
  std::string races_json(int limit);
  int64_t race_heat(int64_t race_id);  // the heat a saved race was (0: a quick race / practice; -1: no such race)
  std::string race_detail_json(int64_t race_id);
  // name, transmitter bands and preferred channel of a pilot; false if there is none
  bool pilot_brief(int64_t id, std::string &name, std::string &bands, std::string &channel);
  std::vector<std::string> usual_channels(const std::vector<int64_t> &pilots);  // each pilot's own channel ("" = none)
  bool set_usual_channel(int64_t pilot, const std::string &channel);  // picked for them on the Slots page
  // quad profiles: each pilot's quads, each with its gate timing (the app's own JSON, applied to whichever slot the
  // pilot flies in), and the one flying now (pilots.quad_id). A new quad becomes the one flying.
  std::string quads_json(int64_t pilot);  // [{id, name, gate, updated, active}]
  bool active_quad(int64_t pilot, int64_t &quad, std::string &name, std::string &gate, double *rh_enter = nullptr, double *rh_exit = nullptr);
  int64_t add_quad(int64_t pilot, const std::string &name, const std::string &gate);  // name "" = "Quad N"
  bool set_active_quad(int64_t pilot, int64_t quad);
  bool rename_quad(int64_t quad, const std::string &name);
  bool remove_quad(int64_t quad);
  bool save_quad_gate(int64_t quad, const std::string &gate);
  bool save_quad_rh(int64_t quad, double enter, double exit);  // its RotorHazard node levels
  // RotorHazard: the node each pilot last flew on (1-based), kept across heats
  std::vector<std::pair<int64_t, int>> rh_nodes();
  bool set_rh_node(int64_t pilot, int node);
  // personal bests over every confirmed race (0 when none): best lap, best 3 consecutive laps
  void personal_best(int64_t id, double &best_s, double &best3_s);

  // a consistent copy of the whole database (SQLite VACUUM INTO): safe while the app runs
  bool backup(const std::string &path_utf8, std::string &err);

  // events
  std::string events_json();
  int64_t add_event(const Fields &f);
  bool update_event(int64_t id, const Fields &f);
  bool remove_event(int64_t id);
  std::string event_json(int64_t id);  // the event, entrants, heats with their latest results, qualifying ranking
  bool set_entrants(int64_t event_id, const std::vector<int64_t> &pilots);

  // heats. `plan` turns the pilots' bands into channels (plan_channels with the current settings)
  // bands: each pilot's transmitter bands; preferred: each pilot's own channel (pilots.channel, "" = none)
  using Planner = std::function<std::vector<std::string>(const std::vector<std::string> &bands, const std::vector<std::string> &preferred)>;
  int generate_round(int64_t event_id, const std::string &kind, const Planner &plan);  // heats made, 0 = none
  int64_t add_heat(int64_t event_id, const std::string &kind, const std::vector<int64_t> &pilots, const Planner &plan);
  // `channels` one per pilot, or empty: planned afresh
  // a pilot's channel changed by hand on a heat: into their other unraced heats of the event (clashes re-planned)
  std::vector<int64_t> carry_channel(int64_t heat_id, int64_t pilot, const std::string &channel, const Planner &plan);
  bool set_heat_pilots(int64_t heat_id, const std::vector<int64_t> &pilots, const std::vector<std::string> &channels,
                       const Planner &plan);
  bool remove_heat(int64_t heat_id);
  bool heat(int64_t heat_id, Heat &out);
  // The heat to fly after `after` (once it is done; 0 while it still has to fly again, e.g. a chase-the-ace
  // final): the first heat not done that has pilots, the same kind (qualifying / main ...) first, in flying order.
  int64_t next_heat(int64_t event_id, int64_t after);

  // brackets: mains made from the qualifying ranking; `size` 0 = what the ranking needs
  int generate_bracket(int64_t event_id, const std::string &type, int size, bool ace, const Planner &plan, std::string &err);
  bool remove_bracket(int64_t event_id, std::string &err);  // refused once a bracket heat has been raced
  // Fill the bracket heats whose places are decided (seeds, confirmed earlier heats), with channels. Heats
  // already raced are left alone. Call after a result is confirmed.
  void resolve(int64_t event_id, const Planner &plan);
  bool resolve_once(int64_t event_id, const Planner &plan);  // one pass; true if anything changed
  // Changing who flies an unraced bracket heat by hand (kept when the bracket fills in again): pilot `replace`
  // (0: an empty place) gives way to `with` (0: nobody). If `with` already sits in an unraced bracket heat, the
  // two swap places.
  bool set_bracket_pilot(int64_t heat_id, int64_t replace, int64_t with, const Planner &plan, std::string &err);
  // back to the automatic pilots in this heat (and the places they were swapped with)
  bool reset_bracket_heat(int64_t heat_id, const Planner &plan, std::string &err);
  // The event places the bracket has decided so far, best first; `complete` once the final is decided.
  std::vector<std::pair<int64_t, int>> bracket_places(int64_t event_id, bool &complete);

  // event-level disqualification: out of the event's bracket (unraced heats), final order and league points
  bool set_dq(int64_t event_id, int64_t pilot_id, bool on);
  std::set<int64_t> dq_of(int64_t event_id);
  // a round-robin event: points for each heat finish (the event's table, default 4 3 2 1), best first
  std::vector<Standing> round_robin(int64_t event_id);
  // reopening a confirmed result: the heat's latest race, read back for review and saved over itself
  int64_t latest_race(int64_t heat_id);
  bool load_race(int64_t race_id, Format &f, std::string &started, std::vector<Run> &runs);
  bool update_race(int64_t race_id, const Heat *heat, const std::vector<Run> &runs, const std::vector<Outcome> &out);

  // leagues: a season of events and its points
  std::string leagues_json();
  int64_t add_league(const Fields &f);
  bool update_league(int64_t id, const Fields &f);
  bool remove_league(int64_t id);       // its events stay, outside any league
  std::string league_json(int64_t id);  // the league, its events, the standings (with points per event)

  // a confirmed race: the result and every pass; returns the race id
  int64_t save_race(const Heat *heat, const Format &f, const std::string &started, const std::vector<Run> &runs,
                    const std::vector<Outcome> &out);

  // an event's final order (pilot, best lap): the bracket's places once its final is decided, then the rest
  // by qualifying; before that the qualifying ranking
  std::vector<std::pair<int64_t, double>> ranking(int64_t event_id);
  std::vector<int64_t> qualifying_order(int64_t event_id);
  std::vector<int64_t> heat_order(int64_t heat_id);  // the latest race's finishing order (chase the ace: by wins)
  void after_race(int64_t heat_id);                  // chase the ace: the final stays open until 2 wins

  std::string last_error() const { return _err; }

private:
  sqlite3 *_db = nullptr;
  std::string _err;
  bool exec(const std::string &sql);
  bool exec_args(const std::string &sql, const std::vector<std::string> &args);
  bool update(const char *table, int64_t id, const Fields &f, const std::vector<std::string> &allowed);
  std::string rows_json(const std::string &sql, const std::vector<std::string> &args = {});
  int64_t insert(const std::string &sql, const std::vector<std::string> &args);
  Format event_format(int64_t event_id, const std::string &kind);
  bool write_results(int64_t race, const std::vector<Run> &runs, const std::vector<Outcome> &out);
  PointsRule league_rule(int64_t league_id);
  // one bracket heat, place by place: who the bracket puts there, who is there now (a hand-set pilot wins)
  struct Place {
    int slot = 0;
    int64_t automatic = 0, now = 0;
    bool hand = false, decided = true;  // decided: the automatic pilot is known (seed / confirmed earlier heat)
  };
  std::vector<Place> places_of(int64_t heat_id, const std::vector<int64_t> &qualifying);
  bool set_hand(int64_t heat_id, int slot, int64_t pilot);  // pilot: >0, -1 nobody, 0 automatic
  std::vector<int64_t> open_bracket_heats(int64_t event_id);  // bracket heats not raced yet
};

}  // namespace arx::league
