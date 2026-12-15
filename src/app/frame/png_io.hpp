#pragma once
// Minimal PNG writer (an RGB8 image with stored, uncompressed deflate
// blocks): no library needed. The F12 screenshot has its own copy inside
// screenshot.cpp; this header is for the studio reference save and the
// headless .png shot writer.
#include <cstdint>
#include <vector>

namespace vf::app::png {

inline void be32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int s = 24; s >= 0; s -= 8)
        out.push_back(uint8_t(v >> s));
}

inline void chunk(std::vector<uint8_t>& out, const char* type,
                  const std::vector<uint8_t>& data)
{
    be32(out, uint32_t(data.size()));
    const size_t from = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = from; i < out.size(); ++i) {
        crc ^= out[i];
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    be32(out, ~crc);
}

// `rgb` is tightly packed RGB8, w * h * 3 bytes. Returns the PNG file bytes.
inline std::vector<uint8_t> encodeRgb(const uint8_t* rgb, uint32_t w, uint32_t h)
{
    std::vector<uint8_t> rows;
    rows.reserve(size_t(h) * (size_t(w) * 3 + 1));
    for (uint32_t y = 0; y < h; ++y) {
        rows.push_back(0); // no filter
        rows.insert(rows.end(), rgb + size_t(y) * w * 3, rgb + size_t(y + 1) * w * 3);
    }
    std::vector<uint8_t> z { 0x78, 0x01 };
    for (size_t at = 0; at < rows.size();) {
        const size_t n = std::min<size_t>(rows.size() - at, 65535);
        z.push_back(at + n == rows.size() ? 1 : 0);
        z.push_back(uint8_t(n));
        z.push_back(uint8_t(n >> 8));
        z.push_back(uint8_t(~n));
        z.push_back(uint8_t(~n >> 8));
        z.insert(z.end(), rows.begin() + long(at), rows.begin() + long(at + n));
        at += n;
    }
    uint32_t a = 1, b = 0;
    for (const uint8_t v : rows) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    be32(z, (b << 16) | a);
    std::vector<uint8_t> png { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    std::vector<uint8_t> head;
    be32(head, w);
    be32(head, h);
    head.insert(head.end(), { 8, 2, 0, 0, 0 });
    chunk(png, "IHDR", head);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    return png;
}

} // namespace vf::app::png
