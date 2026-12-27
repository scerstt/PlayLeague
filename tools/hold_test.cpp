// hold_test: does the picture hold still on a bad signal? The same recording is decoded twice side by side: as it
// is, and damaged (noise, fades, lost samples). Each picture of the clean one is compared with what the damaged one
// shows at that moment: there and in the right place, there but moved up or down, or missing.
//
//   hold_test REC.cs16 [--offset HZ] [--cnr DB] [--fades N --fade-ms MS --fade-db DB] [--lose P [--lose-run N]]
//             [--no-gap] [--seeds N] [--good S] [--two-core] [--cold]
//
// --cnr: carrier to noise in 18 MHz; --fades: per second, each 0.2 .. MS long; --lose: each bank (~100 us) lost with
// chance P, in runs of 1 .. N; --no-gap: without telling the decoder; --good: seconds of undamaged signal first
// (0.25: a quad flying away from a good picture); --cold: none, the decoder has to find the picture in the noise.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "log.h"
#include "video.h"

using cf = std::complex<float>;

namespace {

constexpr int kCols = 24, kReach = 60;  // the picture as kCols averages per row; moves looked for, in rows

double json_number(const std::string &txt, const char *key) {
  const auto p = txt.find("\"" + std::string(key) + "\"");
  if (p == std::string::npos) return NAN;
  return std::atof(txt.c_str() + txt.find(':', p) + 1);
}

struct Shown {
  std::vector<float> px;  // rows x kCols
  int rows = 0;
  uint64_t sum = 14695981039346656037ull;  // of every picture's bytes: the same decoder output or not
  uint64_t count = 0, at = 0;  // pictures so far, and the sample index the last one came at
  void take(const kp::Frame &f, uint64_t now) {
    rows = f.height;
    px.assign(static_cast<size_t>(rows) * kCols, 0);
    for (int y = 0; y < rows; y++)
      for (int x = 0; x < kCols * 30; x++) {
        const uint8_t *p = f.data + 4 * (static_cast<size_t>(y) * f.width + x);
        px[static_cast<size_t>(y) * kCols + x / 30] += (p[0] + 2 * p[1] + p[2]) / 120.f;
      }
    for (size_t i = 0; i < static_cast<size_t>(f.width) * f.height * 4; i++) sum = (sum ^ f.data[i]) * 1099511628211ull;
    count++;
    at = now;
  }
};

// How many rows b is moved against a (the best correlation)
int moved(const Shown &a, const Shown &b) {
  double best = -2;
  int at = 0;
  for (int s = -kReach; s <= kReach; s++) {
    double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0, n = 0;
    for (int y = kReach; y < a.rows - kReach; y++)
      for (int c = 1; c < kCols - 1; c++) {
        const double u = a.px[static_cast<size_t>(y) * kCols + c], v = b.px[static_cast<size_t>(y + s) * kCols + c];
        sa += u, sb += v, saa += u * u, sbb += v * v, sab += u * v, n++;
      }
    const double r = (sab - sa * sb / n) / std::sqrt(std::max(1e-9, (saa - sa * sa / n) * (sbb - sb * sb / n)));
    if (r > best) best = r, at = s;
  }
  return at;
}

// (a template: this file also builds against a decoder from before FrontEnd::gap, to compare with)
template <class F> void tell_gap(F &f, uint64_t lost) {
  if constexpr (requires { f.gap(lost); }) f.gap(lost);
  else if constexpr (requires { f.gap(); }) f.gap();
}

}  // namespace

