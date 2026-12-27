// usb_speedtest: how fast each RTL8812BU's USB port really is, measured the way Play League uses it.
// Streams every adapter (alone, then all together) and reports, once a second and as a summary:
//   MB/s actually received over USB, % of the samples the chip sent that arrived (100% = the port keeps up),
//   stream restarts and the last USB fault. No quad needed: the radio streams with or without a signal.
//
//   usb_speedtest [--seconds 20] [--rate 20|40|both] [--freq 5806] [-v]
//     20 MS/s is what Play League uses (~160 MB/s per adapter); 40 MS/s (~320 MB/s) is a harder test.
//     Close Play League first: it holds the adapters.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "adapters.h"
#include "log.h"
#include "radio.h"

namespace {

constexpr double kBankSamples = 8192;  // one chip bank, every rate

double jnum(const std::string &j, const char *key, double def = 0) {
  const std::string k = std::string("\"") + key + "\":";
  const size_t p = j.find(k);
  return p == std::string::npos ? def : std::strtod(j.c_str() + p + k.size(), nullptr);
}

std::string jstr(const std::string &j, const char *key) {
  const std::string k = std::string("\"") + key + "\":\"";
  const size_t p = j.find(k);
  if (p == std::string::npos) return "";
  const size_t e = j.find('"', p + k.size());
  return j.substr(p + k.size(), e == std::string::npos ? std::string::npos : e - p - k.size());
}

struct Rx {
  arx::AdapterInfo a;
  std::unique_ptr<kp::Radio> radio;
};

struct Row {
  std::string phase, id;
  bool usb3 = false;
  int rate = 20;
  double mbps = 0, pct = 0, worst_pct = 100;
  uint64_t restarts = 0;
  std::string fault;
};

std::vector<Row> run(const std::string &phase, const std::vector<arx::AdapterInfo> &use, int rate, double mhz, double secs) {
  std::printf("\n=== %s: %zu adapter(s) at %d MS/s for %.0f s ===\n", phase.c_str(), use.size(), rate, secs);
  std::vector<std::unique_ptr<Rx>> rx;
  for (const auto &a : use) {
    auto r = std::make_unique<Rx>();
    r->a = a;
    r->radio = std::make_unique<kp::Radio>([](const kp::Frame &) {});
    const auto t0 = std::chrono::steady_clock::now();
    std::printf("adapter %s: starting (takes ~10 s)...\n", a.id().c_str());
    std::fflush(stdout);
    try {
      r->radio->open(a.bus, a.port);
    } catch (const std::exception &e) {
      std::printf("adapter %s: could not open: %s\n", a.id().c_str(), e.what());
      continue;
    }
    r->radio->set_gain(30);
    r->radio->set_watch_rate(rate == 40 ? 1 : 2);
    r->radio->watch(mhz * 1e6);
    std::printf("adapter %s: USB %s, open in %.1f s\n", a.id().c_str(), r->radio->superspeed() ? "3" : "2",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    rx.push_back(std::move(r));
  }
  std::vector<Row> rows;
  if (rx.empty()) return rows;
  std::this_thread::sleep_for(std::chrono::seconds(3));  // settle: the first banks of a run can be late

  const size_t n = rx.size();
  std::vector<double> b0(n), k0(n), r0(n), pb(n), pk(n);
  rows.resize(n);
  for (size_t i = 0; i < n; i++) {
    const std::string j = rx[i]->radio->status_json();
    b0[i] = pb[i] = jnum(j, "bytes");
    k0[i] = pk[i] = jnum(j, "banks");
    r0[i] = jnum(j, "restarts");
    rows[i].phase = phase;
    rows[i].id = rx[i]->a.id();
    rows[i].usb3 = rx[i]->radio->superspeed();
    rows[i].rate = rate;
  }
  double fs = rate * 1e6;
  const auto t0 = std::chrono::steady_clock::now();
  for (int s = 1; s <= static_cast<int>(secs); s++) {
    std::this_thread::sleep_until(t0 + std::chrono::seconds(s));
    std::printf("%3ds", s);
    for (size_t i = 0; i < n; i++) {
      const std::string j = rx[i]->radio->status_json();
      const double bytes = jnum(j, "bytes"), banks = jnum(j, "banks");
      if (jnum(j, "fs") > 0) fs = jnum(j, "fs");
      const double mb = (bytes - pb[i]) / 1e6, pct = (banks - pk[i]) * kBankSamples / fs * 100;
      pb[i] = bytes, pk[i] = banks;
      if (s > 1) rows[i].worst_pct = std::min(rows[i].worst_pct, pct);
      std::printf("  | %s %6.1f MB/s %5.1f%% rst %llu", rows[i].id.c_str(), mb, pct,
                  static_cast<unsigned long long>(jnum(j, "restarts") - r0[i]));
    }
    std::printf("\n");
    std::fflush(stdout);
  }
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  for (size_t i = 0; i < n; i++) {
    const std::string j = rx[i]->radio->status_json();
    rows[i].mbps = (jnum(j, "bytes") - b0[i]) / 1e6 / wall;
    rows[i].pct = (jnum(j, "banks") - k0[i]) * kBankSamples / fs / wall * 100;
    rows[i].restarts = static_cast<uint64_t>(jnum(j, "restarts") - r0[i]);
    rows[i].fault = jstr(j, "last_fault");
  }
  for (auto &r : rx) r->radio->close();
  return rows;
}

}  // namespace

int main(int argc, char **argv) {
  double secs = 20, mhz = 5806;
  std::vector<int> rates = {20};
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--seconds" && i + 1 < argc) secs = std::max(3.0, std::atof(argv[++i]));
    else if (k == "--freq" && i + 1 < argc) mhz = std::atof(argv[++i]);
    else if (k == "--rate" && i + 1 < argc) {
      const std::string v = argv[++i];
      rates = v == "40" ? std::vector<int>{40} : v == "both" ? std::vector<int>{20, 40} : std::vector<int>{20};
    } else if (k == "-v") kp::set_log_debug(true);
    else {
      std::fprintf(stderr, "usage: usb_speedtest [--seconds 20] [--rate 20|40|both] [--freq 5806] [-v]\n");
      return 2;
    }
  }
  std::string log;
  if (arx::request_usb3_all(&log) > 0) {
    std::printf("asked adapters on USB 2 to switch to USB 3; waiting for them to come back...\n%s", log.c_str());
    std::this_thread::sleep_for(std::chrono::seconds(6));
  }
  const auto list = arx::list_adapters();
  std::printf("adapters found: %zu\n", list.size());
  for (const auto &a : list)
    std::printf("  %s  %s  %s\n", a.id().c_str(), a.superspeed ? "USB 3 (5 Gbps link)" : "USB 2 (480 Mbps link: too slow)", a.name.c_str());
  if (list.empty()) {
    std::printf("No RTL8812BU found. Plugged in? Is Play League still running (it holds them)?\n");
    return 1;
  }

