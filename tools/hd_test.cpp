// hd_test: the HD-mode picture features measured on a recording, with noise added at chosen SNRs.
//
//   hd_test REC.cs16 [--snr 8,11,14,20,99] [--seconds S]       features: base, channel filter, denoise, edge colour, all
//   hd_test REC40.cs16 --rates [--snr ...]                     a 40 MS/s recording: 40 MS/s tuned 6 MHz beside the
//                                                              pilot vs 20 MS/s tuned 4 MHz beside it (the app's two
//                                                              sample rates with Tune beside the channel)
//
// Every way is decoded with kepyur's own front end and decoder (pictures exactly as the app draws them). Reported:
//   still noise  how much a still pixel flickers from picture to picture (the steadiest 20 % of the clean picture's
//                pixels: OSD text, background), 0..255 steps, lower = steadier
//   still err    those pixels against the clean picture (mean |difference|): sharpness kept + noise
//   moving err   the most-changing 20 % of the clean picture's pixels against the clean picture: trails / smear
//                from denoise would push this up
//   all err      the whole picture against the clean picture
//   lock         fraction of lines locked
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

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

struct Pics {
  std::vector<std::vector<uint8_t>> f;  // every picture's luma, every 2nd pixel and row
  double lock = 0;
  float dn_noise = 0, dn_still = 0;
};

struct Feat {
  const char *name;
  bool chf, dn, edge, weave = false;
};

// --dump DIR: picture 50 of every run as a PNG (stored, uncompressed), named after the SNR and the run
static std::string g_dump, g_tag;
static bool g_weave = false;  // --weave: woven frames (DecoderOpts::fields = false) instead of smooth fields
static uint32_t crc32(const uint8_t *p, size_t n, uint32_t c = 0) {
  c = ~c;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}
static void write_png(const std::string &path, const uint8_t *rgbx, int w, int h) {
  std::vector<uint8_t> raw;
  for (int y = 0; y < h; y++) {
    raw.push_back(0);
    for (int x = 0; x < w; x++)
      for (int c = 0; c < 3; c++) raw.push_back(rgbx[(static_cast<size_t>(y) * w + x) * 4 + c]);
  }
  std::vector<uint8_t> z{0x78, 0x01};
  uint32_t a = 1, b = 0;
  for (uint8_t v : raw) a = (a + v) % 65521, b = (b + a) % 65521;
  for (size_t i = 0; i < raw.size(); i += 65535) {
    const size_t n = std::min<size_t>(65535, raw.size() - i);
    z.push_back(i + n == raw.size());
    z.push_back(n & 0xff), z.push_back(n >> 8), z.push_back(~n & 0xff), z.push_back((~n >> 8) & 0xff);
    z.insert(z.end(), raw.begin() + i, raw.begin() + i + n);
  }
  const uint32_t ad = b << 16 | a;
  for (int s = 24; s >= 0; s -= 8) z.push_back((ad >> s) & 0xff);
  FILE *f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  auto be = [&](uint32_t v) { for (int s = 24; s >= 0; s -= 8) std::fputc((v >> s) & 0xff, f); };
  auto chunk = [&](const char *t, const std::vector<uint8_t> &d) {
    be(static_cast<uint32_t>(d.size()));
    std::vector<uint8_t> td(t, t + 4);
    td.insert(td.end(), d.begin(), d.end());
    std::fwrite(td.data(), 1, td.size(), f);
    be(crc32(td.data(), td.size()));
  };
  std::fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
  std::vector<uint8_t> ih{static_cast<uint8_t>(w >> 24), static_cast<uint8_t>(w >> 16), static_cast<uint8_t>(w >> 8), static_cast<uint8_t>(w),
                          static_cast<uint8_t>(h >> 24), static_cast<uint8_t>(h >> 16), static_cast<uint8_t>(h >> 8), static_cast<uint8_t>(h),
                          8, 2, 0, 0, 0};
  chunk("IHDR", ih);
  chunk("IDAT", z);
  chunk("IEND", {});
  std::fclose(f);
}

