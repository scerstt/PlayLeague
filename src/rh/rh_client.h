// A small Socket.IO client for RotorHazard (Engine.IO v4 over a WebSocket), so Play League can host races while
// RotorHazard does the lap timing: it receives RotorHazard's events (pass_record, stage_ready, race_status,
// node_crossing_change, frequency_data, priority_message) and sends commands (stage_race, stop_race,
// discard_laps, set_frequency, load_data). Runs on its own thread and reconnects by itself.
//
//   RotorHazard: github.com/RotorHazard/RotorHazard, server on port 5000 by default. Race control and setting
//   frequencies need its admin login (HTTP Basic on the socket handshake); listening does not.
#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arx {

class RhClient {
public:
  struct Event {
    std::string name;     // "pass_record", ...
    std::string payload;  // its JSON (object or value), as sent
    double rx_s;          // when it arrived (steady clock, s)
  };
  ~RhClient();
  // url: "http://host:port" or "host:port" (port 5000 when left out). Empty user: no login.
  // url "sim" (or "sim:N" nodes, 1..8, default 8): a simulated RotorHazard in this process (loop_sim), for trying
  // RotorHazard timing without one: its nodes, RSSI, crossings by their enter / exit levels, races and laps.
  void start(const std::string &url, const std::string &user, const std::string &pass);
  void stop();
  bool running() const { return _run; }
  // Queue an event for RotorHazard: name and a JSON payload ("" = none).
  void emit(const std::string &name, const std::string &json = {});
  // Everything received since the last call.
  std::vector<Event> take();
  bool connected() const { return _connected; }
  std::string status();  // "connected", "connecting", or why not

private:
  void loop();
  void loop_sim();
  void set_status(const std::string &s);
  int _sim_nodes = 0;  // > 0: simulated (url "sim")
  std::string _host, _auth;
  int _port = 5000;
  std::thread _t;
  std::atomic<bool> _run{false}, _connected{false};
  std::mutex _m;
  std::deque<Event> _in;
  std::deque<std::string> _out;  // Engine.IO packets to send
  std::string _status = "off";
};

}  // namespace arx
