// Voice on Linux (a headless Raspberry Pi): the same queue, repeat guard and settings as Windows / macOS, spoken
// by espeak-ng and played with aplay (ALSA: the Pi's headphone jack, HDMI or a USB speaker, whichever is the
// default output). Tones are short WAV files played with aplay. Speech can be cut (the start tone, Abort): each
// utterance runs as its own process group and is killed as a whole.
#include "voice.h"

#include <signal.h>
#include <sys/wait.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "log.h"
#include "child_process.h"

namespace arx {
namespace {

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A sine tone with soft edges as a WAV file (made once per pitch and length, kept in /tmp)
std::string tone_file(int hz, int ms) {
  const std::string p = "/tmp/play-league-tone-" + std::to_string(hz) + "-" + std::to_string(ms) + ".wav";
  if (std::filesystem::exists(p)) return p;
  constexpr int kRate = 44100;
  const int n = kRate * ms / 1000;
  std::vector<int16_t> pcm(n);
  const int ramp = kRate / 200;  // 5 ms fade in/out: no clicks
  for (int i = 0; i < n; i++) {
    const double env = std::min({1.0, i / static_cast<double>(ramp), (n - i) / static_cast<double>(ramp)});
    pcm[i] = static_cast<int16_t>(12000 * env * std::sin(2 * 3.14159265358979323846 * hz * i / kRate));
  }
  std::ofstream f(p + ".part", std::ios::binary);
  auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char *>(&v), 4); };
  auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char *>(&v), 2); };
  const uint32_t data = static_cast<uint32_t>(n * 2);
  f.write("RIFF", 4), u32(36 + data), f.write("WAVEfmt ", 8), u32(16), u16(1), u16(1), u32(kRate), u32(kRate * 2), u16(2), u16(16);
  f.write("data", 4), u32(data);
  f.write(reinterpret_cast<const char *>(pcm.data()), data);
  f.close();
  std::error_code ec;
  std::filesystem::rename(p + ".part", p, ec);
  return p;
}

// Runs a child (its own group) until it ends or `cut` says stop (then it is killed with its group).
template <class Cut> void run_until(const std::vector<std::string> &args, Cut cut) {
  Child c = spawn(args, false, true);
  if (c.pid <= 0) return;
  for (;;) {
    int st = 0;
    const pid_t r = waitpid(c.pid, &st, WNOHANG);
    if (r == c.pid || r < 0) return;
    if (cut()) {
      kill(-c.pid, SIGTERM);
      reap(c.pid, 500, true);
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

// espeak-ng's English voices: "en-gb" -> "English (Great Britain)", plus a female variant of each ("+f3")
std::vector<Voice::Info> list_voices() {
  std::vector<Voice::Info> out;
  const std::string txt = run_capture({"espeak-ng", "--voices=en"});
  if (txt.empty()) {
    KP_LOGW("voice: espeak-ng not found (sudo apt install espeak-ng): tones only");
    return out;
  }
  std::istringstream in(txt);
  std::string line;
  std::getline(in, line);  // header
  while (std::getline(in, line)) {
    std::istringstream w(line);
    std::string pty, lang, gender, name;
    if (!(w >> pty >> lang >> gender >> name)) continue;
    std::replace(name.begin(), name.end(), '_', ' ');
    out.push_back({lang, name + " (male)"});
    out.push_back({lang + "+f3", name + " (female)"});
  }
  return out;
}

}  // namespace

Voice::Voice() : _t([this] { run(); }) {}

Voice::~Voice() {
  {
    std::lock_guard<std::mutex> l(_m);
    _stop = true;
    _q.clear();
  }
  _cv.notify_all();
  if (_t.joinable()) _t.join();
}

void Voice::say(const std::string &text, bool force) {
  {
    std::lock_guard<std::mutex> l(_m);
    if (!_enabled && !force) return;
    // the repeat guard: the same words within a few seconds are noise (a pilot circling the gate, Back / Next)
    const double now = steady_s();
    while (!_recent.empty() && now - _recent.front().second > 6) _recent.pop_front();
    if (!force && std::any_of(_recent.begin(), _recent.end(), [&](const auto &r) { return r.first == text; })) return;
    _recent.push_back({text, now});
    _q.push_back({text, 0, 0});
  }
  _cv.notify_all();
}

void Voice::tone(int hz, int ms) {
  {
    std::lock_guard<std::mutex> l(_m);
    _q.push_back({{}, hz, ms});
  }
  _cv.notify_all();
}

void Voice::tone_now(int hz, int ms) {
  {
    std::lock_guard<std::mutex> l(_m);
    _q.clear();
    _purge = true;  // cut the sentence being spoken
    _q.push_back({{}, hz, ms});
  }
  _cv.notify_all();
}

void Voice::clear() {
  {
    std::lock_guard<std::mutex> l(_m);
    _q.clear();
    _purge = true;
  }
  _cv.notify_all();
}

void Voice::set(bool enabled, int volume, int rate, int pitch, const std::string &voice_id) {
  std::lock_guard<std::mutex> l(_m);
  _enabled = enabled;
  _volume = std::max(0, std::min(100, volume));
  _rate = std::max(-5, std::min(5, rate));
  _pitch = std::max(-10, std::min(10, pitch));
  _voice_id = voice_id;
  _dirty = true;
  if (!enabled)  // tones (the start signal) stay; speech goes
    for (auto it = _q.begin(); it != _q.end();) it = it->text.empty() ? it + 1 : _q.erase(it);
}

std::vector<Voice::Info> Voice::voices() {
  std::lock_guard<std::mutex> l(_m);
  return _voices;
}

void Voice::run() {
  {
    auto list = list_voices();
    std::lock_guard<std::mutex> l(_m);
    _voices = std::move(list);
  }
  for (;;) {
    Item it;
    std::string voice;
    int wpm = 175, pitch = 50, amp = 100;
    {
      std::unique_lock<std::mutex> l(_m);
      _cv.wait(l, [&] { return _stop || !_q.empty() || _purge; });
      if (_stop) break;
      _purge = false;  // nothing is playing while we wait here
      if (_q.empty()) continue;
      it = _q.front();
      _q.pop_front();
      voice = _voice_id.empty() ? "en-gb" : _voice_id;
      wpm = 175 + _rate * 20;          // Settings' speed steps around espeak-ng's normal 175 words a minute
      pitch = std::clamp(50 + _pitch * 4, 0, 99);
      amp = std::clamp(_volume, 0, 200);
    }
    auto cut = [this] {
      std::lock_guard<std::mutex> l(_m);
      return _purge || _stop;
    };
    if (it.text.empty()) {
      run_until({"aplay", "-q", tone_file(it.hz, it.ms)}, cut);
    } else {
      // espeak-ng's audio into aplay; the words go in as an argument (never through a shell's parsing)
      run_until({"sh", "-c", "espeak-ng -v \"$1\" -s \"$2\" -p \"$3\" -a \"$4\" --stdout -- \"$5\" | aplay -q", "sh", voice,
                 std::to_string(wpm), std::to_string(pitch), std::to_string(amp), it.text},
                cut);
    }
  }
}

}  // namespace arx
