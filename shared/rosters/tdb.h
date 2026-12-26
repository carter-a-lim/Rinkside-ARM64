#pragma once
#include <cstdint>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The roster database ("DB" t3db, the format Puck Peak's legacy_roster/tdb.py reads):
//   0x00 "DB" 00 08, 0x04 version, 0x08 database size, 0x10 table count, 0x14 CRC-32/MPEG-2 of 0..0x14
//   0x18 index: per table a 4-character tag and its offset from the end of the index
//   per table: a 40-byte header (0x00 chain CRC, 0x08 record length, 0x14 u16 room, 0x16 u16 rows,
//   0x1C field count, 0x24 CRC-32/MPEG-2 of header bytes 4..0x24), 16-byte field definitions
//   (type, bit offset, tag, bits; type 0 = string), the records (bit-packed, big-endian), a tail.
//   Each table's first 4 bytes are the CRC of what precedes it: the index for the first table,
//   the previous table from 0x28 on for the others; the last table ends with the CRC of its own
//   bytes from 0x28 on.
namespace nhl::tdb {

inline uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
inline uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
inline void PutBe32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
inline void PutBe16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }

inline uint32_t CrcMpeg2(const uint8_t* data, size_t n) {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i << 24;
      for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
      t[i] = c;
    }
    return t;
  }();
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) crc = (crc << 8) ^ table[((crc >> 24) ^ data[i]) & 0xFF];
  return crc;
}

struct Field {
  uint32_t type = 0, offset = 0, bits = 0;
  bool is_string() const { return type == 0; }
};

// A table inside a database buffer (positions are absolute offsets into it).
struct Table {
  std::string tag;
  size_t start = 0, end = 0, records = 0;
  uint32_t rec_len = 0;
  uint16_t room = 0, rows = 0;
  std::vector<std::string> order;  // field tags in definition order
  std::map<std::string, Field> fields;
};

struct Db {
  std::vector<uint8_t>* bytes = nullptr;
  std::vector<Table> tables;
  std::map<std::string, size_t> by_tag;
  size_t index_end = 0;

  Table* find(const std::string& tag) {
    auto it = by_tag.find(tag);
    return it == by_tag.end() ? nullptr : &tables[it->second];
  }
};

inline bool Parse(std::vector<uint8_t>& b, Db& db, std::string* why) {
  auto fail = [&](std::string s) { if (why) *why = std::move(s); return false; };
  if (b.size() < 0x18 || b[0] != 'D' || b[1] != 'B') return fail("no DB header");
  if (CrcMpeg2(b.data(), 0x14) != Be32(&b[0x14])) return fail("DB header CRC");
  const uint32_t size = Be32(&b[8]), n = Be32(&b[0x10]);
  if (size > b.size() || n == 0 || n > 512) return fail("DB size / table count");
  const size_t start = 0x18 + size_t(n) * 8;
  if (start > size) return fail("DB index");
  db.bytes = &b;
  db.index_end = start;
  for (uint32_t i = 0; i < n; ++i) {
    Table t;
    t.tag.assign(reinterpret_cast<const char*>(&b[0x18 + i * 8]), 4);
    t.start = start + Be32(&b[0x1C + i * 8]);
    t.end = i + 1 < n ? start + Be32(&b[0x1C + (i + 1) * 8]) : size;
    if (t.start + 0x28 > t.end || t.end > size) return fail("table " + t.tag + " bounds");
    const uint8_t* h = &b[t.start];
    if (CrcMpeg2(h + 4, 0x20) != Be32(h + 0x24)) return fail("table " + t.tag + " header CRC");
    t.rec_len = Be32(h + 8);
    t.room = Be16(h + 0x14);
    t.rows = Be16(h + 0x16);
    const uint32_t nf = h[0x1C];
    t.records = t.start + 0x28 + size_t(nf) * 16;
    if (t.rows > t.room || t.records + size_t(t.room) * t.rec_len > t.end) return fail("table " + t.tag + " records");
    for (uint32_t k = 0; k < nf; ++k) {
      const uint8_t* f = &b[t.start + 0x28 + k * 16];
      std::string tag(reinterpret_cast<const char*>(f + 8), 4);
      Field fd{Be32(f), Be32(f + 4), Be32(f + 12)};
      if (uint64_t(fd.offset) + fd.bits > uint64_t(t.rec_len) * 8 || (!fd.is_string() && fd.bits > 32)) return fail("field " + t.tag + "." + tag);
      t.order.push_back(tag);
      t.fields[tag] = fd;
    }
    db.by_tag[t.tag] = db.tables.size();
    db.tables.push_back(std::move(t));
  }
  return true;
}

