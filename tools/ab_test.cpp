// ab_test: does combining an adapter's two antennas (src/radio/combine.cpp) give a cleaner picture?
//
//   ab_test REC.cs16                       a recording of both paths (REC.cs16 + REC_b.cs16, from Record):
//                                          A only, B only, goggle-style switching, A + B combined, and fusion (fuse.h)
//   ab_test REC.cs16 --synth [--snr 6,9,12,15,18] [--doppler 100] [--seconds 1]
//                                          from a one-path recording: two antennas made from it, each fading
//                                          on its own (Rayleigh, Jakes model) with its own noise, at each mean SNR
//
// Each way is FM-demodulated and decoded with kepyur's own front end and decoder. Reported:
//   video SNR the demodulated video against the clean signal's (synthetic only): higher = cleaner
//   clicks/s  FM "clicks" (the white / black sparkles of a weak signal): the output off the clean signal's by
//             more than 1.5x the sync depth (synthetic); with a real recording, sharp jumps (includes video edges)
//   lock      the fraction of lines the decoder held locked
// Switching = what most goggle modules do: two receivers, show whichever is stronger, swapped between lines
// of demodulated video (here: every 51 us block). Combined = both paths added in step before demodulation.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "combine.h"
#include "video.h"

using cf = std::complex<float>;

static double json_number(const std::string &txt, const char *key, double def) {
  const std::string k = std::string("\"") + key + "\"";
  size_t p = txt.find(k);
  if (p == std::string::npos) return def;
  p = txt.find(':', p);
  return p == std::string::npos ? def : std::strtod(txt.c_str() + p + 1, nullptr);
}

static bool load(const std::string &path, std::vector<cf> &iq, size_t max_n) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::vector<int16_t> buf(1 << 16);
  size_t got;
  while (iq.size() < max_n && (got = std::fread(buf.data(), 4, buf.size() / 2, f)) > 0)
    for (size_t i = 0; i < got && iq.size() < max_n; i++) iq.emplace_back(buf[2 * i] / 16.0f, buf[2 * i + 1] / 16.0f);
  std::fclose(f);
  return true;
}

struct Run {
  std::vector<float> d;  // discriminator output (MHz)
  double lock = 0;
  float tip = 0, blank = 0;
  uint64_t frames = 0;
  std::vector<std::vector<uint8_t>> pics;  // every frame's green channel, every 4th pixel and row
  uint64_t clicks_repaired = 0, lines_kept = 0;
  int w = 0, h = 0;
  std::vector<uint8_t> rgb;  // frame 40 (--dump)
};

// --dump: frames side by side as a binary PPM (convert with any image tool)
static std::string g_dump;
static void dump(const std::string &name, std::initializer_list<const Run *> runs) {
  if (g_dump.empty()) return;
  int w = 0, h = 0, n = 0;
  for (const Run *r : runs)
    if (r->w) w = r->w, h = r->h, n++;
  if (!n) return;
  FILE *f = std::fopen((g_dump + "/" + name + ".ppm").c_str(), "wb");
  if (!f) return;
  std::fprintf(f, "P6\n%d %d\n255\n", w * static_cast<int>(runs.size()), h);
  for (int y = 0; y < h; y++)
    for (const Run *r : runs) {
      if (r->w == w && r->h == h) std::fwrite(r->rgb.data() + static_cast<size_t>(y) * w * 3, 1, static_cast<size_t>(w) * 3, f);
      else for (int x = 0; x < w * 3; x++) std::fputc(0, f);
    }
  std::fclose(f);
}

// demodulate + decode the whole stream in bank-sized pieces, like the app (sparkle repair on or off)
static Run demod(const std::vector<cf> &x, double fs, double shift, bool repair = false) {
  Run r;
  kp::set_repair(repair);
  kp::FrontEnd fe(fs, shift, [&](const kp::Frame &f) {
    r.frames++;
    std::vector<uint8_t> p;
    for (int y = 0; y < f.height; y += 4)
      for (int x = 0; x < f.width; x += 4) p.push_back(f.data[(static_cast<size_t>(y) * f.width + x) * 4 + 1]);
    r.pics.push_back(std::move(p));
    if (r.frames == 40) {  // one whole frame kept for --dump (RGB)
      r.w = f.width, r.h = f.height;
      r.rgb.resize(static_cast<size_t>(f.width) * f.height * 3);
      for (size_t i = 0; i < static_cast<size_t>(f.width) * f.height; i++)
        for (int c = 0; c < 3; c++) r.rgb[i * 3 + c] = f.data[i * 4 + c];
    }
  });
  std::vector<float> part;
  std::vector<uint8_t> bad;
  for (size_t i = 0; i < x.size(); i += 8192) {
    const size_t n = std::min<size_t>(8192, x.size() - i);
    fe.demod(x.data() + i, n, part, &bad);
    fe.decode(part.data(), part.size(), bad.empty() ? nullptr : bad.data());
    r.d.insert(r.d.end(), part.begin(), part.end());
  }
  const auto s = fe.stats();
  r.lock = s.lines ? static_cast<double>(s.lines_locked) / s.lines : 0;
  r.tip = s.tip;
  r.blank = s.blank;
  r.clicks_repaired = s.clicks_repaired;
  r.lines_kept = s.lines_kept;
  kp::set_repair(false);
  return r;
}

