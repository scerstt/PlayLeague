#include "rh_client.h"
#include "perf.h"

#include "net.h"

#include <chrono>
#include <cstring>
#include <random>

namespace arx {

namespace {
double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string b64(const std::string &in) {
  static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8) | uint8_t(in[i + 2]);
    o += t[v >> 18], o += t[(v >> 12) & 63], o += t[(v >> 6) & 63], o += t[v & 63];
  }
  if (i + 1 == in.size()) {
    const uint32_t v = uint8_t(in[i]) << 16;
    o += t[v >> 18], o += t[(v >> 12) & 63], o += "==";
  } else if (i + 2 == in.size()) {
    const uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8);
    o += t[v >> 18], o += t[(v >> 12) & 63], o += t[(v >> 6) & 63], o += '=';
  }
  return o;
}

bool send_all(SOCKET s, const char *p, size_t n) {
  while (n) {
    const int k = ::send(s, p, static_cast<int>(n), 0);
    if (k <= 0) return false;
    p += k;
    n -= static_cast<size_t>(k);
  }
  return true;
}

// one masked text frame (client -> server)
bool ws_send_text(SOCKET s, const std::string &t, std::mt19937 &rng) {
  std::string f;
  f += char(0x81);
  const uint64_t n = t.size();
  if (n < 126) f += char(0x80 | n);
  else if (n < 65536) f += char(0x80 | 126), f += char(n >> 8), f += char(n & 255);
  else {
    f += char(0x80 | 127);
    for (int i = 7; i >= 0; i--) f += char((n >> (8 * i)) & 255);
  }
  char mask[4];
  for (char &m : mask) m = char(rng() & 255);
  f.append(mask, 4);
  for (size_t i = 0; i < t.size(); i++) f += char(t[i] ^ mask[i % 4]);
  return send_all(s, f.data(), f.size());
}
}  // namespace

RhClient::~RhClient() { stop(); }

void RhClient::start(const std::string &url, const std::string &user, const std::string &pass) {
  stop();
  _sim_nodes = 0;
  if (url == "sim" || url.compare(0, 4, "sim:") == 0) {  // the simulated RotorHazard
    _sim_nodes = url.size() > 4 ? std::max(1, std::min(8, std::atoi(url.c_str() + 4))) : 8;
    {
      std::lock_guard<std::mutex> l(_m);
      _in.clear();
      _out.clear();
    }
    set_status("connecting");
    _run = true;
    _t = std::thread([this] { loop_sim(); });
    return;
  }
  std::string u = url;
  for (const char *p : {"http://", "https://", "ws://"})
    if (u.compare(0, std::strlen(p), p) == 0) u = u.substr(std::strlen(p));
  u = u.substr(0, u.find('/'));
  const size_t c = u.rfind(':');
  _host = c == std::string::npos ? u : u.substr(0, c);
  _port = c == std::string::npos ? 5000 : std::atoi(u.c_str() + c + 1);
  if (_port <= 0 || _port > 65535) _port = 5000;
  _auth = user.empty() ? "" : b64(user + ":" + pass);
  {
    std::lock_guard<std::mutex> l(_m);
    _in.clear();
    _out.clear();
  }
  set_status("connecting");
  _run = true;
  _t = std::thread([this] { loop(); });
}

void RhClient::stop() {
  _run = false;
  if (_t.joinable()) _t.join();
  _connected = false;
  set_status("off");
}

void RhClient::emit(const std::string &name, const std::string &json) {
  std::lock_guard<std::mutex> l(_m);
  _out.push_back("42[\"" + name + "\"" + (json.empty() ? "" : "," + json) + "]");
}

std::vector<RhClient::Event> RhClient::take() {
  std::lock_guard<std::mutex> l(_m);
  std::vector<Event> v(_in.begin(), _in.end());
  _in.clear();
  return v;
}

std::string RhClient::status() {
  std::lock_guard<std::mutex> l(_m);
  return _status;
}
void RhClient::set_status(const std::string &s) {
  std::lock_guard<std::mutex> l(_m);
  _status = s;
}

