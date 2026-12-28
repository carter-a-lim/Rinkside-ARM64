// Run with a real RosterFile. Two endpoints, loss, duplicates, reordering, a
// truncated packet, stale transfer, corrupt file, and a renamed local copy.
// The final digest and counters are the reproducible transfer artifact.
#include "online/client/network/roster_transfer.h"
#include <cassert>
#include <fstream>
#include <iostream>

using namespace nhl::online::transfer;
int main(int argc, char** argv) {
  assert(argc == 2);
  std::ifstream in(argv[1], std::ios::binary);
  Bytes save(std::istreambuf_iterator<char>(in), {});
  auto digest = Hash(save);
  assert(digest && Valid(save, *digest));
  Bytes bad = save;
  bad.back() ^= 1;
  assert(!Valid(bad, *digest) && !Valid(bad, *Hash(bad)));
  assert(!Valid(Bytes(100), *Hash(Bytes(100))));
  const uint64_t tag = 0x5252000000000011;
  Download d(tag, uint32_t(save.size()));
  unsigned sent = 0, lost = 0;
  for (int round = 0; !d.complete() && round < 5000; ++round) {
    Bytes request = d.request();
    std::vector<Bytes> packets;
    Reply(save, tag + 1, request, [&](Bytes) { assert(false); });
    Reply(save, tag, request, [&](Bytes b) { packets.push_back(std::move(b)); });
    assert(!packets.empty() && packets.size() <= 32);
    std::reverse(packets.begin(), packets.end());
    for (auto& packet : packets) {
      ++sent;
      if (sent % 7 == 0) { ++lost; continue; }
      Bytes wrong = packet;
      wrong.front() ^= 1;
      assert(!d.receive(wrong));
      assert(!d.receive(std::span(packet).first(packet.size() - 1)));
      assert(d.receive(packet));
      assert(!d.receive(packet));
    }
  }
  assert(d.complete() && d.file == save && Valid(d.file, *digest));
  assert(LocalCopy({argv[1]}, *digest) == save);
  assert(LocalCopy({argv[1]}, *Hash(bad)).empty());
  std::cout << "PASS bytes=" << save.size() << " sent=" << sent << " dropped=" << lost << " sha256=";
  for (auto b : *digest) printf("%02x", b);
  std::cout << '\n';
}
