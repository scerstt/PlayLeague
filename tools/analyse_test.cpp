// analyse_test: does the signal analyser (src/radio/analyse.cpp) name what is in made-up rooms, and nothing else?
//   analyse_test [recording.cs16 centre_mhz kind]...   recordings (int16 I Q << 4, 40 MS/s) checked as well
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <string>

#include "analyse.h"
#include "sim_room.h"

using arx::Analyser;
using arx::sim::Room;
using arx::sim::RoomItem;

namespace {
struct Rec {
  std::vector<int16_t> iq;
  double mhz, amp;
};
int fails = 0;

std::vector<Analyser::Source> sweep(Analyser::Band band, int steps, const std::vector<RoomItem> &items, double noise, double tilt_db = 0, const Rec *rec = nullptr) {
  Room room(items);
  Analyser an;
  an.start(band);
  std::mt19937 g(3);
  std::normal_distribution<float> nd(0, 1);
  std::vector<float> tab(1 << 20);
  for (auto &v : tab) v = nd(g);
  double t = 0.0371;
  double worst = 0;
  std::vector<std::complex<float>> x(Analyser::kCapture + 200000);
  for (int s = 0; s < steps; s++) {
    Analyser::Step st;
    st.centre_hz = an.next_centre();
    const double cm = st.centre_hz / 1e6;
    const float n = static_cast<float>(noise / std::sqrt(2.) * std::pow(10.0, tilt_db * (cm - 5150) / 800 / 20));
    size_t k = g() % tab.size();
    for (auto &v : x) v = {tab[k] * n, tab[(k + 7) % tab.size()] * n}, k = (k + 2) % tab.size();
    room.add(x.data(), x.size(), t, cm);
    if (rec && std::fabs(rec->mhz - cm) < 24) {
      const double off = rec->mhz - cm;
      std::complex<double> lo = 1, rot = std::polar(1.0, 2 * M_PI * off / 40);
      for (size_t i = 0; i < x.size(); i++, lo *= rot) {
        const size_t q = (2 * i) % rec->iq.size();
        x[i] += std::complex<float>(rec->iq[q], rec->iq[q + 1]) * static_cast<float>(rec->amp) * std::complex<float>(lo);
      }
    }
    auto c12 = [](float v) { return static_cast<int16_t>(std::max(-2048.f, std::min(2047.f, std::round(v)))); };
    // CUT: samples lost on the way in, as USB does now and then (every step, 5 x 0.4 ms)
    const bool cut = std::getenv("CUT") != nullptr;
    size_t next_cut = 300000 + g() % 200000;
    for (size_t i = 0; st.a.size() < Analyser::kCapture; i++) {
      if (cut && i == next_cut) {
        i += 16384, next_cut += 700000 + g() % 200000;
        for (size_t f = 0; f < Analyser::kFade; f++, i++) st.a.emplace_back(c12(x[i].real()), c12(x[i].imag()));
        Analyser::join(st.a, st.a.size() - Analyser::kFade);
      }
      st.a.emplace_back(c12(x[i].real()), c12(x[i].imag()));
    }
    st.b.assign(st.a.begin(), st.a.begin() + Analyser::kCaptureB);
    const auto t0 = std::chrono::steady_clock::now();
    an.add(st);
    worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    t += 0.3137;
  }
  std::printf("  (slowest step worked out in %.0f ms)\n", worst);
  return an.sources();
}

// want: "wifi 36" "hopping" "analog 5769" ...: each found, nothing else
void check(const char *name, const std::vector<Analyser::Source> &got, std::vector<std::string> want) {
  std::printf("%s\n", name);
  for (const auto &s : got) {
    std::printf("    %-9s %7.1f MHz ch %3d  %5.1f dB (B %5.1f)  %5.1f%% %s\n", s.kind.c_str(), s.mhz, s.channel, s.db, s.db_b, s.duty * 100, s.detail.c_str());
    bool ok = false;
    for (size_t i = 0; i < want.size() && !ok; i++) {
      const size_t sp = want[i].find(' ');
      const double f = sp == std::string::npos ? 0 : std::atof(want[i].c_str() + sp);
      if (want[i].substr(0, sp) == s.kind && (f == 0 || (s.kind == "wifi" ? s.channel == f : std::fabs(s.mhz - f) < 3))) want.erase(want.begin() + i), ok = true;
    }
    if (!ok) std::printf("    ^^^ NOT EXPECTED\n"), fails++;
  }
  for (const auto &w : want) std::printf("    MISSED %s\n", w.c_str()), fails++;
}
}  // namespace

