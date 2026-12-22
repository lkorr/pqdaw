#pragma once

// VS.1: a PNG writer for pictures a test leaves for a person to look at (RGB, stored = uncompressed deflate blocks; no
// dependencies, so test executables below pq_ui can use it). Goldens and the app use pq/ui/image.h.

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace pq::test {

inline bool writeTestPng(const std::string& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgb) {
  if (rgb.size() != static_cast<size_t>(w) * h * 3) return false;
  std::array<uint32_t, 256> crcOf{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int b = 0; b < 8; ++b) c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    crcOf[i] = c;
  }
  auto be = [](std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<uint8_t>(x >> s));
  };
  std::vector<uint8_t> raw;  // filter byte 0 + the row
  raw.reserve(static_cast<size_t>(h) * (w * 3 + 1));
  for (uint32_t y = 0; y < h; ++y) {
    raw.push_back(0);
    raw.insert(raw.end(), rgb.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(y) * w * 3),
               rgb.begin() + static_cast<std::ptrdiff_t>((static_cast<size_t>(y) + 1) * w * 3));
  }
  std::vector<uint8_t> z{0x78, 0x01};
  uint32_t a = 1, b = 0;
  for (const uint8_t v : raw) {
    a = (a + v) % 65521;
    b = (b + a) % 65521;
  }
  for (size_t i = 0; i < raw.size(); i += 65535) {
    const auto n = static_cast<uint32_t>(std::min<size_t>(65535, raw.size() - i));
    z.push_back(i + n == raw.size() ? 1 : 0);
    for (const uint32_t v : {n, ~n}) {
      z.push_back(static_cast<uint8_t>(v));
      z.push_back(static_cast<uint8_t>(v >> 8));
    }
    z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(i), raw.begin() + static_cast<std::ptrdiff_t>(i + n));
  }
  be(z, (b << 16) | a);
  std::vector<uint8_t> out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
    be(out, static_cast<uint32_t>(data.size()));
    std::vector<uint8_t> body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    uint32_t c = 0xFFFFFFFFu;
    for (const uint8_t v : body) c = crcOf[(c ^ v) & 255u] ^ (c >> 8);
    out.insert(out.end(), body.begin(), body.end());
    be(out, ~c);
  };
  std::vector<uint8_t> head;
  be(head, w);
  be(head, h);
  head.insert(head.end(), {8, 2, 0, 0, 0});
  chunk("IHDR", head);
  chunk("IDAT", z);
  chunk("IEND", {});
  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
  return f.good();
}

}  // namespace pq::test
