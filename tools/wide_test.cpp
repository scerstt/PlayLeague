// wide_test: the decoder's widescreen-signal detection (PAL WSS / NTSC ID-1) on a recording.
//
//   wide_test REC.cs16 [NOISE [TIMES]]
//
// Decodes REC.cs16 (+ REC.json: sample_rate, centre_hz, vtx_hz) with kepyur's front end and prints, every 0.5 s,
// the standard, lock and DecoderStats::wide (-1 none heard, 0 4:3, 1 16:9). Exit code 0; the last line says what
// it ended on and how often it changed. NOISE: white noise added to the signal, 1 = as strong as it; TIMES: played that many times (gen_testsignal --wss makes a recording that should end on 16:9).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "video.h"

static double json_number(const std::string &txt, const char *key, double def) {
  const std::string k = std::string("\"") + key + "\"";
  size_t p = txt.find(k);
  if (p == std::string::npos) return def;
  p = txt.find(':', p);
  return p == std::string::npos ? def : std::strtod(txt.c_str() + p + 1, nullptr);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: wide_test REC.cs16 [NOISE [TIMES]]\n");
    return 2;
  }
  std::string path = argv[1], base = path.size() > 5 && path.substr(path.size() - 5) == ".cs16" ? path.substr(0, path.size() - 5) : path;
  std::ifstream js(base + ".json");
  std::stringstream ss;
  ss << js.rdbuf();
  const double fs = json_number(ss.str(), "sample_rate", 40e6), centre = json_number(ss.str(), "centre_hz", 0);
  const double vtx = json_number(ss.str(), "vtx_hz", centre);
  FILE *f = std::fopen((base + ".cs16").c_str(), "rb");
  if (!f) {
    std::fprintf(stderr, "cannot read %s.cs16\n", base.c_str());
    return 1;
  }
  uint64_t frames = 0;
  kp::FrontEnd fe(fs, vtx - centre, [&](const kp::Frame &) { frames++; });
  std::vector<int16_t> raw(1 << 16);
  std::vector<kp::cf> x;
  double t = 0, next = 0.5;
  int wide = -1, changes = 0, was = -1;
  const float noise = argc > 2 ? std::strtof(argv[2], nullptr) : 0.f;
  int times = argc > 3 ? std::atoi(argv[3]) : 1;
  float level = 0;
  std::mt19937 rng(1);
  std::normal_distribution<float> gauss(0.f, 0.7071f);
  for (size_t got; (got = std::fread(raw.data(), 4, raw.size() / 2, f)) > 0 || (--times > 0 && !std::fseek(f, 0, SEEK_SET) && (got = std::fread(raw.data(), 4, raw.size() / 2, f)) > 0);) {
    x.resize(got);
    for (size_t i = 0; i < got; i++) x[i] = kp::cf(raw[2 * i] / 32768.f, raw[2 * i + 1] / 32768.f);
    if (noise > 0) {
      if (level == 0) {
        for (const auto &v : x) level += std::norm(v);
        level = std::sqrt(level / x.size());
      }
      for (auto &v : x) v += noise * level * kp::cf(gauss(rng), gauss(rng));
    }
    fe.feed(x.data(), got);
    if (const int now = fe.stats().wide; now != was) was = now, changes++;
    t += got / fs;
    if (t >= next) {
      const kp::DecoderStats s = fe.stats();
      wide = s.wide;
      std::printf("%5.1f s  %s  lock %.2f  frames %llu  wide %d\n", t, s.std_name, s.lock_recent, (unsigned long long)frames, s.wide);
      next += 0.5;
    }
  }
  std::fclose(f);
  wide = fe.stats().wide;
  std::printf("result: %s, %d changes\n", wide == 1 ? "16:9" : wide == 0 ? "4:3" : "no widescreen signal", changes);
  return 0;
}
