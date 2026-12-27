// eq_test: echo cancelling (src/radio/equalize.cpp) on a recording.
//
//   eq_test REC.cs16 [--mu 0.002] [--dump DIR] [--frame N]
//
// Decodes the recording as it is and through the equaliser (and REC_b.cs16 combined with it, if present, is
// not used: one path). Prints the envelope ripple before / after (echoes make the envelope of an FM signal
// ripple) and the equaliser's centre-tap share, and with --dump writes frame N of each side by side
// (DIR/eq_N.ppm: as recorded | equalised).
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "equalize.h"
#include "video.h"

using cf = std::complex<float>;

static double json_number(const std::string &txt, const char *key, double def) {
  const std::string k = std::string("\"") + key + "\"";
  size_t p = txt.find(k);
  if (p == std::string::npos) return def;
  p = txt.find(':', p);
  return p == std::string::npos ? def : std::strtod(txt.c_str() + p + 1, nullptr);
}

struct Pic {
  int w = 0, h = 0;
  std::vector<uint8_t> rgb;
};

static Pic decode(const std::vector<cf> &x, double fs, double shift, int frame_no, double &lock) {
  Pic p;
  int frames = 0;
  kp::FrontEnd fe(fs, shift, [&](const kp::Frame &f) {
    if (++frames != frame_no) return;
    p.w = f.width, p.h = f.height;
    p.rgb.resize(static_cast<size_t>(f.width) * f.height * 3);
    for (size_t i = 0; i < static_cast<size_t>(f.width) * f.height; i++)
      for (int c = 0; c < 3; c++) p.rgb[i * 3 + c] = f.data[i * 4 + c];
  });
  std::vector<float> d;
  for (size_t i = 0; i < x.size(); i += 8192) {
    fe.demod(x.data() + i, std::min<size_t>(8192, x.size() - i), d);
    fe.decode(d.data(), d.size());
  }
  const auto s = fe.stats();
  lock = s.lines ? static_cast<double>(s.lines_locked) / s.lines : 0;
  return p;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: eq_test REC.cs16 [--mu 0.002] [--dump DIR] [--frame N]\n");
    return 2;
  }
  if (std::getenv("ARX_ACOMB")) kp::set_adaptive_comb(true);  // adaptive comb, for comparing
  if (std::getenv("ARX_SMOOTH")) kp::set_smooth_lines(true);  // smooth lines, for comparing
  const std::string path = argv[1];
  std::string dump;
  float mu = 2e-3f;
  int frame_no = 40;
  for (int i = 2; i < argc; i++) {
    const std::string a = argv[i];
    if (a == "--mu" && i + 1 < argc) mu = static_cast<float>(std::atof(argv[++i]));
    else if (a == "--dump" && i + 1 < argc) dump = argv[++i];
    else if (a == "--frame" && i + 1 < argc) frame_no = std::atoi(argv[++i]);
  }
  const std::string base = path.substr(0, path.size() - 5);
  std::ifstream jf(base + ".json");
  std::stringstream js;
  js << jf.rdbuf();
  const double fs = json_number(js.str(), "sample_rate", 20e6), shift = json_number(js.str(), "shift_hz", 0);
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return 1;
  std::vector<cf> x;
  std::vector<int16_t> buf(1 << 16);
  size_t got;
  while ((got = std::fread(buf.data(), 4, buf.size() / 2, f)) > 0)
    for (size_t i = 0; i < got; i++) x.emplace_back(buf[2 * i] / 16.f, buf[2 * i + 1] / 16.f);
  std::fclose(f);

  // --jitter: does the picture bob up and down from one output frame to the next? For each pair of frames, the
  // vertical offset (-2..+2 lines) that matches best; a still scene should be 0 every time.
  for (int i = 2; i < argc; i++)
    if (std::string(argv[i]) == "--jitter") {
      if (std::getenv("ARX_SMOOTH")) kp::set_smooth_lines(true);
      std::vector<std::vector<uint8_t>> g;
      int W = 0, H = 0;
      kp::FrontEnd fe(fs, shift, [&](const kp::Frame &fr) {
        W = fr.width, H = fr.height;
        std::vector<uint8_t> p(static_cast<size_t>(W) * H);
        for (size_t k = 0; k < p.size(); k++) p[k] = fr.data[k * 4 + 1];
        g.push_back(std::move(p));
      });
      std::vector<float> d;
      for (size_t k = 0; k < x.size(); k += 8192) {
        fe.demod(x.data() + k, std::min<size_t>(8192, x.size() - k), d);
        fe.decode(d.data(), d.size());
      }
      int hist[5] = {};
      double err0 = 0;
      int n = 0;
      for (size_t k = 10; k + 1 < g.size(); k++, n++) {
        double best = 1e18;
        int bo = 0;
        for (int off = -2; off <= 2; off++) {
          double e = 0;
          for (int y = 40; y < H - 40; y++)
            for (int xx = 40; xx < W - 40; xx += 2) e += std::abs(g[k][y * W + xx] - g[k + 1][(y + off) * W + xx]);
          if (off == 0) err0 += e;
          if (e < best) best = e, bo = off;
        }
        hist[bo + 2]++;
      }
      std::printf("%zu frames; best vertical offset between consecutive frames: -2:%d -1:%d 0:%d +1:%d +2:%d\n", g.size(), hist[0],
                  hist[1], hist[2], hist[3], hist[4]);
      return 0;
    }

  // --step: the signal chain's step response, from the end of every hsync pulse (a clean, identical step on
  // every line): the discriminator output averaged around each rising edge (sync tip -> blanking)
  for (int i = 2; i < argc; i++)
    if (std::string(argv[i]) == "--step") {
      kp::FrontEnd fe(fs, shift, nullptr);
      std::vector<float> d, part;
      for (size_t k = 0; k < x.size(); k += 8192) {
        fe.demod(x.data() + k, std::min<size_t>(8192, x.size() - k), part);
        d.insert(d.end(), part.begin(), part.end());
      }
      // sync is the low end here (tip < blank); threshold halfway, a pulse is 3..6.5 us below it
      std::vector<float> s = d;
      for (size_t k = 2; k + 2 < s.size(); k++) s[k] = (d[k - 2] + d[k - 1] + d[k] + d[k + 1] + d[k + 2]) / 5;
      double lo = 0, hi = 0;
      {
        std::vector<float> t(s.begin(), s.begin() + std::min<size_t>(s.size(), 2000000));
        std::sort(t.begin(), t.end());
        lo = t[t.size() / 100], hi = t[t.size() / 2];
      }
      const float thr = static_cast<float>((lo + hi) / 2);
      const double fo = fs;  // no decimation at 20 MS/s
      constexpr int kPre = 20, kPost = 400;
      std::vector<double> acc(kPre + kPost, 0), env(kPre + kPost, 0);
      int n = 0;
      size_t fall = 0;
      for (size_t k = 1; k + kPost < s.size(); k++) {
        if (s[k - 1] >= thr && s[k] < thr) fall = k;
        if (s[k - 1] < thr && s[k] >= thr && fall) {
          const double wid = (k - fall) / fo * 1e6;
          if (wid > 4.0 && wid < 5.5 && k > kPre) {
            for (int q = -kPre; q < kPost; q++) acc[q + kPre] += d[k + q], env[q + kPre] += std::abs(x[k + q]);
            n++;
          }
          fall = 0;
        }
      }
      std::printf("step response at the end of %d hsync pulses (MHz, sample = %.0f ns):\n", n, 1e9 / fo);
      for (int q = 0; q < kPre + kPost; q++) {
        if (q % 10 == 0) std::printf("\n%+5.2f us:", (q - kPre) / fo * 1e6);
        std::printf(" %+.3f", acc[q] / std::max(n, 1));
      }
      std::printf("\n\nsignal strength |IQ| around the same edges (mean = 100):");
      double em = 0;
      for (double v : env) em += v;
      em /= env.size();
      for (int q = 0; q < kPre + kPost; q++) {
        if (q % 10 == 0) std::printf("\n%+5.2f us:", (q - kPre) / fo * 1e6);
        std::printf(" %5.1f", env[q] / em * 100);
      }
      std::printf("\n");
      return 0;
    }
  std::vector<cf> y = x;
  arx::Equalizer eq;
  eq.set_mu(mu);
  std::printf("%s: %.2f s at %.0f MS/s; equaliser %d taps, mu %g\n", path.c_str(), x.size() / fs, fs / 1e6, arx::Equalizer::kTaps, mu);
  for (size_t i = 0; i < y.size(); i += 8192) {
    eq.process(y.data() + i, std::min<size_t>(8192, y.size() - i));
    if ((i / 8192) % 500 == 499) {  // every ~0.2 s
      const auto s = eq.take_stats();
      std::printf("  %.1f s: envelope ripple %.1f%% -> %.1f%%, centre tap %.0f%% of the filter\n", i / fs, s.ripple_in * 100,
                  s.ripple_out * 100, s.main_tap * 100);
    }
  }
  double l0, l1;
  const Pic a = decode(x, fs, shift, frame_no, l0), b = decode(y, fs, shift, frame_no, l1);
  std::printf("lock: as recorded %.1f%%, equalised %.1f%%\n", l0 * 100, l1 * 100);
  if (!dump.empty() && a.w && b.w == a.w) {
    const std::string out = dump + "/eq_" + std::to_string(frame_no) + ".ppm";
    FILE *o = std::fopen(out.c_str(), "wb");
    std::fprintf(o, "P6\n%d %d\n255\n", a.w * 2, a.h);
    for (int r = 0; r < a.h; r++) {
      std::fwrite(a.rgb.data() + static_cast<size_t>(r) * a.w * 3, 1, static_cast<size_t>(a.w) * 3, o);
      std::fwrite(b.rgb.data() + static_cast<size_t>(r) * b.w * 3, 1, static_cast<size_t>(b.w) * 3, o);
    }
    std::fclose(o);
    std::printf("wrote %s\n", out.c_str());
  }
  return 0;
}
