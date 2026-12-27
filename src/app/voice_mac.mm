// Voice on macOS: the same queue, repeat guard and settings as the Windows version (voice.cpp, SAPI), spoken
// with AVSpeechSynthesizer (the system voices, including any downloaded in System Settings > Accessibility >
// Spoken Content) and tones played through AVAudioEngine. Built with ARC.
#include "voice.h"

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>

#include "log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace arx {
namespace {

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

NSString *ns(const std::string &s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

// A sine tone with soft edges through the audio engine; blocks for its length (or until `cut` says stop).
class TonePlayer {
public:
  TonePlayer() {
    _engine = [[AVAudioEngine alloc] init];
    _player = [[AVAudioPlayerNode alloc] init];
    _fmt = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:44100 channels:1];
    [_engine attachNode:_player];
    [_engine connect:_player to:_engine.mainMixerNode format:_fmt];
  }
  template <class Cut> void play(int hz, int ms, Cut cut) {
    NSError *e = nil;
    if (!_engine.isRunning && ![_engine startAndReturnError:&e]) {
      KP_LOGW("voice: audio output unavailable: %s", e ? e.localizedDescription.UTF8String : "?");
      return;
    }
    const AVAudioFrameCount n = static_cast<AVAudioFrameCount>(44100LL * ms / 1000);
    AVAudioPCMBuffer *b = [[AVAudioPCMBuffer alloc] initWithPCMFormat:_fmt frameCapacity:n];
    b.frameLength = n;
    float *p = b.floatChannelData[0];
    const int ramp = 44100 / 200;  // 5 ms fade in/out: no clicks
    for (AVAudioFrameCount i = 0; i < n; i++) {
      const double env = std::min({1.0, i / static_cast<double>(ramp), (n - i) / static_cast<double>(ramp)});
      p[i] = static_cast<float>(0.37 * env * std::sin(2 * M_PI * hz * i / 44100.0));
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [_player scheduleBuffer:b completionHandler:^{
      dispatch_semaphore_signal(done);
    }];
    [_player play];
    while (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC)) != 0)
      if (cut()) {
        [_player stop];
        break;
      }
  }

private:
  AVAudioEngine *_engine;
  AVAudioPlayerNode *_player;
  AVAudioFormat *_fmt;
};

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
  if (!enabled)  // tones (the start signal) stay; speech goes
    for (auto it = _q.begin(); it != _q.end();) it = it->text.empty() ? it + 1 : _q.erase(it);
}

std::vector<Voice::Info> Voice::voices() {
  std::lock_guard<std::mutex> l(_m);
  return _voices;
}

void Voice::run() {
  @autoreleasepool {
    AVSpeechSynthesizer *synth = [[AVSpeechSynthesizer alloc] init];
    TonePlayer tones;
    {
      // every installed voice, English first, then by name; "Daniel (en-GB)"
      NSArray<AVSpeechSynthesisVoice *> *all = [[AVSpeechSynthesisVoice speechVoices]
          sortedArrayUsingComparator:^NSComparisonResult(AVSpeechSynthesisVoice *a, AVSpeechSynthesisVoice *b) {
            const BOOL ea = [a.language hasPrefix:@"en"], eb = [b.language hasPrefix:@"en"];
            if (ea != eb) return ea ? NSOrderedAscending : NSOrderedDescending;
            return [a.name compare:b.name];
          }];
      std::vector<Info> list;
      for (AVSpeechSynthesisVoice *v in all) {
        NSString *q = v.quality == AVSpeechSynthesisVoiceQualityPremium ? @", premium"
                      : v.quality == AVSpeechSynthesisVoiceQualityEnhanced ? @", enhanced" : @"";
        list.push_back({v.identifier.UTF8String, [NSString stringWithFormat:@"%@ (%@%@)", v.name, v.language, q].UTF8String});
      }
      std::lock_guard<std::mutex> l(_m);
      _voices = std::move(list);
    }
    AVSpeechSynthesisVoice *voice = nil;
    float volume = 1, rate = AVSpeechUtteranceDefaultSpeechRate, pitch = 1;
    for (;;) {
      Item it;
      {
        std::unique_lock<std::mutex> l(_m);
        _cv.wait(l, [&] { return _stop || !_q.empty() || _purge; });
        if (_stop) break;
        if (_purge) {
          _purge = false;
          [synth stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
        }
        if (_q.empty()) continue;
        it = _q.front();
        _q.pop_front();
        if (_voice_dirty) {
          voice = _voice_id.empty() ? nil : [AVSpeechSynthesisVoice voiceWithIdentifier:ns(_voice_id)];
          if (!_voice_id.empty() && !voice) KP_LOGW("voice: %s is not installed; using the default voice", _voice_id.c_str());
          _voice_dirty = false;
        }
        if (_dirty) {
          volume = _volume / 100.0f;
          // Settings' speed steps (-2 slow .. 4 very fast) around the system's normal rate
          rate = std::clamp(AVSpeechUtteranceDefaultSpeechRate + _rate * 0.05f, AVSpeechUtteranceMinimumSpeechRate,
                            AVSpeechUtteranceMaximumSpeechRate);
          pitch = std::clamp(static_cast<float>(std::pow(2.0, _pitch / 20.0)), 0.5f, 2.0f);
          _dirty = false;
        }
      }
      auto cut = [this] {
        std::lock_guard<std::mutex> l(_m);
        return _purge || _stop;
      };
      if (it.text.empty()) {
        tones.play(it.hz, it.ms, cut);
        continue;
      }
      @autoreleasepool {
        AVSpeechUtterance *u = [AVSpeechUtterance speechUtteranceWithString:ns(it.text)];
        if (voice) u.voice = voice;
        u.volume = volume;
        u.rate = rate;
        u.pitchMultiplier = pitch;
        [synth speakUtterance:u];
        // wait until it starts (up to 1 s), then until it ends or is cut
        const double t0 = steady_s();
        while (!synth.isSpeaking && steady_s() - t0 < 1.0 && !cut()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        while (synth.isSpeaking) {
          if (cut()) {
            [synth stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
            break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
      }
    }
    [synth stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
  }
}

}  // namespace arx
