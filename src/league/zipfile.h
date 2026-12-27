// Zip files for the full backup (Settings -> Backup): stored (not compressed) entries, Zip64 where a file or the
// archive passes 4 GiB (replay videos), UTF-8 names. Windows' Explorer, macOS and unzip open them. The reader
// reads what the writer writes (stored entries only; anything compressed is refused).
#pragma once
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace arx::zip {

class Writer {
public:
  ~Writer();
  bool open(const std::filesystem::path &file, std::string &err);
  // a file from disk under `name` ("league.db", "overlays/a.json"; forward slashes). A file still being
  // written is copied as far as it went when this started.
  bool add_file(const std::string &name, const std::filesystem::path &src, std::string &err);
  bool add_data(const std::string &name, const std::string &data, std::string &err);
  bool finish(std::string &err);  // the central directory; the file is complete only after this
  uint64_t written() const { return _pos; }

private:
  struct Ent {
    std::string name;
    uint64_t size = 0, offset = 0;
    uint32_t crc = 0;
  };
  bool begin(const std::string &name, uint64_t size, std::string &err);
  bool end(uint32_t crc, std::string &err);
  bool put(const void *p, size_t n);
  std::FILE *_f = nullptr;
  uint64_t _pos = 0;
  std::vector<Ent> _ents;
};

struct Entry {
  std::string name;
  uint64_t size = 0;
  uint64_t header = 0;  // the local header's offset
  uint32_t crc = 0;
};
// the entries of a zip; false (err) if it is not one, or has compressed or encrypted entries
bool list(const std::filesystem::path &file, std::vector<Entry> &out, std::string &err);
// an entry to a file (written to `to`, CRC checked) or into memory (at most 64 MiB)
bool extract(const std::filesystem::path &file, const Entry &e, const std::filesystem::path &to, std::string &err);
bool read(const std::filesystem::path &file, const Entry &e, std::string &out, std::string &err);

uint32_t crc32(uint32_t crc, const void *p, size_t n);

}  // namespace arx::zip