  std::vector<Row> all;
  for (int rate : rates) {
    for (const auto &a : list) {
      auto r = run("alone " + a.id(), {a}, rate, mhz, secs);
      all.insert(all.end(), r.begin(), r.end());
    }
    if (list.size() > 1) {
      auto r = run("all together", list, rate, mhz, secs);
      all.insert(all.end(), r.begin(), r.end());
    }
  }

  std::printf("\n================ SUMMARY ================\n");
  std::printf("%-16s %-8s %-5s %5s %9s %9s %9s %5s  %s\n", "test", "adapter", "link", "MS/s", "MB/s", "received", "worst 1s", "rst", "verdict");
  for (const auto &r : all) {
    const bool ok = r.usb3 && r.pct >= 99.5 && r.restarts == 0;
    const bool marginal = !ok && r.usb3 && r.pct >= 97 && r.restarts <= 1;
    std::printf("%-16s %-8s %-5s %5d %9.1f %8.1f%% %8.1f%% %5llu  %s%s%s\n", r.phase.c_str(), r.id.c_str(), r.usb3 ? "USB 3" : "USB 2",
                r.rate, r.mbps, r.pct, r.worst_pct, static_cast<unsigned long long>(r.restarts),
                ok ? "OK" : marginal ? "MARGINAL" : "TOO SLOW", r.fault.empty() ? "" : "  last fault: ", r.fault.c_str());
  }
  std::printf("(received = share of the chip's samples that reached the PC; 100%% = the port keeps up.\n"
              " USB 3 carries ~400 MB/s in practice, USB 2 ~40 MB/s; Play League needs ~160 MB/s per adapter at 20 MS/s.)\n");
  return 0;
}
