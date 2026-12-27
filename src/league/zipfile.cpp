#include "zipfile.h"

#include <cstring>
#include <memory>

namespace arx::zip {
namespace {

constexpr uint32_t kLocal = 0x04034b50, kCentral = 0x02014b50, kEnd = 0x06054b50, kEnd64 = 0x06064b50, kLoc64 = 0x07064b50;
constexpr uint64_t k32 = 0xFFFFFFFFu;

std::FILE *open_file(const std::filesystem::path &p, const char *mode) {
#ifdef _WIN32
  std::wstring m(mode, mode + std::strlen(mode));
  return _wfopen(p.c_str(), m.c_str());
#else
  return std::fopen(p.c_str(), mode);
#endif
}
bool seek(std::FILE *f, uint64_t at) {
#ifdef _WIN32
  return _fseeki64(f, static_cast<int64_t>(at), SEEK_SET) == 0;
#else
  return fseeko(f, static_cast<off_t>(at), SEEK_SET) == 0;
#endif
}
uint64_t file_len(std::FILE *f) {
#ifdef _WIN32
  _fseeki64(f, 0, SEEK_END);
  return static_cast<uint64_t>(_ftelli64(f));
#else
  fseeko(f, 0, SEEK_END);
  return static_cast<uint64_t>(ftello(f));
#endif
}
struct Closer {
  void operator()(std::FILE *f) const { if (f) std::fclose(f); }
};
using File = std::unique_ptr<std::FILE, Closer>;

void le(std::string &o, uint64_t v, int n) {
  for (int i = 0; i < n; i++) o += static_cast<char>((v >> (8 * i)) & 0xFF);
}
uint64_t rd(const unsigned char *p, int n) {
  uint64_t v = 0;
  for (int i = n - 1; i >= 0; i--) v = (v << 8) | p[i];
  return v;
}
// the DOS time and date fields: a fixed 2026-01-01 00:00 (the manifest carries the real time)
constexpr uint32_t kDosTime = 0, kDosDate = ((2026 - 1980) << 9) | (1 << 5) | 1;

bool name_ok(const std::string &n) {
  if (n.empty() || n.size() > 1024 || n[0] == '/' || n.find('\\') != std::string::npos || n.find(':') != std::string::npos) return false;
  size_t a = 0;  // no ".." part
  while (a <= n.size()) {
    size_t b = n.find('/', a);
    if (b == std::string::npos) b = n.size();
    if (n.compare(a, b - a, "..") == 0 && b - a == 2) return false;
    a = b + 1;
  }
  return true;
}

}  // namespace

uint32_t crc32(uint32_t crc, const void *p, size_t n) {
  static uint32_t table[256];
  static bool made = [] {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    return true;
  }();
  (void)made;
  const unsigned char *b = static_cast<const unsigned char *>(p);
  crc = ~crc;
  for (size_t i = 0; i < n; i++) crc = table[(crc ^ b[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

// ---------------------------------------------------------------- writing
Writer::~Writer() {
  if (_f) std::fclose(_f);
}
bool Writer::open(const std::filesystem::path &file, std::string &err) {
  _f = open_file(file, "wb");
  if (!_f) err = "cannot create the backup file";
  return _f != nullptr;
}
bool Writer::put(const void *p, size_t n) {
  if (n && std::fwrite(p, 1, n, _f) != n) return false;
  _pos += n;
  return true;
}
// local header: sizes known up front (Zip64 extra when 4 GiB or more); the CRC is patched in by end()
bool Writer::begin(const std::string &name, uint64_t size, std::string &err) {
  if (!_f || !name_ok(name)) {
    err = "bad entry name " + name;
    return false;
  }
  const bool z64 = size >= k32;
  Ent e;
  e.name = name, e.size = size, e.offset = _pos;
  std::string h;
  le(h, kLocal, 4), le(h, z64 ? 45 : 20, 2), le(h, 1 << 11, 2), le(h, 0, 2), le(h, kDosTime, 2), le(h, kDosDate, 2);
  le(h, 0, 4);  // CRC, patched
  le(h, z64 ? k32 : size, 4), le(h, z64 ? k32 : size, 4);
  le(h, name.size(), 2), le(h, z64 ? 20 : 0, 2);
  h += name;
  if (z64) le(h, 1, 2), le(h, 16, 2), le(h, size, 8), le(h, size, 8);
  if (!put(h.data(), h.size())) {
    err = "write failed (is the disk full?)";
    return false;
  }
  _ents.push_back(e);
  return true;
}
bool Writer::end(uint32_t crc, std::string &err) {
  Ent &e = _ents.back();
  e.crc = crc;
  std::string c;
  le(c, crc, 4);
  if (!seek(_f, e.offset + 14) || std::fwrite(c.data(), 1, 4, _f) != 4 || !seek(_f, _pos)) {
    err = "write failed";
    return false;
  }
  return true;
}
bool Writer::add_data(const std::string &name, const std::string &data, std::string &err) {
  if (!begin(name, data.size(), err)) return false;
  if (!put(data.data(), data.size())) {
    err = "write failed (is the disk full?)";
    return false;
  }
  return end(crc32(0, data.data(), data.size()), err);
}
bool Writer::add_file(const std::string &name, const std::filesystem::path &src, std::string &err) {
  File in(open_file(src, "rb"));
  if (!in) {
    err = "cannot read " + name;
    return false;
  }
  const uint64_t size = file_len(in.get());
  seek(in.get(), 0);
  if (!begin(name, size, err)) return false;
  std::vector<char> buf(1 << 20);
  uint32_t crc = 0;
  uint64_t left = size;
  while (left) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(left, buf.size()));
    const size_t got = std::fread(buf.data(), 1, want, in.get());
    if (got != want) {
      err = "cannot read " + name;
      return false;
    }
    if (!put(buf.data(), got)) {
      err = "write failed (is the disk full?)";
      return false;
    }
    crc = crc32(crc, buf.data(), got);
    left -= got;
  }
  return end(crc, err);
}
bool Writer::finish(std::string &err) {
  if (!_f) return false;
  const uint64_t cd = _pos;
  for (const Ent &e : _ents) {
    const bool zs = e.size >= k32, zo = e.offset >= k32;
    std::string x;  // the Zip64 extra: the fields that did not fit, in this order
    if (zs) le(x, e.size, 8), le(x, e.size, 8);
    if (zo) le(x, e.offset, 8);
    std::string extra;
    if (!x.empty()) le(extra, 1, 2), le(extra, x.size(), 2), extra += x;
    std::string h;
    le(h, kCentral, 4), le(h, 45, 2), le(h, zs || zo ? 45 : 20, 2), le(h, 1 << 11, 2), le(h, 0, 2);
    le(h, kDosTime, 2), le(h, kDosDate, 2), le(h, e.crc, 4);
    le(h, zs ? k32 : e.size, 4), le(h, zs ? k32 : e.size, 4);
    le(h, e.name.size(), 2), le(h, extra.size(), 2), le(h, 0, 2), le(h, 0, 2), le(h, 0, 2), le(h, 0, 4);
    le(h, zo ? k32 : e.offset, 4);
    h += e.name + extra;
    if (!put(h.data(), h.size())) {
      err = "write failed (is the disk full?)";
      return false;
    }
  }
  const uint64_t cd_size = _pos - cd, n = _ents.size();
  std::string t;
  const bool z64 = n >= 0xFFFF || cd >= k32 || cd_size >= k32 || _pos >= k32;
  if (z64) {
    const uint64_t at = _pos;
    le(t, kEnd64, 4), le(t, 44, 8), le(t, 45, 2), le(t, 45, 2), le(t, 0, 4), le(t, 0, 4);
    le(t, n, 8), le(t, n, 8), le(t, cd_size, 8), le(t, cd, 8);
    le(t, kLoc64, 4), le(t, 0, 4), le(t, at, 8), le(t, 1, 4);
  }
  le(t, kEnd, 4), le(t, 0, 2), le(t, 0, 2);
  le(t, z64 ? 0xFFFF : n, 2), le(t, z64 ? 0xFFFF : n, 2);
  le(t, z64 ? k32 : cd_size, 4), le(t, z64 ? k32 : cd, 4), le(t, 0, 2);
  const bool ok = put(t.data(), t.size()) && std::fflush(_f) == 0;
  const bool closed = std::fclose(_f) == 0;
  _f = nullptr;
  if (!ok || !closed) err = "write failed (is the disk full?)";
  return ok && closed;
}

// ---------------------------------------------------------------- reading
bool list(const std::filesystem::path &file, std::vector<Entry> &out, std::string &err) {
  out.clear();
  err = "not a Play League backup (not a zip file)";
  File f(open_file(file, "rb"));
  if (!f) {
    err = "cannot open the file";
    return false;
  }
  const uint64_t len = file_len(f.get());
  if (len < 22) return false;
  const uint64_t tail = std::min<uint64_t>(len, 65557);
  std::vector<unsigned char> b(static_cast<size_t>(tail));
  if (!seek(f.get(), len - tail) || std::fread(b.data(), 1, b.size(), f.get()) != b.size()) return false;
  int64_t e = -1;
  for (int64_t i = static_cast<int64_t>(tail) - 22; i >= 0; i--)
    if (rd(&b[static_cast<size_t>(i)], 4) == kEnd) {
      e = i;
      break;
    }
  if (e < 0) return false;
  const unsigned char *eo = &b[static_cast<size_t>(e)];
  uint64_t n = rd(eo + 10, 2), cd_size = rd(eo + 12, 4), cd = rd(eo + 16, 4);
  if (n == 0xFFFF || cd_size == k32 || cd == k32) {  // Zip64: the locator just before
    if (e < 20 || rd(eo - 20, 4) != kLoc64) return false;
    const uint64_t at = rd(eo - 12, 8);
    unsigned char z[56];
    if (!seek(f.get(), at) || std::fread(z, 1, 56, f.get()) != 56 || rd(z, 4) != kEnd64) return false;
    n = rd(z + 32, 8), cd_size = rd(z + 40, 8), cd = rd(z + 48, 8);
  }
  if (cd + cd_size > len || cd_size > (uint64_t{256} << 20)) return false;
  std::vector<unsigned char> c(static_cast<size_t>(cd_size));
  if (!seek(f.get(), cd) || (cd_size && std::fread(c.data(), 1, c.size(), f.get()) != c.size())) return false;
  size_t p = 0;
  for (uint64_t i = 0; i < n; i++) {
    if (p + 46 > c.size() || rd(&c[p], 4) != kCentral) return false;
    const unsigned char *h = &c[p];
    const unsigned flags = static_cast<unsigned>(rd(h + 8, 2)), method = static_cast<unsigned>(rd(h + 10, 2));
    const size_t nl = static_cast<size_t>(rd(h + 28, 2)), xl = static_cast<size_t>(rd(h + 30, 2)), cl = static_cast<size_t>(rd(h + 32, 2));
    if (p + 46 + nl + xl + cl > c.size()) return false;
    Entry en;
    en.crc = static_cast<uint32_t>(rd(h + 16, 4));
    uint64_t csize = rd(h + 20, 4), usize = rd(h + 24, 4), off = rd(h + 42, 4);
    en.name.assign(reinterpret_cast<const char *>(h + 46), nl);
    for (size_t x = 0; x + 4 <= xl;) {  // the Zip64 extra
      const unsigned char *xp = h + 46 + nl + x;
      const size_t id = static_cast<size_t>(rd(xp, 2)), sz = static_cast<size_t>(rd(xp + 2, 2));
      if (x + 4 + sz > xl) break;
      if (id == 1) {
        size_t q = 4;
        if (usize == k32 && q + 8 <= 4 + sz) usize = rd(xp + q, 8), q += 8;
        if (csize == k32 && q + 8 <= 4 + sz) csize = rd(xp + q, 8), q += 8;
        if (off == k32 && q + 8 <= 4 + sz) off = rd(xp + q, 8), q += 8;
      }
      x += 4 + sz;
    }
    p += 46 + nl + xl + cl;
    if (!en.name.empty() && en.name.back() == '/') continue;  // a folder
    if (method != 0 || (flags & 1) || csize != usize) {
      err = "the backup has compressed entries (was it re-zipped?): use the file Play League made";
      return false;
    }
    if (!name_ok(en.name)) {
      err = "the backup has a bad file name in it";
      return false;
    }
    en.size = usize, en.header = off;
    out.push_back(en);
  }
  err.clear();
  return true;
}

namespace {
// the start of an entry's data (after its local header), or false
bool data_at(std::FILE *f, const Entry &e, uint64_t &at) {
  unsigned char h[30];
  if (!seek(f, e.header) || std::fread(h, 1, 30, f) != 30 || rd(h, 4) != kLocal) return false;
  at = e.header + 30 + rd(h + 26, 2) + rd(h + 28, 2);
  return seek(f, at);
}
}  // namespace

bool extract(const std::filesystem::path &file, const Entry &e, const std::filesystem::path &to, std::string &err) {
  File f(open_file(file, "rb"));
  uint64_t at = 0;
  if (!f || !data_at(f.get(), e, at)) {
    err = "the backup is damaged (" + e.name + ")";
    return false;
  }
  File o(open_file(to, "wb"));
  if (!o) {
    err = "cannot write " + e.name;
    return false;
  }
  std::vector<char> buf(1 << 20);
  uint32_t crc = 0;
  for (uint64_t left = e.size; left;) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(left, buf.size()));
    if (std::fread(buf.data(), 1, want, f.get()) != want) {
      err = "the backup is cut short (" + e.name + ")";
      return false;
    }
    if (std::fwrite(buf.data(), 1, want, o.get()) != want) {
      err = "write failed (is the disk full?)";
      return false;
    }
    crc = crc32(crc, buf.data(), want);
    left -= want;
  }
  if (crc != e.crc) {
    err = "the backup is damaged (" + e.name + ": checksum)";
    return false;
  }
  if (std::fclose(o.release()) != 0) {
    err = "write failed (is the disk full?)";
    return false;
  }
  return true;
}

bool read(const std::filesystem::path &file, const Entry &e, std::string &out, std::string &err) {
  File f(open_file(file, "rb"));
  uint64_t at = 0;
  if (e.size > (uint64_t{64} << 20) || !f || !data_at(f.get(), e, at)) {
    err = "the backup is damaged (" + e.name + ")";
    return false;
  }
  out.resize(static_cast<size_t>(e.size));
  if (e.size && std::fread(out.data(), 1, out.size(), f.get()) != out.size()) {
    err = "the backup is cut short (" + e.name + ")";
    return false;
  }
  if (crc32(0, out.data(), out.size()) != e.crc) {
    err = "the backup is damaged (" + e.name + ": checksum)";
    return false;
  }
  return true;
}

}  // namespace arx::zip