// picture error: each frame against the clean run's nearest-matching frame (mean |difference|, 0..255)
static double pic_err(const Run &r, const Run &ref) {
  if (r.pics.empty() || ref.pics.empty()) return 255;
  double tot = 0;
  size_t n = 0;
  for (size_t i = 2; i < r.pics.size(); i++) {  // skip the first frames (acquisition)
    double best = 1e9;
    for (size_t j = (i > 3 ? i - 3 : 0); j < std::min(ref.pics.size(), i + 4); j++) {
      if (ref.pics[j].size() != r.pics[i].size()) continue;
      double e = 0;
      for (size_t k = 0; k < r.pics[i].size(); k++) e += std::abs(r.pics[i][k] - ref.pics[j][k]);
      best = std::min(best, e / r.pics[i].size());
    }
    if (best < 1e9) tot += best, n++;
  }
  return n ? tot / n : 255;
}

// clicks: a sample far from the line through its neighbours (video never moves that much in 2 samples)
static double clicks_per_s(const std::vector<float> &d, float thr, double fs_out) {
  size_t c = 0;
  for (size_t i = 2; i + 2 < d.size(); i++) {
    const float e = d[i] - 0.5f * (d[i - 2] + d[i + 2]);
    if (std::fabs(e) > thr) c++, i += 4;  // one click spans a few samples
  }
  return c / (d.size() / fs_out);
}

// synthetic: clicks are where the output leaves the clean signal's by more than thr (one per burst)
static double clicks_vs_ref(const std::vector<float> &d, const std::vector<float> &ref, float thr, double fs_out) {
  const size_t n = std::min(d.size(), ref.size());
  size_t c = 0;
  for (size_t i = 0; i < n; i++)
    if (std::fabs(d[i] - ref[i]) > thr) c++, i += 8;
  return c / (n / fs_out);
}

static double err_db(const std::vector<float> &d, const std::vector<float> &ref) {
  const size_t n = std::min(d.size(), ref.size());
  double e = 0, p = 0, m = 0;
  for (size_t i = 0; i < n; i++) m += ref[i];
  m /= n;
  for (size_t i = 0; i < n; i++) {
    const double x = d[i] - ref[i];
    e += x * x;
    p += (ref[i] - m) * (ref[i] - m);
  }
  return 10 * std::log10(e / p + 1e-12);
}