static Pics decode(const std::vector<cf> &x, double fs, double shift, const Feat &ft) {
  kp::set_adaptive_comb(true);  // the app's defaults
  kp::set_smooth_lines(true);
  Pics p;
  kp::DecoderOpts dopt;
  dopt.fields = !g_weave;
  kp::FrontEnd fe(fs, shift, [&](const kp::Frame &f) {
    if (!g_dump.empty() && p.f.size() == (g_weave ? 20u : 40u)) {
      std::string nm = g_tag + "_" + ft.name;
      for (char &ch : nm)
        if (ch == ' ' || ch == '(' || ch == ')' || ch == '+') ch = '_';
      write_png(g_dump + "/" + nm + ".png", f.data, f.width, f.height);
      {  // the OSD at the bottom, 3x
        const int x0 = 200, y0 = 360, cw = 300, ch = 64, z = 3;
        std::vector<uint8_t> c(static_cast<size_t>(cw * z) * ch * z * 4);
        for (int y = 0; y < ch * z; y++)
          for (int xx = 0; xx < cw * z; xx++)
            std::memcpy(&c[(static_cast<size_t>(y) * cw * z + xx) * 4], f.data + (static_cast<size_t>(y0 + y / z) * f.width + x0 + xx / z) * 4, 4);
        write_png(g_dump + "/" + nm + "_osd.png", c.data(), cw * z, ch * z);
      }
    }
    std::vector<uint8_t> v;
    v.reserve(static_cast<size_t>(f.width / 2) * (f.height / 2));
    for (int y = 0; y < f.height; y += 2)
      for (int xx = 0; xx < f.width; xx += 2) {
        const uint8_t *px = f.data + (static_cast<size_t>(y) * f.width + xx) * 4;
        v.push_back(static_cast<uint8_t>((px[0] * 77 + px[1] * 150 + px[2] * 29) >> 8));
      }
    p.f.push_back(std::move(v));
  }, dopt);
  {
    kp::PictureOpts po;
    po.denoise = ft.dn;
    po.edge_colour = ft.edge;
    po.channel_filter = ft.chf;
    po.still_weave = ft.weave;
    fe.set_picture(po);
  }
  std::vector<float> part;
  std::vector<uint8_t> bad;
  for (size_t i = 0; i < x.size(); i += 8192) {
    const size_t n = std::min<size_t>(8192, x.size() - i);
    fe.demod(x.data() + i, n, part, &bad);
    fe.decode(part.data(), part.size(), bad.empty() ? nullptr : bad.data());
  }
  const auto s = fe.stats();
  p.lock = s.lines ? static_cast<double>(s.lines_locked) / s.lines : 0;
  p.dn_noise = s.dn_noise;
  p.dn_still = s.dn_still;
  return p;
}

// masks from the clean pictures: per pixel, mean |change| between pictures two apart (same field kind)
struct Masks {
  std::vector<uint8_t> still, moving;
};
static Masks masks(const Pics &ref) {
  Masks m;
  if (ref.f.size() < 12) return m;
  const size_t n = ref.f[0].size();
  std::vector<float> act(n, 0);
  for (size_t i = 6; i < ref.f.size(); i++) {
    if (ref.f[i].size() != n || ref.f[i - 2].size() != n) continue;
    for (size_t k = 0; k < n; k++) act[k] += std::abs(ref.f[i][k] - ref.f[i - 2][k]);
  }
  std::vector<float> s = act;
  std::sort(s.begin(), s.end());
  const float lo = s[n / 5], hi = s[n * 4 / 5];
  m.still.assign(n, 0);
  m.moving.assign(n, 0);
  for (size_t k = 0; k < n; k++) {
    m.still[k] = act[k] <= lo;
    m.moving[k] = act[k] >= hi;
  }
  return m;
}

struct Score {
  double still_noise = 0, still_err = 0, moving_err = 0, all_err = 0, detail = 0;
};

// detail: the pictures averaged over time (noise mostly gone), then mean |left-right step|: higher = crisper
static double detail(const Pics &r, const Masks &m, int w) {
  const size_t n = m.still.size();
  std::vector<double> acc(n, 0);
  int c = 0;
  for (size_t i = 6; i < r.f.size(); i++)
    if (r.f[i].size() == n) {
      for (size_t k = 0; k < n; k++) acc[k] += r.f[i][k];
      c++;
    }
  if (!c) return 0;
  double s = 0;
  size_t ns = 0;
  for (size_t k = 1; k < n; k++)
    if (k % w) s += std::fabs(acc[k] - acc[k - 1]) / c, ns++;
  return ns ? s / ns : 0;
}

