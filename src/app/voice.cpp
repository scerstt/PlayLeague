#include "voice.h"

#include <windows.h>
#include <sapi.h>

#include "log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace arx {
namespace {

std::wstring widen(const std::string &s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string narrow(const wchar_t *w) {
  if (!w || !*w) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? n - 1 : 0, '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// <, >, & and quotes for SAPI's XML (used to set the pitch)
std::wstring xml_escape(const std::wstring &w) {
  std::wstring o;
  for (wchar_t c : w) {
    if (c == L'<') o += L"&lt;";
    else if (c == L'>') o += L"&gt;";
    else if (c == L'&') o += L"&amp;";
    else if (c == L'"') o += L"&quot;";
    else o += c;
  }
  return o;
}

// The voices of one SAPI token category, appended to `out` (skipping names already there).
void enum_voices(const wchar_t *category, std::vector<Voice::Info> &out) {
  ISpObjectTokenCategory *cat = nullptr;
  if (FAILED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, IID_ISpObjectTokenCategory,
                              reinterpret_cast<void **>(&cat))))
    return;
  IEnumSpObjectTokens *en = nullptr;
  if (SUCCEEDED(cat->SetId(category, FALSE)) && SUCCEEDED(cat->EnumTokens(nullptr, nullptr, &en)) && en) {
    ISpObjectToken *t = nullptr;
    while (en->Next(1, &t, nullptr) == S_OK && t) {
      WCHAR *id = nullptr, *name = nullptr;
      if (SUCCEEDED(t->GetId(&id)) && SUCCEEDED(t->GetStringValue(nullptr, &name))) {
        Voice::Info v{narrow(id), narrow(name)};
        if (!v.name.empty() && std::none_of(out.begin(), out.end(), [&](const Voice::Info &x) { return x.name == v.name; }))
          out.push_back(v);
      }
      if (id) CoTaskMemFree(id);
      if (name) CoTaskMemFree(name);
      t->Release();
      t = nullptr;
    }
    en->Release();
  }
  cat->Release();
}

// The voice with this token id; nullptr if it is gone (Windows' default is used then)
ISpObjectToken *voice_token(const std::string &id) {
  if (id.empty()) return nullptr;
  ISpObjectToken *t = nullptr;
  if (FAILED(CoCreateInstance(CLSID_SpObjectToken, nullptr, CLSCTX_ALL, IID_ISpObjectToken, reinterpret_cast<void **>(&t))))
    return nullptr;
  const std::wstring w = widen(id);
  if (FAILED(t->SetId(nullptr, w.c_str(), FALSE))) {
    t->Release();
    return nullptr;
  }
  return t;
}

// A sine tone with soft edges, played through the default output (waveOut, blocking for its length).
void play_tone(int hz, int ms) {
  constexpr int kRate = 44100;
  const int n = kRate * ms / 1000;
  std::vector<int16_t> pcm(n);
  const int ramp = kRate / 200;  // 5 ms fade in/out: no clicks
  for (int i = 0; i < n; i++) {
    const double env = std::min({1.0, i / static_cast<double>(ramp), (n - i) / static_cast<double>(ramp)});
    pcm[i] = static_cast<int16_t>(12000 * env * std::sin(2 * M_PI * hz * i / kRate));
  }
  WAVEFORMATEX wf{};
  wf.wFormatTag = WAVE_FORMAT_PCM;
  wf.nChannels = 1;
  wf.nSamplesPerSec = kRate;
  wf.wBitsPerSample = 16;
  wf.nBlockAlign = 2;
  wf.nAvgBytesPerSec = kRate * 2;
  HWAVEOUT wo = nullptr;
  if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return;
  WAVEHDR h{};
  h.lpData = reinterpret_cast<LPSTR>(pcm.data());
  h.dwBufferLength = static_cast<DWORD>(pcm.size() * 2);
  waveOutPrepareHeader(wo, &h, sizeof h);
  waveOutWrite(wo, &h, sizeof h);
  while (!(h.dwFlags & WHDR_DONE)) Sleep(5);
  waveOutUnprepareHeader(wo, &h, sizeof h);
  waveOutClose(wo);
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
  if (voice_id != _voice_id) {
    _voice_id = voice_id;
    _voice_dirty = true;
  }
  _dirty = true;
  if (!enabled) {
    // tones (the start signal) stay; speech goes
    for (auto it = _q.begin(); it != _q.end();) it = it->text.empty() ? it + 1 : _q.erase(it);
  }
}

std::vector<Voice::Info> Voice::voices() {
  std::lock_guard<std::mutex> l(_m);
  return _voices;
}

void Voice::run() {
  // this thread's own COM apartment (never the main thread's: WebView2 needs that one single-threaded)
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ISpVoice *v = nullptr;
  const HRESULT hr = CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, reinterpret_cast<void **>(&v));
  if (FAILED(hr)) KP_LOGW("voice: Windows speech unavailable (0x%08lx); tones only", static_cast<unsigned long>(hr));
  {
    std::vector<Info> list;
    enum_voices(SPCAT_VOICES, list);
    // Windows 10/11's newer voices live in their own category; SAPI 5 can speak most of them too
    enum_voices(L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices", list);
    std::lock_guard<std::mutex> l(_m);
    _voices = std::move(list);
  }
  int pitch = 0;
  for (;;) {
    Item it;
    {
      std::unique_lock<std::mutex> l(_m);
      _cv.wait(l, [&] { return _stop || !_q.empty() || _purge; });
      if (_stop) break;
      if (_purge) {
        _purge = false;
        if (v) v->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
      }
      if (_q.empty()) continue;
      it = _q.front();
      _q.pop_front();
      if (v && _voice_dirty) {
        ISpObjectToken *t = voice_token(_voice_id);
        if (_voice_id.empty() || t) {
          if (FAILED(v->SetVoice(t))) KP_LOGW("voice: could not switch to %s", _voice_id.c_str());
        } else {
          KP_LOGW("voice: %s is not installed; using the default voice", _voice_id.c_str());
          v->SetVoice(nullptr);
        }
        if (t) t->Release();
        _voice_dirty = false;
      }
      if (v && _dirty) {
        v->SetVolume(static_cast<USHORT>(_volume));
        v->SetRate(_rate);
        _dirty = false;
      }
      pitch = _pitch;
    }
    if (it.text.empty()) {
      play_tone(it.hz, it.ms);
    } else if (v) {
      // asynchronous so a purge (tone_now / clear) can cut it; wait here until it finishes or is cut
      if (pitch) {
        const std::wstring x = L"<pitch absmiddle=\"" + std::to_wstring(pitch) + L"\">" + xml_escape(widen(it.text)) + L"</pitch>";
        v->Speak(x.c_str(), SPF_ASYNC | SPF_IS_XML, nullptr);
      } else {
        v->Speak(widen(it.text).c_str(), SPF_ASYNC | SPF_IS_NOT_XML, nullptr);
      }
      for (;;) {
        if (v->WaitUntilDone(50) == S_OK) break;
        std::lock_guard<std::mutex> l(_m);
        if (_purge || _stop) break;
      }
    }
  }
  if (v) v->Release();
  CoUninitialize();
}

}  // namespace arx
