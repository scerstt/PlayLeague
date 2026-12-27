// AnalogRX voice: race prompts and the start tone on the race PC, through Windows' own speech (SAPI).
// Runs on its own thread with a queue, so callers never wait. In the engine rather than the web UI so the
// prompts play on this PC whichever device (the app window, a tablet) is driving the race, and so the start
// tone lands exactly when the engine starts the race clock.
#pragma once
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arx {

class Voice {
public:
  struct Info {
    std::string id, name;  // SAPI token id (what Settings keeps), its display name
  };
  Voice();
  ~Voice();
  // queued; dropped while disabled unless forced, and dropped when the same words were said (or queued) in the
  // last few seconds (a forced one always plays)
  void say(const std::string &text, bool force = false);
  void tone(int hz, int ms);               // queued after any speech before it
  void tone_now(int hz, int ms);           // jumps the queue and cuts speech short (the start tone)
  void clear();                            // drop everything queued (e.g. the race was aborted)
  // volume 0..100, rate -5..5, pitch -10..10; `voice_id` "" = Windows' default voice
  void set(bool enabled, int volume, int rate, int pitch = 0, const std::string &voice_id = {});
  // the voices installed on this PC (the classic SAPI ones and Windows' newer OneCore ones); empty until the
  // voice thread has started
  std::vector<Info> voices();

private:
  struct Item {
    std::string text;
    int hz = 0, ms = 0;
  };
  void run();
  std::mutex _m;
  std::condition_variable _cv;
  std::deque<Item> _q;
  std::deque<std::pair<std::string, double>> _recent;  // words said lately (steady s), for the repeat guard
  std::vector<Info> _voices;
  bool _stop = false, _enabled = true, _purge = false;
  int _volume = 100, _rate = 0, _pitch = 0;
  std::string _voice_id;
  bool _dirty = true, _voice_dirty = true;
  std::thread _t;
};

}  // namespace arx
