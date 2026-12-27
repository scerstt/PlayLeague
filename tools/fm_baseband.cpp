// fm_baseband: what is in an analog FPV signal's FM-demodulated baseband (the composite video, plus anything
// else the transmitter or the receiver adds), from an IQ recording (AnalogRX Record / kepyur .cs16 + .json).
//
//   fm_baseband REC.cs16 [--shift HZ]
//
// Demodulates with kepyur's own front end (DC removal, NCO to the carrier, FM discriminator), then prints the
// baseband power spectrum in 0.25 MHz bins up to fs/2 and every narrow tone that stands out of it. NTSC video
// lives below ~4.2 MHz with the colour subcarrier at 3.58 MHz; audio subcarriers sit at 6.0 / 6.5 MHz; a tone
// anywhere else is interference (a spur in the receiver, or a neighbour).
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "spectrum.h"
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
    std::fprintf(stderr, "usage: fm_baseband REC.cs16 [--shift HZ]\n");
    return 2;
  }
  const std::string path = argv[1];
  std::string base = path.substr(0, path.size() - 5);
  std::ifstream jf(base + ".json");
  std::stringstream js;
  js << jf.rdbuf();
  const double fs = json_number(js.str(), "sample_rate", 40e6);
  double shift = json_number(js.str(), "shift_hz", 0);
  for (int i = 2; i < argc; i++)
    if (std::string(argv[i]) == "--shift" && i + 1 < argc) shift = std::atof(argv[++i]);

  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) {
    std::fprintf(stderr, "cannot open %s\n", path.c_str());
    return 1;
  }
  std::vector<int16_t> raw;
  int16_t buf[8192];
  size_t got;
  while ((got = std::fread(buf, 2, 8192, f)) > 0) raw.insert(raw.end(), buf, buf + got);
  std::fclose(f);
  const size_t n = raw.size() / 2;
  std::vector<kp::cf> iq(n);
  for (size_t i = 0; i < n; i++) iq[i] = kp::cf(raw[2 * i] / 16.0f, raw[2 * i + 1] / 16.0f);
  std::printf("%zu samples at %.1f MS/s (%.2f s), carrier at %+.3f MHz from the recording's centre\n", n, fs / 1e6,
              n / fs, shift / 1e6);

  kp::FrontEnd fe(fs, shift, [](const kp::Frame &) {});
  std::vector<float> d;
  fe.demod(iq.data(), iq.size(), d);  // MHz of instantaneous frequency, at fe.fs_demod()
  const double fd = fe.fs_demod();
  // baseband spectrum (real signal: keep the positive half)
  const int N = 8192;
  kp::Psd psd(N);
  std::vector<kp::cf> c(d.size());
  double mean = 0;
  for (float v : d) mean += v;
  mean /= std::max<size_t>(1, d.size());
  for (size_t i = 0; i < d.size(); i++) c[i] = kp::cf(d[i] - static_cast<float>(mean), 0);
  psd.add(c.data(), c.size());
  const std::vector<float> db = psd.db();  // fftshifted: bin N/2 = 0 Hz
  const double bin = fd / N;
  std::printf("\nbaseband spectrum (dB, relative to the 0.5-1 MHz video level), demod rate %.1f MS/s:\n", fd / 1e6);
  double ref = 0;
  int rn = 0;
  for (int k = 0; k < N / 2; k++) {
    const double hz = k * bin;
    if (hz >= 0.5e6 && hz < 1e6) ref += db[N / 2 + k], rn++;
  }
  ref /= std::max(1, rn);
  for (double lo = 0; lo + 0.25e6 <= fd / 2 + 1; lo += 0.25e6) {
    double mx = -300;
    for (int k = static_cast<int>(lo / bin); k < static_cast<int>((lo + 0.25e6) / bin) && k < N / 2; k++)
      mx = std::max<double>(mx, db[N / 2 + k]);
    const int bar = std::max(0, static_cast<int>((mx - ref + 60) / 2));
    std::printf("  %5.2f MHz %6.1f %s\n", lo / 1e6, mx - ref, std::string(std::min(bar, 60), '#').c_str());
  }
  std::printf("\nnarrow tones (a bin >= 10 dB over the 0.2 MHz around it):\n");
  for (int k = 8; k < N / 2 - 8; k++) {
    const float v = db[N / 2 + k];
    double s = 0;
    int m = 0;
    for (int j = -int(0.1e6 / bin); j <= int(0.1e6 / bin); j++)
      if (std::abs(j) > 2 && k + j > 0 && k + j < N / 2) s += db[N / 2 + k + j], m++;
    const double around = s / std::max(1, m);
    if (v - around >= 10 && v >= db[N / 2 + k - 1] && v >= db[N / 2 + k + 1])
      std::printf("  %6.3f MHz  %+6.1f dB vs video  (+%.1f over its surroundings)\n", k * bin / 1e6, v - ref, v - around);
  }
  return 0;
}