int main(int argc, char **argv) {
  using B = Analyser::Band;
  const RoomItem::Kind W = RoomItem::Wifi;
  if (!std::getenv("AMP")) {
  check("quiet, 5 GHz", sweep(B::All5, 55, {}, 22), {});
  check("quiet, noise 5 dB higher at the top", sweep(B::All5, 55, {}, 22, 5), {});
  check("quiet, 2.4 GHz", sweep(B::G24, 9, {}, 22), {});
  check("Wi-Fi beacons only, 15 dB up, ch 36 and 149", sweep(B::All5, 55, {{W, 5180, 80, 0}, {W, 5745, 80, 0}}, 22), {"wifi 36", "wifi 149"});
  check("busy Wi-Fi ch 157, 40 dB up", sweep(B::All5, 55, {{W, 5785, 700, .4}}, 10), {"wifi 157"});
  check("Bluetooth", sweep(B::G24, 9, {{RoomItem::Bluetooth, 0, 120, 0}}, 22), {"hopping"});
  check("Bluetooth, very near", sweep(B::G24, 9, {{RoomItem::Bluetooth, 0, 1400, 0}}, 22), {"hopping"});
  check("2.4 GHz Wi-Fi ch 1, 6 (11b beacons), 11", sweep(B::G24, 9, {{W, 2412, 120, .1}, {RoomItem::Wifi11b, 2437, 200, 0}, {W, 2462, 120, .2}}, 22), {"wifi 1", "wifi 6", "wifi 11"});
  check("Bluetooth and Wi-Fi ch 6", sweep(B::G24, 9, {{W, 2437, 200, .2}, {RoomItem::Bluetooth, 0, 200, 0}}, 22), {"wifi 6", "hopping"});
  check("microwave oven", sweep(B::G24, 9, {{RoomItem::Microwave, 2450, 500, 0}}, 22), {"microwave"});
  check("a steady tone", sweep(B::Fpv, 21, {{RoomItem::Tone, 5806.3, 60, 0}}, 22), {"tone 5806"});
  check("a steady signal 2 MHz wide", sweep(B::Fpv, 21, {{RoomItem::Tone, 5835.0, 60, 0}, {RoomItem::Tone, 5835.5, 60, 0}, {RoomItem::Tone, 5836.0, 60, 0}, {RoomItem::Tone, 5836.5, 60, 0}}, 22), {"tone 5836"});
  }
  for (int i = 1; i + 2 < argc; i += 3) {
    Rec r;
    std::ifstream f(argv[i], std::ios::binary);
    r.iq.resize(Analyser::kCapture * 2);
    f.read(reinterpret_cast<char *>(r.iq.data()), static_cast<std::streamsize>(r.iq.size() * 2));
    r.iq.resize(static_cast<size_t>(f.gcount()) / 4 * 2);
    if (r.iq.empty()) return std::printf("cannot read %s\n", argv[i]), 2;
    double p = 0;
    for (auto v : r.iq) p += double(v) * v;
    const char *amp = std::getenv("AMP");
    r.amp = (amp ? std::atof(amp) : 250) / std::sqrt(2 * p / r.iq.size());
    r.mhz = std::atof(argv[i + 1]);
    check((std::string("recording ") + argv[i]).c_str(), sweep(B::Fpv, 21, {{W, r.mhz > 5800 ? 5745. : 5865., 80, .1}}, 22, 0, &r), {std::string(argv[i + 2]) + " " + argv[i + 1], r.mhz > 5800 ? "wifi 149" : "wifi 173"});
  }
  std::printf("%s (%d wrong)\n", fails ? "FAILED" : "ok", fails);
  return fails != 0;
}