inline uint8_t* Rec(Db& db, const Table& t, uint32_t i) { return db.bytes->data() + t.records + size_t(i) * t.rec_len; }

inline uint32_t GetInt(const uint8_t* rec, const Field& f) {
  const uint32_t b0 = f.offset / 8, b1 = (f.offset + f.bits + 7) / 8, shift = b1 * 8 - f.offset - f.bits;
  uint64_t v = 0;
  for (uint32_t k = b0; k < b1; ++k) v = v << 8 | rec[k];
  return uint32_t((v >> shift) & ((uint64_t(1) << f.bits) - 1));
}

inline void SetInt(uint8_t* rec, const Field& f, uint32_t value) {
  const uint32_t b0 = f.offset / 8, b1 = (f.offset + f.bits + 7) / 8, shift = b1 * 8 - f.offset - f.bits;
  const uint64_t mask = ((uint64_t(1) << f.bits) - 1) << shift;
  uint64_t v = 0;
  for (uint32_t k = b0; k < b1; ++k) v = v << 8 | rec[k];
  v = (v & ~mask) | ((uint64_t(value) << shift) & mask);
  for (uint32_t k = b1; k-- > b0;) { rec[k] = uint8_t(v); v >>= 8; }
}

// Named field access on one table (bagm32_roster.py's T.get / T.set).
struct View {
  Db* db;
  Table* t;
  const Field& f(const char* tag) const { return t->fields.at(tag); }
  uint32_t get(uint32_t i, const char* tag) const { return GetInt(Rec(*db, *t, i), f(tag)); }
  void set(uint32_t i, const char* tag, uint32_t v) const { SetInt(Rec(*db, *t, i), f(tag), v); }
  bool fits(const char* tag, uint32_t v) const { return f(tag).bits >= 32 || v < (1u << f(tag).bits); }
};

// The CRC chain holds (each table's first 4 bytes, the last table's closing CRC): the game
// takes no roster whose chain is broken.
inline bool ChainOk(Db& db) {
  auto& b = *db.bytes;
  uint32_t prev = CrcMpeg2(&b[0x18], db.index_end - 0x18);
  for (auto& t : db.tables) {
    if (Be32(&b[t.start]) != prev) return false;
    prev = CrcMpeg2(&b[t.start + 0x28], t.end - (t.start + 0x28));
  }
  const Table& last = db.tables.back();
  return last.end - (last.records + size_t(last.room) * last.rec_len) != 4 ||
         Be32(&b[last.end - 4]) == CrcMpeg2(&b[last.start + 0x28], last.end - 4 - (last.start + 0x28));
}

// The tables' row counts, header CRCs and the CRC chain, after the records changed.
inline void Seal(Db& db) {
  auto& b = *db.bytes;
  for (auto& t : db.tables) {
    uint8_t* h = &b[t.start];
    PutBe16(h + 0x16, t.rows);
    PutBe32(h + 0x24, CrcMpeg2(h + 4, 0x20));
  }
  Table& last = db.tables.back();
  if (last.end - (last.records + size_t(last.room) * last.rec_len) == 4)  // closes with its own CRC
    PutBe32(&b[last.end - 4], CrcMpeg2(&b[last.start + 0x28], last.end - 4 - (last.start + 0x28)));
  uint32_t prev = CrcMpeg2(&b[0x18], db.index_end - 0x18);
  for (auto& t : db.tables) {
    PutBe32(&b[t.start], prev);
    prev = CrcMpeg2(&b[t.start + 0x28], t.end - (t.start + 0x28));
  }
}

}  // namespace nhl::tdb