int main(int argc, char **argv) {
  std::string file;
  double offset = NAN, cnr = 0, fades = 0, fade_ms = 3, fade_db = 30, lose = 0, good = 0.25;
  int lose_run = 1, seeds = 4;
  bool tell = true;
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    auto v = [&] { return i + 1 < argc ? std::atof(argv[++i]) : (std::exit(2), 0.0); };
    if (k == "--offset") offset = v();
    else if (k == "--cnr") cnr = v();
    else if (k == "--fades") fades = v();
    else if (k == "--fade-ms") fade_ms = v();
    else if (k == "--fade-db") fade_db = v();
    else if (k == "--lose") lose = v();
    else if (k == "--lose-run") lose_run = static_cast<int>(v());
    else if (k == "--seeds") seeds = static_cast<int>(v());
    else if (k == "--good") good = v();
    else if (k == "--cold") good = 0;
    else if (k == "--no-gap") tell = false;
    else if (k == "--two-core") kp::set_two_core_decode(true);
    else if (k[0] != '-') file = k;
    else return std::fprintf(stderr, "what is %s?\n", k.c_str()), 2;
  }
  std::ifstream m(file.substr(0, file.rfind('.')) + ".json");
  const std::string txt((std::istreambuf_iterator<char>(m)), {});
  double fs = json_number(txt, "sample_rate");
  if (std::isnan(fs)) fs = 40e6;
  if (std::isnan(offset)) offset = json_number(txt, "shift_hz");
  if (std::isnan(offset)) offset = json_number(txt, "vtx_hz") - json_number(txt, "centre_hz");
  if (std::isnan(offset)) offset = 0;
  std::vector<int16_t> raw;
  if (FILE *f = std::fopen(file.c_str(), "rb")) {
    std::fseek(f, 0, SEEK_END);
    raw.resize(static_cast<size_t>(std::ftell(f)) / 4 * 2);
    std::fseek(f, 0, SEEK_SET);
    raw.resize(std::fread(raw.data(), 4, raw.size() / 2, f) * 2);
    std::fclose(f);
  }
  const size_t total = raw.size() / 2, bank = fs >= 40e6 ? 4096 : 2048;
  if (total < bank) return std::fprintf(stderr, "no recording\n"), 1;
  kp::set_smooth_lines(true);
  kp::set_adaptive_comb(true);
  double p = 0;
  for (size_t i = 0; i < std::min<size_t>(total, 1 << 18); i++)
    p += (double(raw[2 * i]) * raw[2 * i] + double(raw[2 * i + 1]) * raw[2 * i + 1]) / 256 / std::min<size_t>(total, 1 << 18);
  const float sd = cnr > 0 ? static_cast<float>(std::sqrt(p / std::pow(10, cnr / 10) * (fs / 18e6) / 2)) : 0;

  uint64_t clean_n = 0, clean_sum = 0, test_n = 0;
  uint64_t want = 0, right = 0, off = 0, missing = 0, losses = 0, late_n = 0;
  double late = 0, late_max = 0, busy = 0;
  for (int seed = 1; seed <= seeds; seed++) {
    std::mt19937 rng(static_cast<unsigned>(seed));
    std::normal_distribution<float> nd(0.f, 1.f);
    std::uniform_real_distribution<double> ud(0, 1);
    uint64_t now = 0;
    Shown a, b;
    kp::FrontEnd clean(fs, offset, [&](const kp::Frame &f) { a.take(f, now); });
    kp::FrontEnd test(fs, offset, [&](const kp::Frame &f) { b.take(f, now); });
    std::vector<cf> x(bank);
    std::vector<float> d;
    std::vector<uint8_t> bad;
    size_t fade_left = 0;
    int run = 0;
    uint64_t lost = 0, checked = 0, b_was = 0;
    const uint64_t wait = static_cast<uint64_t>(1.5e-3 * fs);  // a picture up to this much later still counts
    for (size_t at = 0; at + bank <= total; at += bank) {
      now = at + bank;
      for (size_t i = 0; i < bank; i++) x[i] = cf(raw[2 * (at + i)] / 16.f, raw[2 * (at + i) + 1] / 16.f);
      clean.demod(x.data(), bank, d);
      clean.decode(d.data(), d.size());
      const bool hurt = at >= good * fs;
      if (hurt && fades > 0) {
        const float g = std::pow(10.f, static_cast<float>(-fade_db / 20));
        for (size_t i = 0; i < bank; i++) {
          if (fade_left == 0 && ud(rng) < fades / fs) fade_left = static_cast<size_t>((0.2 + ud(rng) * (fade_ms - 0.2)) * 1e-3 * fs);
          if (fade_left) x[i] *= g, fade_left--;
        }
      }
      if (hurt && sd > 0)
        for (cf &s : x) s += cf(sd * nd(rng), sd * nd(rng));
      if (hurt && run == 0 && ud(rng) < lose) run = 1 + static_cast<int>(ud(rng) * lose_run);
      if (run > 0) {
        run--;
        lost += bank;
      } else {
        const auto t = std::chrono::steady_clock::now();
        test.demod(x.data(), bank, d, &bad);
        if (lost && tell) tell_gap(test, static_cast<uint64_t>(static_cast<double>(lost) * test.fs_demod() / fs));
        lost = 0;
        test.decode(d.data(), d.size(), bad.size() == d.size() ? bad.data() : nullptr);
        busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
      }
      if (a.count > checked && now >= a.at + wait) {  // the clean one's new picture: what does the other show?
        checked = a.count;
        if (a.at > good * fs + 0.02 * fs && a.at > 0.1 * fs) {
          want++;
          // (its own since the last one looked at; the first of a pair either side of the clean one's)
          if (b.count == b_was || a.rows != b.rows || b.at + wait < a.at) missing++;
          else if (std::abs(moved(a, b)) <= 1) right++;
          else off++;
          if (b.count != b_was && b.at + wait >= a.at) {
            const double l = (double(b.at) - double(a.at)) / fs * 1e6;
            late += l, late_n++, late_max = std::max(late_max, l);
          }
        }
        b_was = b.count;
      }
    }
    losses += test.stats().losses;
    clean_n = a.count, clean_sum = a.sum, test_n += b.count;
  }
  std::printf("%llu pictures: %5.1f %% in place, %5.1f %% moved, %5.1f %% missing | lost lock %llu | later by %.0f us (most %.0f) | %.0f %% of a core\n",
              (unsigned long long)want, 100.0 * right / want, 100.0 * off / want, 100.0 * missing / want, (unsigned long long)losses,
              late_n ? late / late_n : 0, late_max, 100 * busy / (seeds * total / fs));
  std::printf("undamaged: %llu pictures, sum %016llx | damaged: %llu pictures\n", (unsigned long long)clean_n, (unsigned long long)clean_sum,
              (unsigned long long)test_n);
}