void RhClient::loop() {
  arx::perf::name_thread("RotorHazard");
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  std::mt19937 rng(std::random_device{}());
  while (_run) {
    // ---- connect
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    SOCKET s = INVALID_SOCKET;
    if (getaddrinfo(_host.c_str(), std::to_string(_port).c_str(), &hints, &res) == 0) {
      for (addrinfo *a = res; a && s == INVALID_SOCKET; a = a->ai_next) {
        s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);  // connect with a timeout
        ::connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen));
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        timeval tv{3, 0};
        int err = 0;
        socklen_t el = sizeof err;
        if (select(static_cast<int>(s) + 1, nullptr, &w, nullptr, &tv) <= 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&err), &el) || err) {
          closesocket(s);
          s = INVALID_SOCKET;
          continue;
        }
        nb = 0;
        ioctlsocket(s, FIONBIO, &nb);
      }
      freeaddrinfo(res);
    }
    if (s == INVALID_SOCKET) {
      set_status("not reachable: is RotorHazard running at " + _host + ":" + std::to_string(_port) + "?");
      for (int i = 0; i < 50 && _run; i++) Sleep(100);
      continue;
    }
    // ---- WebSocket upgrade (Engine.IO v4)
    std::string key;
    for (int i = 0; i < 16; i++) key += char(rng() & 255);
    std::string req = "GET /socket.io/?EIO=4&transport=websocket HTTP/1.1\r\nHost: " + _host + ":" + std::to_string(_port) +
                      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + b64(key) + "\r\n";
    if (!_auth.empty()) req += "Authorization: Basic " + _auth + "\r\n";
    req += "\r\n";
    std::string buf;
    bool ok = send_all(s, req.data(), req.size());
    while (ok && buf.find("\r\n\r\n") == std::string::npos && buf.size() < 16384) {
      fd_set r;
      FD_ZERO(&r);
      FD_SET(s, &r);
      timeval tv{5, 0};
      char tmp[2048];
      const int k = select(static_cast<int>(s) + 1, &r, nullptr, nullptr, &tv) > 0 ? ::recv(s, tmp, sizeof tmp, 0) : 0;
      if (k <= 0) ok = false;
      else buf.append(tmp, static_cast<size_t>(k));
    }
    if (!ok || buf.compare(0, 12, "HTTP/1.1 101") != 0) {
      set_status(ok ? "refused the connection (" + buf.substr(0, buf.find("\r\n")) + ")" : "no answer from RotorHazard");
      closesocket(s);
      for (int i = 0; i < 50 && _run; i++) Sleep(100);
      continue;
    }
    buf.erase(0, buf.find("\r\n\r\n") + 4);
    set_status("connecting");
    // ---- frames
    std::string msg;  // a text message being reassembled
    double last_rx = steady_s();
    while (_run) {
      std::deque<std::string> out;
      {
        std::lock_guard<std::mutex> l(_m);
        if (_connected) out.swap(_out);
      }
      bool alive = true;
      for (const std::string &o : out) alive = alive && ws_send_text(s, o, rng);
      if (!alive) break;
      fd_set r;
      FD_ZERO(&r);
      FD_SET(s, &r);
      timeval tv{0, 50000};
      if (select(static_cast<int>(s) + 1, &r, nullptr, nullptr, &tv) > 0) {
        char tmp[65536];
        const int k = ::recv(s, tmp, sizeof tmp, 0);
        if (k <= 0) break;
        buf.append(tmp, static_cast<size_t>(k));
        last_rx = steady_s();
      } else if (steady_s() - last_rx > 60) {
        break;  // nothing at all for a minute (RotorHazard pings every ~25 s): start again
      }
      // parse every complete frame in buf
      bool broken = false;
      while (buf.size() >= 2) {
        const uint8_t b0 = uint8_t(buf[0]), b1 = uint8_t(buf[1]);
        uint64_t n = b1 & 127;
        size_t off = 2;
        if (n == 126) {
          if (buf.size() < 4) break;
          n = (uint8_t(buf[2]) << 8) | uint8_t(buf[3]);
          off = 4;
        } else if (n == 127) {
          if (buf.size() < 10) break;
          n = 0;
          for (int i = 0; i < 8; i++) n = (n << 8) | uint8_t(buf[2 + i]);
          off = 10;
        }
        if (b1 & 0x80) off += 4;  // servers do not mask, but tolerate it
        if (buf.size() < off + n) break;
        std::string payload = buf.substr(off, n);
        if (b1 & 0x80)
          for (size_t i = 0; i < payload.size(); i++) payload[i] ^= buf[off - 4 + i % 4];
        buf.erase(0, off + n);
        const int op = b0 & 15;
        if (op == 8) {
          broken = true;
          break;
        }
        if (op == 9) {  // ping -> pong
          std::string f = std::string(1, char(0x8A)) + char(0x80) + "\0\0\0\0";
          f.resize(6);
          send_all(s, f.data(), f.size());
          continue;
        }
        if (op == 1 || op == 0) msg += payload;
        if (!(b0 & 0x80) || (op != 1 && op != 0)) continue;  // more fragments to come
        std::string m;
        m.swap(msg);
        // ---- Engine.IO / Socket.IO packets
        if (m.empty()) continue;
        if (m[0] == '0') {  // open -> connect to the "/" namespace
          ws_send_text(s, "40", rng);
        } else if (m[0] == '2') {  // ping -> pong
          ws_send_text(s, "3", rng);
        } else if (m.compare(0, 2, "40") == 0) {
          _connected = true;
          set_status("connected");
          std::lock_guard<std::mutex> l(_m);
          _in.push_back({"connect", "", steady_s()});
        } else if (m.compare(0, 2, "44") == 0) {
          set_status("refused: " + m.substr(2));
        } else if (m.compare(0, 2, "42") == 0) {
          size_t p = 2;
          while (p < m.size() && m[p] != '[') p++;  // an ack id may come first
          const size_t q1 = m.find('"', p), q2 = q1 == std::string::npos ? q1 : m.find('"', q1 + 1);
          if (q2 == std::string::npos) continue;
          Event ev{m.substr(q1 + 1, q2 - q1 - 1), "", steady_s()};
          size_t c = q2 + 1;
          while (c < m.size() && (m[c] == ',' || m[c] == ' ')) c++;
          if (c < m.size() && m.back() == ']') ev.payload = m.substr(c, m.size() - 1 - c);
          std::lock_guard<std::mutex> l(_m);
          _in.push_back(std::move(ev));
          while (_in.size() > 2000) _in.pop_front();
        }
      }
      if (broken) break;
    }
    closesocket(s);
    const bool was = _connected.exchange(false);
    if (_run) {
      set_status(was ? "disconnected: reconnecting" : status());
      std::lock_guard<std::mutex> l(_m);
      _in.push_back({"disconnect", "", steady_s()});
    }
    for (int i = 0; i < 30 && _run; i++) Sleep(100);
  }
  WSACleanup();
}

}  // namespace arx