// each picture against the clean run's best-matching picture nearby (the runs can be a picture or two apart)
static Score score(const Pics &r, const Pics &ref, const Masks &m) {
  Score sc;
  if (m.still.empty()) return sc;
  const size_t n = m.still.size();
  size_t cnt = 0, ncnt = 0;
  for (size_t i = 6; i < r.f.size(); i++) {
    if (r.f[i].size() != n) continue;
    double best = 1e18;
    size_t bj = 0;
    for (size_t j = (i > 4 ? i - 4 : 0); j < std::min(ref.f.size(), i + 5); j++) {
      if (ref.f[j].size() != n) continue;
      double e = 0;
      for (size_t k = 0; k < n; k += 7) e += std::abs(r.f[i][k] - ref.f[j][k]);
      if (e < best) best = e, bj = j;
    }
    if (best >= 1e18) continue;
    double es = 0, em = 0, ea = 0;
    size_t ns = 0, nm = 0;
    for (size_t k = 0; k < n; k++) {
      const int d = std::abs(r.f[i][k] - ref.f[bj][k]);
      ea += d;
      if (m.still[k]) es += d, ns++;
      if (m.moving[k]) em += d, nm++;
    }
    sc.still_err += es / std::max<size_t>(ns, 1);
    sc.moving_err += em / std::max<size_t>(nm, 1);
    sc.all_err += ea / n;
    cnt++;
    if (r.f[i - 2].size() == n) {  // flicker: same pixel two pictures apart (same field kind)
      double fl = 0;
      for (size_t k = 0; k < n; k++)
        if (m.still[k]) fl += std::abs(r.f[i][k] - r.f[i - 2][k]);
      sc.still_noise += fl / std::max<size_t>(ns, 1);
      ncnt++;
    }
  }
  if (cnt) sc.still_err /= cnt, sc.moving_err /= cnt, sc.all_err /= cnt;
  if (ncnt) sc.still_noise /= ncnt;
  sc.detail = detail(r, m, 360);
  return sc;
}

static std::vector<cf> with_noise(const std::vector<cf> &x, double snr_db, unsigned seed) {
  if (snr_db >= 90) return x;
  double p = 0;
  for (const cf &v : x) p += std::norm(v);
  p /= x.size();
  const float sd = static_cast<float>(std::sqrt(p / std::pow(10.0, snr_db / 10) / 2));
  std::mt19937 rng(seed);
  std::normal_distribution<float> g(0.f, sd);
  std::vector<cf> y(x.size());
  for (size_t i = 0; i < x.size(); i++) y[i] = x[i] + cf(g(rng), g(rng));
  return y;
}

static void shift_by(std::vector<cf> &x, double hz, double fs) {
  const double w = 2 * M_PI * hz / fs;
  for (size_t i = 0; i < x.size(); i++) x[i] *= std::polar(1.f, static_cast<float>(std::fmod(w * i, 2 * M_PI)));
}

// 40 -> 20 MS/s like the adapter's own decimation (modelled: 63-tap low-pass, -6 dB at 9 MHz)
static std::vector<cf> to20(const std::vector<cf> &x) {
  constexpr int N = 63;
  double h[N], s = 0;
  const double fc = 9e6 / 40e6;
  for (int i = 0; i < N; i++) {
    const int k = i - N / 2;
    const double w = 0.42 - 0.5 * std::cos(2 * M_PI * i / (N - 1)) + 0.08 * std::cos(4 * M_PI * i / (N - 1));
    h[i] = (k == 0 ? 2 * fc : std::sin(2 * M_PI * fc * k) / (M_PI * k)) * w;
    s += h[i];
  }
  std::vector<cf> y;
  for (size_t i = N; i < x.size(); i += 2) {
    cf a{};
    for (int t = 0; t < N; t++) a += x[i - t] * static_cast<float>(h[t] / s);
    y.push_back(a);
  }
  return y;
}