// goggle-style switching: per block, the demodulated output of the stronger path
static std::vector<float> switching(const Run &ra, const Run &rb, const std::vector<cf> &a, const std::vector<cf> &b, size_t blk_in,
                                    double ratio) {
  std::vector<float> out(std::min(ra.d.size(), rb.d.size()));
  for (size_t i0 = 0; i0 < a.size(); i0 += blk_in) {
    double pa = 0, pb = 0;
    for (size_t i = i0; i < std::min(a.size(), i0 + blk_in); i++) pa += std::norm(a[i]), pb += std::norm(b[i]);
    const size_t o0 = static_cast<size_t>(i0 * ratio), o1 = std::min(out.size(), static_cast<size_t>((i0 + blk_in) * ratio));
    for (size_t o = o0; o < o1; o++) out[o] = pa >= pb ? ra.d[o] : rb.d[o];
  }
  return out;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: ab_test REC.cs16 [--synth] [--snr 6,9,12,15,18] [--doppler HZ] [--seconds S]\n");
    return 2;
  }
  const std::string path = argv[1];
  bool synth = false;
  std::string dump_tag;
  std::vector<double> snrs = {6, 9, 12, 15, 18};
  double doppler = 100, seconds = 1, echo = 0;  // --multipath R: a wall echo R as strong, 2 samples late
  for (int i = 2; i < argc; i++) {
    const std::string a = argv[i];
    if (a == "--synth") synth = true;
    else if (a == "--dump" && i + 1 < argc) g_dump = argv[++i];
    else if (a == "--doppler" && i + 1 < argc) doppler = std::atof(argv[++i]);
    else if (a == "--multipath" && i + 1 < argc) echo = std::atof(argv[++i]);
    else if (a == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
    else if (a == "--snr" && i + 1 < argc) {
      snrs.clear();
      std::stringstream ss(argv[++i]);
      std::string t;
      while (std::getline(ss, t, ',')) snrs.push_back(std::atof(t.c_str()));
    }
  }
  const std::string base = path.substr(0, path.size() - 5);
  std::ifstream jf(base + ".json");
  std::stringstream js;
  js << jf.rdbuf();
  const double fs = json_number(js.str(), "sample_rate", 40e6);
  const double shift = json_number(js.str(), "shift_hz", json_number(js.str(), "vtx_hz", 0) ? json_number(js.str(), "vtx_hz", 0) - json_number(js.str(), "centre_hz", 0) : 0);
  const size_t max_n = static_cast<size_t>(seconds * fs);
  std::vector<cf> a;
  if (!load(path, a, max_n)) {
    std::fprintf(stderr, "cannot open %s\n", path.c_str());
    return 1;
  }
  std::vector<cf> b;
  const bool two = !synth && load(base + "_b.cs16", b, max_n);
  if (!synth && !two) {
    std::fprintf(stderr, "%s_b.cs16 not found: record both paths (Record in the app), or use --synth\n", base.c_str());
    return 1;
  }
  std::printf("%s: %.2f s at %.0f MS/s, carrier %+.2f MHz\n", path.c_str(), a.size() / fs, fs / 1e6, shift / 1e6);

  const Run *refrun = nullptr;  // synthetic: the clean signal's run (for the picture error)
  auto report = [&](const char *name, const std::vector<float> &d, double lock, float thr, double fs_out, const std::vector<float> *ref,
                    const Run *r = nullptr) {
    std::printf("  %-22s", name);
    if (r && refrun) std::printf("  picture err %5.1f", pic_err(*r, *refrun));
    if (ref) std::printf("  video SNR %5.1f dB  clicks %7.0f /s", -err_db(d, *ref), clicks_vs_ref(d, *ref, thr, fs_out));
    else std::printf("  sharp jumps %7.0f /s", clicks_per_s(d, thr, fs_out));
    if (lock >= 0) std::printf("  lock %5.1f%%", lock * 100);
    if (r && (r->clicks_repaired || r->lines_kept))
      std::printf("  [patched %.0f clicks/s, kept %.0f lines/s]", r->clicks_repaired / (d.size() / fs_out), r->lines_kept / (d.size() / fs_out));
    std::printf("\n");
  };
  auto run_all = [&](const std::vector<cf> &pa, const std::vector<cf> &pb, const std::vector<float> *ref, float thr_hint) {
    const Run ra = demod(pa, fs, shift), rb = demod(pb, fs, shift);
    const double ratio = static_cast<double>(ra.d.size()) / pa.size(), fs_out = fs * ratio;
    std::vector<cf> c = pa;
    arx::Combiner comb;
    comb.reset(fs);
    for (size_t i = 0; i < c.size(); i += 8192) comb.process(c.data() + i, pb.data() + i, std::min<size_t>(8192, c.size() - i));
    const auto st = comb.take_stats();
    const Run rc = demod(c, fs, shift);
    std::vector<cf> fu = pa;
    arx::Combiner cf2;
    cf2.reset(fs);
    cf2.set_fusion(true);
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < fu.size(); i += 8192) cf2.process(fu.data() + i, pb.data() + i, std::min<size_t>(8192, fu.size() - i));
    const double fu_ms = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * 1e3 / (fu.size() / fs);
    fu.erase(fu.begin(), fu.begin() + arx::Fuser::kDelay);  // in step with the clean signal again, for the comparison
    const Run rf = demod(fu, fs, shift);
    const float thr = thr_hint > 0 ? thr_hint : 1.5f * std::fabs(ra.tip - ra.blank) + 0.5f;
    const Run rar = demod(pa, fs, shift, true), rcr = demod(c, fs, shift, true);
    if (refrun) {
      char nm[64];
      std::snprintf(nm, sizeof nm, "a_only_%s", dump_tag.c_str());
      dump(nm, {refrun, &ra, &rar});
      std::snprintf(nm, sizeof nm, "diversity_%s", dump_tag.c_str());
      dump(nm, {refrun, &rc, &rcr});
    }
    report("A only", ra.d, ra.lock, thr, fs_out, ref, &ra);
    report("A only + repair", rar.d, rar.lock, thr, fs_out, ref, &rar);
    report("B only", rb.d, rb.lock, thr, fs_out, ref, &rb);
    report("switching", switching(ra, rb, pa, pb, arx::Combiner::kBlock, ratio), -1, thr, fs_out, ref);
    report("A+B combined", rc.d, rc.lock, thr, fs_out, ref, &rc);
    report("A+B combined + repair", rcr.d, rcr.lock, thr, fs_out, ref, &rcr);
    report("A+B fusion", rf.d, rf.lock, thr, fs_out, ref, &rf);
    std::printf("  fusion: at work %.0f%%, %.0f ms of one core per second of signal\n", cf2.take_stats().fused * 100, fu_ms);
    std::printf("  combiner: SNR A %.1f dB, B %.1f dB, combined %.1f dB; B's share %.0f%%; A faded %.1f%% of the time, %.0f%% of that rescued\n",
                st.snr_a_db, st.snr_b_db, st.snr_c_db, st.b_share * 100, st.a_fade * 100, st.rescued * 100);
    if (st.lag_measured) std::printf("  antenna B is %+d samples ahead of A (lined up)\n", st.lag);
    else std::printf("  no time offset between the antennas could be measured\n");
  };

  if (two) {
    std::printf("both paths as recorded\n");
    run_all(a, b, nullptr, 0);
    return 0;
  }
  // synthetic: the recording as the transmitted signal, at amplitude 300 of 2048, through two fading channels
  double p = 0;
  for (const auto &x : a) p += std::norm(x);
  const float amp = 300.f, scale = static_cast<float>(amp / std::sqrt(p / a.size()));
  std::vector<cf> clean(a.size());
  for (size_t i = 0; i < a.size(); i++) clean[i] = a[i] * scale;
  const Run rref = demod(clean, fs, shift);
  refrun = &rref;
  const float thr = 1.5f * std::fabs(rref.tip - rref.blank) + 0.5f;
  std::printf("clean: lock %.1f%%, sync %.2f MHz below blanking; click threshold %.2f MHz\n", rref.lock * 100, std::fabs(rref.tip - rref.blank), thr);
  std::printf("two antennas, each Rayleigh fading (Doppler %.0f Hz) with its own noise\n", doppler);
  std::mt19937 g(42);
  std::uniform_real_distribution<double> u(0, 2 * M_PI);
  auto rays = [&] {
    std::vector<std::pair<double, double>> r;
    for (int k = 0; k < 16; k++) r.push_back({doppler * std::cos(u(g)), u(g)});
    return r;
  };
  const auto ra = rays(), rb = rays();
  auto h = [&](const std::vector<std::pair<double, double>> &rr, double t) {
    std::complex<double> s{};
    for (const auto &[f, ph] : rr) s += std::polar(1.0, 2 * M_PI * f * t + ph);
    return cf(s / 4.0);  // / sqrt(16)
  };
  auto q12 = [](float v) { return std::max(-2048.f, std::min(2047.f, std::round(v))); };
  for (double snr : snrs) {
    const float sigma = static_cast<float>(amp / std::sqrt(2 * std::pow(10.0, snr / 10)));
    std::normal_distribution<float> nd(0, sigma);
    std::vector<cf> pa(clean.size()), pb(clean.size());
    cf ha, hb;
    for (size_t i = 0; i < clean.size(); i++) {
      if (i % 256 == 0) ha = h(ra, i / fs), hb = h(rb, i / fs);  // the channel moves slowly next to 20 MS/s
      // a wall echo (frequency-selective: notches in the band), different on each antenna
      const cf ea = i >= 2 ? clean[i - 2] * cf(static_cast<float>(echo), 0) : cf{}, eb = i >= 3 ? clean[i - 3] * cf(0, static_cast<float>(echo)) : cf{};
      const cf xa = (clean[i] + ea) * ha, xb = (clean[i] + eb) * hb;
      pa[i] = cf(q12(xa.real() + nd(g)), q12(xa.imag() + nd(g)));
      pb[i] = cf(q12(xb.real() + nd(g)), q12(xb.imag() + nd(g)));
    }
    std::printf("\nmean SNR %.0f dB per antenna\n", snr);
    dump_tag = std::to_string(static_cast<int>(snr)) + "db";
    run_all(pa, pb, &rref.d, thr);
  }
  return 0;
}
