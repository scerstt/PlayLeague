// dvr_test: the DVR's encoder (src/dvr/h264_file.cpp) on a recording: decode it like the app, encode every
// picture to an H.264 MP4, then open the MP4 again with Media Foundation and count what is in it.
//
//   dvr_test REC.cs16 OUT.mp4 [--bitrate 3000000] [--seconds 10] [--baseline]
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "h264_file.h"
#include "video.h"

static double json_number(const std::string &txt, const char *key, double def) {
  const std::string k = std::string("\"") + key + "\"";
  size_t p = txt.find(k);
  if (p == std::string::npos) return def;
  p = txt.find(':', p);
  return p == std::string::npos ? def : std::strtod(txt.c_str() + p + 1, nullptr);
}

int main(int argc, char **argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: dvr_test REC.cs16 OUT.mp4 [--bitrate 3000000] [--seconds 10] [--baseline]\n");
    return 2;
  }
  const std::string path = argv[1], outp = argv[2];
  int bitrate = 3000000, seconds = 0;
  bool high = true;
  for (int i = 3; i < argc; i++)
    if (std::string(argv[i]) == "--bitrate" && i + 1 < argc) bitrate = std::atoi(argv[++i]);
    else if (std::string(argv[i]) == "--seconds" && i + 1 < argc) seconds = std::atoi(argv[++i]);
    else if (std::string(argv[i]) == "--baseline") high = false;
  std::ifstream jf(path.substr(0, path.size() - 5) + ".json");
  std::stringstream js;
  js << jf.rdbuf();
  const double fs = json_number(js.str(), "sample_rate", 20e6), shift = json_number(js.str(), "shift_hz", 0);
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return 1;
  std::vector<std::complex<float>> x;
  std::vector<int16_t> buf(1 << 16);
  size_t got;
  while ((got = std::fread(buf.data(), 4, buf.size() / 2, f)) > 0)
    for (size_t i = 0; i < got; i++) x.emplace_back(buf[2 * i] / 16.f, buf[2 * i + 1] / 16.f);
  std::fclose(f);

  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (!arx::H264File::startup()) { std::fprintf(stderr, "Media Foundation did not start\n"); return 1; }
  arx::H264File mp4;
  std::wstring wout(outp.begin(), outp.end());
  bool opened = false;
  std::vector<uint8_t> bgrx;
  double enc_s = 0;
  std::vector<std::vector<uint8_t>> pics;  // every picture, to go round again (--seconds) and to compare the file with
  kp::FrontEnd fe(fs, shift, [&](const kp::Frame &fr) {
    if (!opened) {
      arx::H264File::Format fmt;
      fmt.width = fr.width, fmt.height = fr.height, fmt.bitrate = bitrate, fmt.high = high;
      if (fr.height == 576) fmt.par_num = 16, fmt.par_den = 15, fmt.fps_num = 50, fmt.fps_den = 1;
      if (!mp4.open(wout, fmt)) { std::fprintf(stderr, "open: %s\n", mp4.error().c_str()); std::exit(1); }
      opened = true;
    }
    const size_t px = static_cast<size_t>(fr.width) * fr.height;
    bgrx.resize(px * 4);
    for (size_t i = 0; i < px; i++) {  // the decoder's R, G, B, x -> B, G, R, x
      bgrx[i * 4] = fr.data[i * 4 + 2];
      bgrx[i * 4 + 1] = fr.data[i * 4 + 1];
      bgrx[i * 4 + 2] = fr.data[i * 4];
      bgrx[i * 4 + 3] = 0;
    }
    const auto t0 = std::chrono::steady_clock::now();
    if (!mp4.write(bgrx.data(), static_cast<int64_t>(mp4.frames()) * 10000000LL * 1001 / 60000))
      std::fprintf(stderr, "write: %s\n", mp4.error().c_str());
    enc_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    pics.push_back(bgrx);
  });
  std::vector<float> d;
  for (size_t i = 0; i < x.size(); i += 8192) {
    fe.demod(x.data() + i, std::min<size_t>(8192, x.size() - i), d);
    fe.decode(d.data(), d.size());
  }
  // forwards and backwards over the pictures until the file is --seconds long (rate control needs a few seconds)
  const size_t np = pics.size();
  auto pic_of = [&](size_t k) { const size_t c = np > 1 ? 2 * np - 2 : 1; k %= c; return k < np ? k : c - k; };
  while (np && mp4.frames() < static_cast<uint64_t>(seconds) * 60) {
    const uint64_t k = mp4.frames();
    if (!mp4.write(pics[pic_of(k)].data(), static_cast<int64_t>(k) * 10000000LL * 1001 / 60000)) break;
  }
  const uint64_t written = mp4.frames();
  mp4.close();
  std::printf("encoded %llu pictures, %.2f ms each\n", static_cast<unsigned long long>(written), written ? enc_s * 1000 / written : 0);

  // read it back
  IMFSourceReader *r = nullptr;
  HRESULT hr = MFCreateSourceReaderFromURL(wout.c_str(), nullptr, &r);
  if (FAILED(hr)) { std::printf("read back: cannot open (0x%08lx)\n", static_cast<unsigned long>(hr)); return 1; }
  IMFMediaType *t = nullptr;
  UINT32 w = 0, h = 0, pn = 0, pd = 0;
  GUID sub{};
  if (SUCCEEDED(r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &t))) {
    MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, &pn, &pd);
    t->GetGUID(MF_MT_SUBTYPE, &sub);
    t->Release();
  }
  // brightness of the file's pictures against the ones that went in (after the first second)
  IMFMediaType *nv = nullptr;
  if (SUCCEEDED(MFCreateMediaType(&nv))) {
    nv->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    nv->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, nv);
    nv->Release();
  }
  UINT32 cw = w, ch = h;
  if (SUCCEEDED(r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &t))) {
    MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &cw, &ch);
    t->Release();
  }
  double se = 0;
  uint64_t sn = 0;
  int n = 0;
  LONGLONG last = 0;
  for (;;) {
    DWORD flags = 0;
    LONGLONG ts = 0;
    IMFSample *s = nullptr;
    if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &s))) break;
    if (s) {
      IMFMediaBuffer *mb = nullptr;
      BYTE *p = nullptr;
      DWORD len = 0;
      if (n >= 60 && np && SUCCEEDED(s->ConvertToContiguousBuffer(&mb)) && SUCCEEDED(mb->Lock(&p, nullptr, &len))) {
        const uint8_t *q = pics[pic_of(static_cast<size_t>(n))].data();
        if (len >= cw * h)
          for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
            const double y = 16 + (q[i * 4 + 2] * 65.481 + q[i * 4 + 1] * 128.553 + q[i * 4] * 24.966) / 255;
            const double e = y - p[i / w * cw + i % w];
            se += e * e, sn++;
          }
        mb->Unlock();
      }
      if (mb) mb->Release();
      n++;
      last = ts;
      s->Release();
    }
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
  }
  r->Release();
  FILE *o = _wfopen(wout.c_str(), L"rb");
  long size = 0;
  if (o) { std::fseek(o, 0, SEEK_END); size = std::ftell(o); std::fclose(o); }
  std::printf("read back: %s %ux%u, pixel aspect %u:%u, %d pictures, %.2f s, %.1f MB (%.2f GB per hour)\n",
              sub == MFVideoFormat_H264 ? "H.264" : "not H.264", w, h, pn, pd, n, last / 1e7, size / 1e6,
              last > 0 ? size / 1e9 / (last / 1e7) * 3600 : 0);
  if (sn) std::printf("brightness PSNR %.1f dB\n", 10 * std::log10(219.0 * 219.0 / (se / sn)));
  arx::H264File::shutdown();
  return n > 0 ? 0 : 1;
}