static void row(const char *name, const Score &s, const Pics &p, bool dn) {
  std::printf("  %-14s still noise %5.2f  still err %5.2f  moving err %5.2f  all err %5.2f  detail %5.2f  lock %.2f", name, s.still_noise,
              s.still_err, s.moving_err, s.all_err, s.detail, p.lock);
  if (dn) std::printf("  (noise est %.1f, blended %.0f%%)", p.dn_noise, p.dn_still * 100);
  std::printf("\n");
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: hd_test REC.cs16 [--rates] [--snr 8,11,14,20,99] [--seconds S]\n");
    return 2;
  }
  const std::string path = argv[1];
  std::vector<double> snrs{8, 11, 14, 20, 99};
  double seconds = 1;
  bool rates = false;
  for (int i = 2; i < argc; i++) {
    const std::string a = argv[i];
    if (a == "--rates") rates = true;
    else if (a == "--dump" && i + 1 < argc) g_dump = argv[++i];
    else if (a == "--weave") g_weave = true;
    else if (a == "--mistune") i++;
    else if (a == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
    else if (a == "--snr" && i + 1 < argc) {
      snrs.clear();
      std::stringstream ss(argv[++i]);
      std::string t;
      while (std::getline(ss, t, ',')) snrs.push_back(std::atof(t.c_str()));
    }
  }
  std::ifstream jf(path.substr(0, path.size() - 5) + ".json");
  std::stringstream js;
  js << jf.rdbuf();
  const double fs = json_number(js.str(), "sample_rate", 20e6);
  const double centre = json_number(js.str(), "centre_hz", 0);
  const double vtx = json_number(js.str(), "vtx_hz", 0);
  double shift = vtx > 0 ? vtx - centre : json_number(js.str(), "shift_hz", 0);
  for (int i = 2; i < argc; i++)  // --mistune HZ: tell the decoder the pilot is HZ off where it is (an off-frequency VTX)
    if (std::string(argv[i]) == "--mistune" && i + 1 < argc) shift -= std::atof(argv[i + 1]);
  std::vector<cf> x;
  if (!load(path, x, static_cast<size_t>(fs * seconds))) {
    std::fprintf(stderr, "can't read %s\n", path.c_str());
    return 1;
  }
  std::printf("%s: %.0f MS/s, pilot %+.2f MHz from centre, %.2f s\n", path.c_str(), fs / 1e6, shift / 1e6, x.size() / fs);
  const Feat base{"base", false, false, false};
  if (!rates) {
    const Pics ref = decode(x, fs, shift, base);
    const Masks m = masks(ref);
    const Feat feats[] = {base, {"channel filt", true, false, false}, {"denoise", false, true, false}, {"edge colour", false, false, true},
                          {"still weave", false, false, false, true}, {"HD", true, true, false}, {"sharp OSD", false, false, true, true},
                          {"HD + OSD", true, true, true, true}};
    for (double snr : snrs) {
      std::printf("SNR %s:\n", snr >= 90 ? "as recorded" : (std::to_string(static_cast<int>(snr)) + " dB").c_str());
      g_tag = snr >= 90 ? "clean" : "snr" + std::to_string(static_cast<int>(snr));
      const std::vector<cf> y = with_noise(x, snr, 7);
      for (const Feat &f : feats) {
        const Pics p = decode(y, fs, shift, f);
        row(f.name, score(p, ref, m), p, f.dn);
      }
    }
    return 0;
  }
  if (fs < 40e6) {
    std::fprintf(stderr, "--rates needs a 40 MS/s recording\n");
    return 1;
  }
  // reference: 40 MS/s, pilot 6 MHz beside the centre, clean
  std::vector<cf> x40 = x;
  shift_by(x40, 6e6 - shift, fs);
  const Pics ref = decode(x40, 40e6, 6e6, base);
  const Masks m = masks(ref);
  for (double snr : snrs) {
    std::printf("SNR %s (in 40 MHz):\n", snr >= 90 ? "as recorded" : (std::to_string(static_cast<int>(snr)) + " dB").c_str());
    std::vector<cf> y = with_noise(x, snr, 7);
    std::vector<cf> a = y;
    shift_by(a, 6e6 - shift, fs);
    const Pics p40 = decode(a, 40e6, 6e6, base);
    row("40 MS/s +6", score(p40, ref, m), p40, false);
    const Pics p40c = decode(a, 40e6, 6e6, {"", true, false, false});
    row("40 +6 chfilt", score(p40c, ref, m), p40c, false);
    std::vector<cf> b = y;
    shift_by(b, 4e6 - shift, fs);
    const std::vector<cf> b20 = to20(b);
    const Pics p20 = decode(b20, 20e6, 4e6, base);
    row("20 MS/s +4", score(p20, ref, m), p20, false);
    const Pics p20c = decode(b20, 20e6, 4e6, {"", true, false, false});
    row("20 +4 chfilt", score(p20c, ref, m), p20c, false);
  }
  return 0;
}
