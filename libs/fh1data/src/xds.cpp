#include "fh1data/xds.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

#include "fh1data/bytes.h"

namespace fh1 {
namespace {

constexpr size_t kHeaderSize = 0x34;
constexpr size_t kFetchOffset = 0x1C;

enum class Kind {
  k8,
  k1555,
  k565,
  k8888,
  k2101010,
  k88,
  k4444,
  k16f,
  k1616f,
  k16161616f,
  kDxt1,
  kDxt3,
  kDxt5,
  kDxn,
  kDxt3a,
  kDxt5a,
  kCtx1,
};

struct Format {
  uint32_t number;
  Kind kind;
  uint32_t block;        // texels per block edge (1 or 4)
  uint32_t block_bytes;
  const char* name;
};

// Xenos TextureFormat numbers. The _AS_16_16_16_16 variants store the same
// blocks as their base formats.
constexpr std::array<Format, 22> kFormats = {{
    {2, Kind::k8, 1, 1, "k_8"},
    {3, Kind::k1555, 1, 2, "k_1_5_5_5"},
    {4, Kind::k565, 1, 2, "k_5_6_5"},
    {6, Kind::k8888, 1, 4, "k_8_8_8_8"},
    {7, Kind::k2101010, 1, 4, "k_2_10_10_10"},
    {10, Kind::k88, 1, 2, "k_8_8"},
    {15, Kind::k4444, 1, 2, "k_4_4_4_4"},
    {18, Kind::kDxt1, 4, 8, "k_DXT1"},
    {19, Kind::kDxt3, 4, 16, "k_DXT2_3"},
    {20, Kind::kDxt5, 4, 16, "k_DXT4_5"},
    {30, Kind::k16f, 1, 2, "k_16_FLOAT"},
    {31, Kind::k1616f, 1, 4, "k_16_16_FLOAT"},
    {32, Kind::k16161616f, 1, 8, "k_16_16_16_16_FLOAT"},
    {49, Kind::kDxn, 4, 16, "k_DXN"},
    {50, Kind::k8888, 1, 4, "k_8_8_8_8_AS_16_16_16_16"},
    {51, Kind::kDxt1, 4, 8, "k_DXT1_AS_16_16_16_16"},
    {52, Kind::kDxt3, 4, 16, "k_DXT2_3_AS_16_16_16_16"},
    {53, Kind::kDxt5, 4, 16, "k_DXT4_5_AS_16_16_16_16"},
    {54, Kind::k2101010, 1, 4, "k_2_10_10_10_AS_16_16_16_16"},
    {58, Kind::kDxt3a, 4, 8, "k_DXT3A"},
    {59, Kind::kDxt5a, 4, 8, "k_DXT5A"},
    {60, Kind::kCtx1, 4, 8, "k_CTX1"},
}};

const Format* find_format(uint32_t number) {
  for (const Format& f : kFormats)
    if (f.number == number) return &f;
  return nullptr;
}

// Byte permutation masks for endian modes none, 8-in-16, 8-in-32, 16-in-32.
constexpr std::array<uint32_t, 4> kEndianMasks = {0, 1, 3, 2};

using Texel = std::array<uint8_t, 4>;

uint32_t log2_ceil(uint32_t v) { return v <= 1 ? 0 : uint32_t(std::bit_width(v - 1)); }
uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

void bc1_palette(const uint8_t* block, bool allow_transparent, std::array<Texel, 4>& palette) {
  const uint32_t c0 = load_le16(block), c1 = load_le16(block + 2);
  auto expand = [](uint32_t c) {
    const uint32_t r = c >> 11, g = (c >> 5) & 0x3F, b = c & 0x1F;
    return Texel{uint8_t(r << 3 | r >> 2), uint8_t(g << 2 | g >> 4), uint8_t(b << 3 | b >> 2), 255};
  };
  palette[0] = expand(c0);
  palette[1] = expand(c1);
  const bool four = c0 > c1 || !allow_transparent;
  for (int c = 0; c < 3; ++c) {
    const uint32_t a = palette[0][c], b = palette[1][c];
    palette[2][c] = uint8_t(four ? (2 * a + b + 1) / 3 : (a + b + 1) / 2);
    palette[3][c] = uint8_t(four ? (a + 2 * b + 1) / 3 : 0);
  }
  palette[2][3] = 255;
  palette[3][3] = four ? 255 : 0;
}

// An 8-byte interpolated (BC4-style) channel block.
void interpolated_channel(const uint8_t* block, std::array<uint8_t, 16>& out) {
  const uint32_t a0 = block[0], a1 = block[1];
  std::array<uint8_t, 8> p{uint8_t(a0), uint8_t(a1)};
  if (a0 > a1) {
    for (uint32_t i = 1; i < 7; ++i) p[i + 1] = uint8_t(((7 - i) * a0 + i * a1 + 3) / 7);
  } else {
    for (uint32_t i = 1; i < 5; ++i) p[i + 1] = uint8_t(((5 - i) * a0 + i * a1 + 2) / 5);
    p[6] = 0;
    p[7] = 255;
  }
  uint64_t bits = 0;
  for (int i = 0; i < 6; ++i) bits |= uint64_t(block[2 + i]) << (8 * i);
  for (int t = 0; t < 16; ++t) out[t] = p[(bits >> (3 * t)) & 7];
}

// An 8-byte explicit 4-bit channel block.
void explicit_channel(const uint8_t* block, std::array<uint8_t, 16>& out) {
  for (int t = 0; t < 16; ++t) out[t] = uint8_t(((block[t / 2] >> (4 * (t & 1))) & 0xF) * 17);
}

// IEEE-754 binary16 -> clamped [0, 255] u8.
uint8_t half_to_u8(uint16_t h) {
  const uint32_t sign = (h >> 15) & 1u;
  const uint32_t exp = (h >> 10) & 0x1Fu;
  const uint32_t mant = h & 0x3FFu;
  float v = 0.0f;
  if (exp == 0) {
    v = std::ldexp(float(mant), -24);
  } else if (exp == 31) {
    v = mant ? 0.0f : 1.0f;
  } else {
    v = std::ldexp(float(mant | 0x400u), int(exp) - 25);
  }
  if (sign) v = -v;
  v = std::clamp(v, 0.0f, 1.0f);
  return uint8_t(std::lround(v * 255.0f));
}

// Transcodes an 8-byte DXT3A (explicit 4-bit alpha) block to an 8-byte BC4 block.
void transcode_dxt3a_to_bc4(const uint8_t* src8, uint8_t* dst8) {
  std::array<uint8_t, 16> vals{};
  explicit_channel(src8, vals);
  uint8_t mn = 255, mx = 0;
  uint8_t mn_in = 255, mx_in = 0;
  for (uint8_t v : vals) {
    mn = std::min(mn, v);
    mx = std::max(mx, v);
    if (v > 0 && v < 255) {
      mn_in = std::min(mn_in, v);
      mx_in = std::max(mx_in, v);
    }
  }
  if (mn == mx) {
    dst8[0] = mn;
    dst8[1] = mn;
    std::memset(dst8 + 2, 0, 6);
    return;
  }
  auto encode_mode = [&](uint8_t a0, uint8_t a1, uint64_t& out_bits) -> uint64_t {
    std::array<uint8_t, 8> p{a0, a1};
    if (a0 > a1) {
      for (uint32_t i = 1; i < 7; ++i) p[i + 1] = uint8_t(((7 - i) * a0 + i * a1 + 3) / 7);
    } else {
      for (uint32_t i = 1; i < 5; ++i) p[i + 1] = uint8_t(((5 - i) * a0 + i * a1 + 2) / 5);
      p[6] = 0;
      p[7] = 255;
    }
    uint64_t err = 0;
    uint64_t bits = 0;
    for (int t = 0; t < 16; ++t) {
      int best_idx = 0;
      int best_d = 1 << 30;
      for (int k = 0; k < 8; ++k) {
        const int d = int(vals[size_t(t)]) - int(p[size_t(k)]);
        const int sq = d * d;
        if (sq < best_d) {
          best_d = sq;
          best_idx = k;
        }
      }
      err += uint64_t(best_d);
      bits |= uint64_t(best_idx) << (3 * t);
    }
    out_bits = bits;
    return err;
  };
  uint64_t bits8 = 0;
  uint64_t best_err = encode_mode(mx, mn, bits8);
  uint8_t best_a0 = mx, best_a1 = mn;
  uint64_t best_bits = bits8;
  if (mn_in <= mx_in && (mn == 0 || mx == 255)) {
    uint64_t bits6 = 0;
    const uint64_t err6 = encode_mode(mn_in, mx_in, bits6);
    if (err6 < best_err) {
      best_a0 = mn_in;
      best_a1 = mx_in;
      best_bits = bits6;
    }
  }
  dst8[0] = best_a0;
  dst8[1] = best_a1;
  for (int i = 0; i < 6; ++i) dst8[2 + i] = uint8_t((best_bits >> (8 * i)) & 0xFFu);
}

// Decodes one block, already in host (little-endian) byte order, to XYZW.
void decode_block(Kind kind, const uint8_t* b, std::array<Texel, 16>& texels) {
  std::array<uint8_t, 16> ch0, ch1;
  switch (kind) {
    case Kind::k8:
      texels[0] = {b[0], b[0], b[0], b[0]};
      return;
    case Kind::k1555: {
      const uint16_t v = load_le16(b);
      const uint32_t x = v & 0x1Fu, y = (v >> 5) & 0x1Fu, z = (v >> 10) & 0x1Fu;
      texels[0] = {uint8_t((x << 3) | (x >> 2)), uint8_t((y << 3) | (y >> 2)),
                   uint8_t((z << 3) | (z >> 2)), uint8_t((v >> 15) ? 255 : 0)};
      return;
    }
    case Kind::k565: {
      const uint16_t v = load_le16(b);
      const uint32_t x = v & 0x1Fu, y = (v >> 5) & 0x3Fu, z = (v >> 11) & 0x1Fu;
      texels[0] = {uint8_t((x << 3) | (x >> 2)), uint8_t((y << 2) | (y >> 4)),
                   uint8_t((z << 3) | (z >> 2)), 255};
      return;
    }
    case Kind::k8888:
      texels[0] = {b[0], b[1], b[2], b[3]};
      return;
    case Kind::k2101010: {
      const uint32_t v = load_le32(b);
      texels[0] = {
          uint8_t(((v & 0x3FFu) * 255u + 511u) / 1023u),
          uint8_t((((v >> 10) & 0x3FFu) * 255u + 511u) / 1023u),
          uint8_t((((v >> 20) & 0x3FFu) * 255u + 511u) / 1023u),
          uint8_t((((v >> 30) & 3u) * 255u + 1u) / 3u),
      };
      return;
    }
    case Kind::k88:
      texels[0] = {b[0], b[1], 0, 255};
      return;
    case Kind::k4444: {
      const uint16_t v = load_le16(b);
      texels[0] = {uint8_t((v & 0xFu) * 17u), uint8_t(((v >> 4) & 0xFu) * 17u),
                   uint8_t(((v >> 8) & 0xFu) * 17u), uint8_t(((v >> 12) & 0xFu) * 17u)};
      return;
    }
    case Kind::k16f: {
      const uint8_t v = half_to_u8(load_le16(b));
      texels[0] = {v, v, v, v};
      return;
    }
    case Kind::k1616f:
      texels[0] = {half_to_u8(load_le16(b)), half_to_u8(load_le16(b + 2)), 0, 255};
      return;
    case Kind::k16161616f:
      texels[0] = {half_to_u8(load_le16(b)), half_to_u8(load_le16(b + 2)),
                   half_to_u8(load_le16(b + 4)), half_to_u8(load_le16(b + 6))};
      return;
    case Kind::kCtx1: {
      const uint32_t x0 = b[0], y0 = b[1], x1 = b[2], y1 = b[3];
      std::array<std::array<uint8_t, 2>, 4> p{{
          {uint8_t(x0), uint8_t(y0)},
          {uint8_t(x1), uint8_t(y1)},
          {uint8_t((2 * x0 + x1 + 1) / 3), uint8_t((2 * y0 + y1 + 1) / 3)},
          {uint8_t((x0 + 2 * x1 + 1) / 3), uint8_t((y0 + 2 * y1 + 1) / 3)},
      }};
      const uint32_t indices = load_le32(b + 4);
      for (int t = 0; t < 16; ++t) {
        const auto& xy = p[(indices >> (2 * t)) & 3u];
        texels[t] = {xy[0], xy[1], 0, 255};
      }
      return;
    }
    case Kind::kDxt3a:
    case Kind::kDxt5a:
      // One-channel formats: the value in every component.
      kind == Kind::kDxt3a ? explicit_channel(b, ch0) : interpolated_channel(b, ch0);
      for (int t = 0; t < 16; ++t) texels[t] = {ch0[t], ch0[t], ch0[t], ch0[t]};
      return;
    case Kind::kDxn:
      // Two interpolated channels (X then Y), as BC5.
      interpolated_channel(b, ch0);
      interpolated_channel(b + 8, ch1);
      for (int t = 0; t < 16; ++t) texels[t] = {ch0[t], ch1[t], 0, 255};
      return;
    case Kind::kDxt1:
    case Kind::kDxt3:
    case Kind::kDxt5: {
      const bool alpha_block = kind != Kind::kDxt1;
      const uint8_t* colors = b + (alpha_block ? 8 : 0);
      std::array<Texel, 4> palette;
      bc1_palette(colors, !alpha_block, palette);
      const uint32_t indices = load_le32(colors + 4);
      if (kind == Kind::kDxt3) explicit_channel(b, ch0);
      if (kind == Kind::kDxt5) interpolated_channel(b, ch0);
      for (int t = 0; t < 16; ++t) {
        texels[t] = palette[(indices >> (2 * t)) & 3];
        if (alpha_block) texels[t][3] = ch0[t];
      }
      return;
    }
  }
}

struct Level {
  uint32_t width_blocks, height_blocks;
  uint32_t width, height;  // texels
  size_t start;            // byte offset of its storage in the payload
  uint32_t pitch;          // storage pitch in blocks
  uint32_t x, y;           // block offset inside the storage (packed tail)
  uint32_t region = 0;     // which storage region: the level, or the tail's
};

// The first level stored in the packed mip tail.
uint32_t packed_level(uint32_t w, uint32_t h) {
  const uint32_t size = log2_ceil(std::min(w, h));
  return size > 4 ? size - 4 : 0;
}

// Block offset of a packed level inside the tail.
void packed_offset(uint32_t w, uint32_t h, uint32_t level, uint32_t block, uint32_t& x,
                   uint32_t& y) {
  const uint32_t lw = log2_ceil(w), lh = log2_ceil(h);
  const uint32_t base = std::min(lw, lh) > 4 ? std::min(lw, lh) - 4 : 0;
  const uint32_t packed = level - base;
  if (packed < 3) {
    x = lw > lh ? 0 : 16u >> packed;
    y = lw > lh ? 16u >> packed : 0;
  } else {
    const uint32_t offset = (1u << ((lw > lh ? lw : lh) - base)) >> (packed - 2);
    x = lw > lh ? offset : 0;
    y = lw > lh ? 0 : offset;
  }
  x /= block;
  y /= block;
}

// Every level's placement; returns the payload size the layout needs.
size_t layout(const XdsHeader& h, const Format& f, std::vector<Level>& levels) {
  const uint32_t bt = f.block;
  const uint32_t log2 = uint32_t(std::bit_width(f.block_bytes) - 1);
  const uint32_t tail = h.packed_mips ? packed_level(h.width, h.height) : h.levels;
  // A texture that is all tail (its shorter side, rounded up to a power of
  // two, is 16 texels or less) takes its one region's pitch and height from
  // the size rounded up to powers of two, not from the header pitch.
  const bool all_tail = h.packed_mips && tail == 0;
  const uint32_t base_pitch =
      all_tail ? align_up(std::max((1u << log2_ceil(h.width)) / bt, 1u), 32)
               : align_up(std::max(std::max(h.pitch, h.width) / bt, 1u), 32);
  const uint32_t base_rows =
      all_tail ? align_up(std::max((1u << log2_ceil(h.height)) / bt, 1u), 32)
               : align_up((h.height + bt - 1) / bt, 32);
  const size_t base_size = align_up(uint32_t(size_t(base_pitch) * base_rows << log2), 4096);
  std::vector<std::pair<size_t, uint32_t>> starts{{0, base_pitch}};
  size_t at = base_size;
  for (uint32_t stored = 1; stored <= std::min(h.levels - 1, tail); ++stored) {
    const uint32_t pitch =
        align_up(std::max(((1u << log2_ceil(h.width)) >> stored) / bt, 1u), 32);
    const uint32_t rows =
        align_up(std::max(((1u << log2_ceil(h.height)) >> stored) / bt, 1u), 32);
    starts.emplace_back(at, pitch);
    at += align_up(uint32_t(size_t(pitch) * rows << log2), 4096);
  }
  levels.clear();
  for (uint32_t level = 0; level < h.levels; ++level) {
    const uint32_t stored = std::min(level, tail);
    Level lv{};
    if (level >= tail && h.packed_mips) packed_offset(h.width, h.height, level, bt, lv.x, lv.y);
    lv.start = starts[stored].first;
    lv.region = stored;
    lv.pitch = starts[stored].second;
    lv.width = std::max(h.width >> level, 1u);
    lv.height = std::max(h.height >> level, 1u);
    lv.width_blocks = (lv.width + bt - 1) / bt;
    lv.height_blocks = (lv.height + bt - 1) / bt;
    levels.push_back(lv);
  }
  return at;
}

bool decode_level(std::span<const uint8_t> payload, const XdsHeader& h, const Format& f,
                  const Level& lv, RgbaImage& image) {
  const uint32_t mask = kEndianMasks[h.endian & 3] & (f.block_bytes - 1u);
  const uint32_t log2 = uint32_t(std::bit_width(f.block_bytes) - 1);
  image.width = lv.width;
  image.height = lv.height;
  image.rgba.assign(size_t(lv.width) * lv.height * 4, 0);
  std::array<uint8_t, 16> block;
  std::array<Texel, 16> texels;
  const uint32_t texel_count = f.block * f.block;
  for (uint32_t by = 0; by < lv.height_blocks; ++by) {
    for (uint32_t bx = 0; bx < lv.width_blocks; ++bx) {
      const size_t offset =
          lv.start + (h.tiled ? size_t(xenos_tiled_offset_2d(int32_t(bx + lv.x), int32_t(by + lv.y),
                                                             lv.pitch, log2))
                              : (size_t(by + lv.y) * lv.pitch + bx + lv.x) * f.block_bytes);
      if (offset + f.block_bytes > payload.size()) return false;
      for (uint32_t i = 0; i < f.block_bytes; ++i) block[i] = payload[offset + (i ^ mask)];
      decode_block(f.kind, block.data(), texels);
      for (uint32_t i = 0; i < texel_count; ++i) {
        const uint32_t tx = bx * f.block + i % f.block;
        const uint32_t ty = by * f.block + i / f.block;
        if (tx >= lv.width || ty >= lv.height) continue;
        uint8_t* out = &image.rgba[(size_t(ty) * lv.width + tx) * 4];
        for (int c = 0; c < 4; ++c) {
          const uint32_t sel = (h.swizzle >> (3 * c)) & 7;
          out[c] = sel < 4 ? texels[i][sel] : (sel == 5 ? 255 : 0);
        }
      }
    }
  }
  return true;
}

bool is_native_block_kind(Kind k) {
  switch (k) {
    case Kind::k8888:
    case Kind::kDxt1:
    case Kind::kDxt3:
    case Kind::kDxt5:
    case Kind::kDxn:
    case Kind::kDxt5a:
      return true;
    default:
      return false;
  }
}

// Copies one level's blocks into row-major order, byte-swapped to host order.
// For DXT3A, transcodes each 8-byte explicit-alpha block into an 8-byte BC4 block.
// For non-native formats (k_8, k_5_6_5, k_4_4_4_4, k_8_8, k_16*_FLOAT, k_CTX1),
// decodes directly into unswizzled RGBA8 texels (swizzle is carried in XdsBlocks::swizzle).
bool copy_level_blocks(std::span<const uint8_t> payload, const XdsHeader& h, const Format& f,
                       const Level& lv, std::vector<uint8_t>& out) {
  const uint32_t bb = f.block_bytes;
  const uint32_t mask = kEndianMasks[h.endian & 3] & (bb - 1u);
  const uint32_t log2 = uint32_t(std::bit_width(bb) - 1);
  const size_t payload_sz = payload.size();
  const uint8_t* src_base = payload.data();

  if (!is_native_block_kind(f.kind) && f.kind != Kind::kDxt3a) {
    out.assign(size_t(lv.width) * lv.height * 4, 0);
    std::array<uint8_t, 16> block{};
    std::array<Texel, 16> texels{};
    const uint32_t texel_count = f.block * f.block;
    for (uint32_t by = 0; by < lv.height_blocks; ++by) {
      for (uint32_t bx = 0; bx < lv.width_blocks; ++bx) {
        const size_t offset =
            lv.start + (h.tiled ? size_t(xenos_tiled_offset_2d(int32_t(bx + lv.x), int32_t(by + lv.y),
                                                               lv.pitch, log2))
                                : (size_t(by + lv.y) * lv.pitch + bx + lv.x) * bb);
        if (offset + bb > payload_sz) return false;
        for (uint32_t i = 0; i < bb; ++i) block[i] = src_base[offset + (i ^ mask)];
        decode_block(f.kind, block.data(), texels);
        for (uint32_t i = 0; i < texel_count; ++i) {
          const uint32_t tx = bx * f.block + i % f.block;
          const uint32_t ty = by * f.block + i / f.block;
          if (tx >= lv.width || ty >= lv.height) continue;
          uint8_t* dst = &out[(size_t(ty) * lv.width + tx) * 4];
          dst[0] = texels[i][0];
          dst[1] = texels[i][1];
          dst[2] = texels[i][2];
          dst[3] = texels[i][3];
        }
      }
    }
    return true;
  }

  out.resize(size_t(lv.width_blocks) * lv.height_blocks * bb);

  auto swap_copy = [&](uint8_t* dst, const uint8_t* src) {
    if (mask == 0u) {
      std::memcpy(dst, src, bb);
    } else if (mask == 1u) {
      // 8-in-16 byte swap: swap adjacent byte pairs using 64-bit/32-bit SWAR.
      if (bb == 16u) {
        uint64_t a, b;
        std::memcpy(&a, src, 8);
        std::memcpy(&b, src + 8, 8);
        a = ((a & 0x00FF00FF00FF00FFull) << 8) | ((a >> 8) & 0x00FF00FF00FF00FFull);
        b = ((b & 0x00FF00FF00FF00FFull) << 8) | ((b >> 8) & 0x00FF00FF00FF00FFull);
        std::memcpy(dst, &a, 8);
        std::memcpy(dst + 8, &b, 8);
      } else if (bb == 8u) {
        uint64_t a;
        std::memcpy(&a, src, 8);
        a = ((a & 0x00FF00FF00FF00FFull) << 8) | ((a >> 8) & 0x00FF00FF00FF00FFull);
        std::memcpy(dst, &a, 8);
      } else {
        for (uint32_t i = 0; i < bb; i += 2) {
          dst[i] = src[i + 1];
          dst[i + 1] = src[i];
        }
      }
    } else if (mask == 3u) {
      // 8-in-32 byte swap (full 32-bit endian swap).
      for (uint32_t i = 0; i < bb; i += 4) {
        const uint32_t v = load_be32(src + i);
        std::memcpy(dst + i, &v, 4);
      }
    } else {
      // 16-in-32 word swap (mask == 2).
      for (uint32_t i = 0; i < bb; i += 4) {
        uint32_t v = load_le32(src + i);
        v = (v << 16) | (v >> 16);
        std::memcpy(dst + i, &v, 4);
      }
    }
  };

  if (h.tiled) {
    const uint32_t pitch_aligned = (lv.pitch + 31u) & ~31u;
    const uint32_t pitch_macro = pitch_aligned >> 5;
    for (uint32_t by = 0; by < lv.height_blocks; ++by) {
      const uint32_t ty = by + lv.y;
      const uint32_t y_macro_base = (ty >> 5) * pitch_macro;
      const uint32_t y_micro_base = (ty & 0xEu) << 2;
      const uint32_t y_bit0 = (ty & 1u) << 4;
      const uint32_t y_bit4 = (ty & 16u) << 7;
      const uint32_t y_bit3 = (ty & 8u) >> 2;
      uint8_t* dst_row = out.data() + size_t(by) * lv.width_blocks * bb;
      for (uint32_t bx = 0; bx < lv.width_blocks; ++bx) {
        const uint32_t tx = bx + lv.x;
        const uint32_t macro = ((tx >> 5) + y_macro_base) << (log2 + 7u);
        const uint32_t micro = ((tx & 7u) + y_micro_base) << log2;
        const uint32_t offset = macro + ((micro & ~0xFu) << 1) + (micro & 0xFu) + y_bit0;
        const size_t tiled_off =
            lv.start + size_t(((offset & ~0x1FFu) << 3) + y_bit4 + ((offset & 0x1C0u) << 2) +
                              (((y_bit3 + (tx >> 3)) & 3u) << 6) + (offset & 0x3Fu));
        if (tiled_off + bb > payload_sz) return false;
        swap_copy(dst_row + size_t(bx) * bb, src_base + tiled_off);
      }
    }
  } else {
    for (uint32_t by = 0; by < lv.height_blocks; ++by) {
      const size_t row_off = lv.start + (size_t(by + lv.y) * lv.pitch + lv.x) * bb;
      if (row_off + size_t(lv.width_blocks) * bb > payload_sz) return false;
      uint8_t* dst_row = out.data() + size_t(by) * lv.width_blocks * bb;
      if (mask == 0u) {
        std::memcpy(dst_row, src_base + row_off, size_t(lv.width_blocks) * bb);
      } else {
        for (uint32_t bx = 0; bx < lv.width_blocks; ++bx) {
          swap_copy(dst_row + size_t(bx) * bb, src_base + row_off + size_t(bx) * bb);
        }
      }
    }
  }
  if (f.kind == Kind::kDxt3a) {
    const size_t block_count = size_t(lv.width_blocks) * lv.height_blocks;
    for (size_t b = 0; b < block_count; ++b) {
      uint8_t tmp[8];
      std::memcpy(tmp, out.data() + b * 8, 8);
      transcode_dxt3a_to_bc4(tmp, out.data() + b * 8);
    }
  }
  return true;
}

// The block format and the sampled-channel map of a format, as for .xds.
bool block_format(const XdsHeader& h, const Format& f, XdsBlocks& out, std::string* /*error*/) {
  std::array<uint8_t, 4> channel{0, 1, 2, 3};
  uint32_t out_bb = f.block_bytes;
  uint32_t out_bt = f.block;
  switch (f.kind) {
    case Kind::k8888:
      out.format = XdsBlockFormat::kRgba8;
      break;
    case Kind::k8:
    case Kind::k16f:
      out.format = XdsBlockFormat::kRgba8;
      channel = {0, 0, 0, 0};
      out_bb = 4;
      out_bt = 1;
      break;
    case Kind::k88:
    case Kind::k1616f:
    case Kind::kCtx1:
      out.format = XdsBlockFormat::kRgba8;
      channel = {0, 1, 4, 5};
      out_bb = 4;
      out_bt = 1;
      break;
    case Kind::k1555:
    case Kind::k565:
    case Kind::k4444:
    case Kind::k2101010:
    case Kind::k16161616f:
      out.format = XdsBlockFormat::kRgba8;
      out_bb = 4;
      out_bt = 1;
      break;
    case Kind::kDxt1: out.format = XdsBlockFormat::kBc1; break;
    case Kind::kDxt3: out.format = XdsBlockFormat::kBc2; break;
    case Kind::kDxt5: out.format = XdsBlockFormat::kBc3; break;
    case Kind::kDxn:
      out.format = XdsBlockFormat::kBc5;
      channel = {0, 1, 4, 5};
      break;
    case Kind::kDxt3a:
    case Kind::kDxt5a:
      out.format = XdsBlockFormat::kBc4;
      channel = {0, 0, 0, 0};
      out_bb = 8;
      out_bt = 4;
      break;
  }
  for (int c = 0; c < 4; ++c) {
    const uint32_t sel = (h.swizzle >> (3 * c)) & 7;
    out.swizzle[size_t(c)] = sel < 4 ? channel[sel] : (sel == 5 ? 5 : 4);
  }
  out.block_bytes = out_bb;
  out.block_texels = out_bt;
  return true;
}

bool ascii_iequal(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = char(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = char(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

}  // namespace

bool extract_xds_blocks(std::span<const uint8_t> data, XdsBlocks& out, std::string* error) {
  out = XdsBlocks{};
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    return false;
  };
  if (!parse_xds_header(data, out.header, error)) return false;
  const XdsHeader& h = out.header;
  if (h.dimension != XdsDimension::k2D) return fail("not a 2D texture");
  const Format* f = find_format(h.format);
  if (!f) return fail("format " + std::to_string(h.format));
  if (!block_format(h, *f, out, error)) return false;
  std::vector<Level> levels;
  out.layout_bytes = layout(h, *f, levels);
  const auto payload = data.subspan(kHeaderSize);
  for (size_t i = 0; i < levels.size(); ++i) {
    XdsBlockLevel level;
    level.width = levels[i].width;
    level.height = levels[i].height;
    if (!copy_level_blocks(payload, h, *f, levels[i], level.blocks)) {
      if (i == 0) return fail("level 0 outside the data");
      break;
    }
    out.levels.push_back(std::move(level));
  }
  return !out.levels.empty();
}

bool decode_linear_bc_level(XdsBlockFormat format, uint32_t width, uint32_t height,
                            std::span<const uint8_t> blocks, RgbaImage& out) {
  Kind kind;
  size_t block_bytes = 16;
  switch (format) {
    case XdsBlockFormat::kBc1: kind = Kind::kDxt1; block_bytes = 8; break;
    case XdsBlockFormat::kBc2: kind = Kind::kDxt3; break;
    case XdsBlockFormat::kBc3: kind = Kind::kDxt5; break;
    case XdsBlockFormat::kBc4: kind = Kind::kDxt5a; block_bytes = 8; break;
    case XdsBlockFormat::kBc5: kind = Kind::kDxn; break;
    default: return false;
  }
  if (!width || !height || uint64_t(width) * height > std::numeric_limits<size_t>::max() / 4) return false;
  const uint32_t blocks_x = (width - 1) / 4 + 1;
  const uint32_t blocks_y = (height - 1) / 4 + 1;
  if (uint64_t(blocks_x) * blocks_y != blocks.size() / block_bytes || blocks.size() % block_bytes) return false;

  RgbaImage decoded{width, height, std::vector<uint8_t>(size_t(width) * height * 4)};
  for (uint32_t by = 0; by < blocks_y; ++by) {
    for (uint32_t bx = 0; bx < blocks_x; ++bx) {
      std::array<Texel, 16> texels;
      decode_block(kind, blocks.data() + (size_t(by) * blocks_x + bx) * block_bytes, texels);
      if (format == XdsBlockFormat::kBc4) {
        for (auto& t : texels) t = {t[0], 0, 0, 255};
      }
      const uint32_t copy_width = std::min(4u, width - bx * 4);
      const uint32_t copy_height = std::min(4u, height - by * 4);
      for (uint32_t row = 0; row < copy_height; ++row) {
        const size_t dst = (size_t(by * 4 + row) * width + bx * 4) * 4;
        std::memcpy(decoded.rgba.data() + dst, texels.data() + row * 4, copy_width * 4);
      }
    }
  }
  out = std::move(decoded);
  return true;
}

size_t xds_layout_bytes(const XdsHeader& h) {
  const Format* f = find_format(h.format);
  if (!f || h.dimension != XdsDimension::k2D) return 0;
  std::vector<Level> levels;
  return layout(h, *f, levels);
}

int32_t xenos_tiled_offset_2d(int32_t x, int32_t y, uint32_t pitch, uint32_t log2_block_bytes) {
  pitch = (pitch + 31) & ~31u;
  const int32_t macro = ((x >> 5) + (y >> 5) * int32_t(pitch >> 5)) << (log2_block_bytes + 7);
  const int32_t micro = ((x & 7) + ((y & 0xE) << 2)) << log2_block_bytes;
  const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

const char* xenos_format_name(uint32_t format) {
  const Format* f = find_format(format);
  return f ? f->name : "unsupported";
}

bool parse_xds_header(std::span<const uint8_t> data, XdsHeader& h, std::string* error) {
  if (data.size() < kHeaderSize || load_be32(data.data()) != 3) {
    if (error) *error = "not an .xds texture (header)";
    return false;
  }
  std::array<uint32_t, 6> f;
  for (size_t i = 0; i < 6; ++i) f[i] = load_be32(&data[kFetchOffset + 4 * i]);
  if ((f[0] & 3) != 2) {
    if (error) *error = "no texture fetch constant";
    return false;
  }
  h.dimension = XdsDimension((f[5] >> 9) & 3);
  h.format = f[1] & 0x3F;
  h.endian = (f[1] >> 6) & 3;
  h.tiled = (f[0] >> 31) != 0;
  h.pitch = ((f[0] >> 22) & 0x1FF) * 32;
  h.swizzle = (f[3] >> 1) & 0xFFF;
  {
    uint8_t e = uint8_t((f[3] >> 13) & 0x3Fu);
    if (e & 0x20u) e |= 0xC0u;
    h.exp_adjust = static_cast<int8_t>(e);
  }
  h.levels = ((f[4] >> 6) & 0xF) + 1;
  h.packed_mips = ((f[5] >> 11) & 1) != 0;
  // Xenos fetch constant 2-bit channel sign fields (bits 2..9 of word 0):
  // 0 = unsigned, 1 = signed, 2 = unsigned biased, 3 = sRGB/gamma.
  h.sign = {
      uint8_t((f[0] >> 2) & 3u),
      uint8_t((f[0] >> 4) & 3u),
      uint8_t((f[0] >> 6) & 3u),
      uint8_t((f[0] >> 8) & 3u),
  };
  h.gamma = (h.sign[0] == 3u) && (h.sign[1] == 3u) && (h.sign[2] == 3u);
  if (h.dimension == XdsDimension::k2D || h.dimension == XdsDimension::kCube) {
    h.width = (f[2] & 0x1FFF) + 1;
    h.height = ((f[2] >> 13) & 0x1FFF) + 1;
  } else if (h.dimension == XdsDimension::k1D) {
    h.width = (f[2] & 0xFFFFFF) + 1;
    h.height = 1;
  } else {
    // 3D: 11-bit width and height (depth above), not decoded.
    h.width = (f[2] & 0x7FF) + 1;
    h.height = ((f[2] >> 11) & 0x7FF) + 1;
  }
  return true;
}

XdsResult decode_xds(std::span<const uint8_t> data, bool all_levels) {
  XdsResult r;
  if (!parse_xds_header(data, r.header, &r.error)) return r;
  const XdsHeader& h = r.header;
  if (h.dimension != XdsDimension::k2D) {
    r.status = XdsStatus::kUnsupported;
    r.error = h.dimension == XdsDimension::kCube ? "cube texture" :
              h.dimension == XdsDimension::k3D ? "3D texture" : "1D texture";
    return r;
  }
  const Format* f = find_format(h.format);
  if (!f) {
    r.status = XdsStatus::kUnsupported;
    r.error = "format " + std::to_string(h.format);
    return r;
  }
  std::vector<Level> levels;
  const size_t needed = layout(h, *f, levels);
  const auto payload = data.subspan(kHeaderSize);
  r.layout_bytes = needed;
  r.payload_bytes = payload.size();
  RgbaImage base;
  if (!decode_level(payload, h, *f, levels[0], base)) {
    r.error = "data shorter than the base level";
    return r;
  }
  r.levels.push_back(std::move(base));
  r.status = XdsStatus::kOk;
  if (!all_levels || h.levels == 1) return r;
  for (size_t i = 1; i < levels.size(); ++i) {
    RgbaImage mip;
    if (!decode_level(payload, h, *f, levels[i], mip)) {
      r.status = XdsStatus::kBaseOnly;
      r.error = "mip " + std::to_string(i) + " outside the data";
      return r;
    }
    r.levels.push_back(std::move(mip));
  }
  return r;
}

void convert_linear_premul_to_srgb_straight(RgbaImage& img) {
  auto lin_to_srgb_u8 = [](float c) -> uint8_t {
    c = std::clamp(c, 0.0f, 1.0f);
    const float s = (c <= 0.0031308f) ? (12.92f * c) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    return uint8_t(std::clamp(int(std::lround(s * 255.0f)), 0, 255));
  };
  static const std::array<uint8_t, 256> kAlphaLut = []() {
    std::array<uint8_t, 256> lut{};
    lut[0] = 0;
    lut[255] = 255;
    for (int i = 1; i < 255; ++i) {
      const float a_lin = float(i) / 255.0f;
      const float a_srgb = 1.0f - std::pow(1.0f - a_lin, 1.0f / 2.2f);
      lut[size_t(i)] = uint8_t(std::clamp(int(std::lround(a_srgb * 255.0f)), 0, 255));
    }
    return lut;
  }();
  const size_t px_count = img.rgba.size() / 4;
  uint8_t* p = img.rgba.data();
  for (size_t i = 0; i < px_count; ++i, p += 4) {
    const uint8_t a = p[3];
    if (a == 0) {
      p[0] = p[1] = p[2] = 0;
      continue;
    }
    const float inv_a = 1.0f / float(a);
    p[0] = lin_to_srgb_u8(float(p[0]) * inv_a);
    p[1] = lin_to_srgb_u8(float(p[1]) * inv_a);
    p[2] = lin_to_srgb_u8(float(p[2]) * inv_a);
    p[3] = kAlphaLut[a];
  }
}

bool extract_car_thumbnail(const XdsResult& decoded, CarThumbVariant variant, RgbaImage& out) {
  if (decoded.levels.empty()) return false;
  const RgbaImage& src = decoded.levels[0];
  if (src.width == 0 || src.height == 0 || src.rgba.size() < size_t(src.width) * src.height * 4) return false;

  // Retail FH1 Thumbnail_<id>.xds is 768x288:
  //   - Left  608x288 (x=[0..608),   y=[0..288)): upright left-facing hero cutout
  //   - Right 160x288 (x=[608..768), y=[0..288)): 90-deg-CCW-rotated 288x160 right-facing strip tile
  if (src.width == 768 && src.height == 288) {
    if (variant == CarThumbVariant::kHero) {
      constexpr uint32_t kHeroW = 608, kHeroH = 288;
      out.width = kHeroW;
      out.height = kHeroH;
      out.rgba.resize(size_t(kHeroW) * kHeroH * 4);
      for (uint32_t y = 0; y < kHeroH; ++y) {
        std::memcpy(&out.rgba[size_t(y) * kHeroW * 4], &src.rgba[size_t(y) * src.width * 4], size_t(kHeroW) * 4);
      }
    } else {
      // Rotate right 160x288 strip 90 deg CW -> upright 288x160 right-facing tile:
      // (x_local, y_local) -> (dx = 287 - y_local, dy = x_local).
      constexpr uint32_t kSrcX0 = 608, kStripW = 160, kStripH = 288;
      constexpr uint32_t kTileW = 288, kTileH = 160;
      out.width = kTileW;
      out.height = kTileH;
      out.rgba.resize(size_t(kTileW) * kTileH * 4);
      for (uint32_t yl = 0; yl < kStripH; ++yl) {
        const uint32_t dx = (kTileW - 1u) - yl;
        const uint8_t* src_row = &src.rgba[(size_t(yl) * src.width + kSrcX0) * 4];
        for (uint32_t xl = 0; xl < kStripW; ++xl) {
          const uint32_t dy = xl;
          std::memcpy(&out.rgba[(size_t(dy) * kTileW + dx) * 4], src_row + size_t(xl) * 4, 4);
        }
      }
    }
  } else {
    out = src;
  }

  if (!decoded.header.gamma) {
    convert_linear_premul_to_srgb_straight(out);
  }
  return true;
}

std::vector<size_t> xds_untrimmed_regions(const XdsHeader& h) {
  const Format* f = find_format(h.format);
  if (!f || h.dimension != XdsDimension::k2D || !h.tiled) return {};
  std::vector<Level> levels;
  const size_t total = layout(h, *f, levels);
  std::vector<size_t> starts;
  for (const Level& lv : levels)
    if (starts.size() <= lv.region) starts.push_back(lv.start);
  std::vector<size_t> sizes(starts.size());
  for (size_t r = 0; r < starts.size(); ++r) sizes[r] = (r + 1 < starts.size() ? starts[r + 1] : total) - starts[r];
  return sizes;
}

std::vector<size_t> xds_trimmed_regions(const XdsHeader& h) {
  const Format* f = find_format(h.format);
  if (!f || h.dimension != XdsDimension::k2D || !h.tiled) return {};
  std::vector<Level> levels;
  const size_t total = layout(h, *f, levels);
  const uint32_t log2 = uint32_t(std::bit_width(f->block_bytes) - 1);
  // Region starts, in order; each runs to the next, the last to `total`.
  std::vector<size_t> starts;
  for (const Level& lv : levels)
    if (starts.size() <= lv.region) starts.push_back(lv.start);
  std::vector<size_t> sizes(starts.size());
  for (size_t r = 0; r < starts.size(); ++r) sizes[r] = (r + 1 < starts.size() ? starts[r + 1] : total) - starts[r];
  // The last region: the tiled bytes its levels touch, rounded to 4,096.
  size_t touched = 0;
  for (const Level& lv : levels) {
    if (lv.region + 1 != starts.size()) continue;
    for (uint32_t by = 0; by < lv.height_blocks; ++by)
      for (uint32_t bx = 0; bx < lv.width_blocks; ++bx)
        touched = std::max(touched, size_t(xenos_tiled_offset_2d(int32_t(bx + lv.x), int32_t(by + lv.y),
                                                                 lv.pitch, log2)) + f->block_bytes);
  }
  sizes.back() = std::min(sizes.back(), (touched + 4095) / 4096 * 4096);
  return sizes;
}

bool extract_region_blocks(const XdsHeader& h, std::span<const std::span<const uint8_t>> regions, XdsBlocks& out,
                           std::string* error) {
  out = XdsBlocks{};
  out.header = h;
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    return false;
  };
  if (h.dimension != XdsDimension::k2D || !h.tiled) return fail("not a tiled 2D texture");
  const Format* f = find_format(h.format);
  if (!f) return fail("format " + std::to_string(h.format));
  if (!block_format(h, *f, out, error)) return false;
  std::vector<Level> levels;
  out.layout_bytes = layout(h, *f, levels);
  size_t region_start = 0;
  uint32_t region = 0;
  for (size_t i = 0; i < levels.size(); ++i) {
    const Level& lv = levels[i];
    if (lv.region != region) region = lv.region, region_start = lv.start;
    if (lv.region >= regions.size()) break;
    Level local = lv;
    local.start = lv.start - region_start;
    XdsBlockLevel level;
    level.width = lv.width;
    level.height = lv.height;
    if (!copy_level_blocks(regions[lv.region], h, *f, local, level.blocks)) {
      if (i == 0) return fail("the base level runs outside its data");
      break;  // keep the levels before it
    }
    out.levels.push_back(std::move(level));
  }
  if (out.levels.empty()) return fail("no level");
  return true;
}

bool decode_xpr_cubemap(std::span<const uint8_t> data, XprCubemap& out, std::string* error,
                        uint32_t txcm_index, std::string_view resource_name) {
  out = XprCubemap{};
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    return false;
  };
  if (data.size() < 32 || std::memcmp(data.data(), "XPR2", 4) != 0) return fail("not an XPR2 file");
  const uint32_t header_size = load_be32(data.data() + 4);
  const uint32_t res_count = load_be32(data.data() + 12);
  if (res_count == 0 || 12 + size_t(header_size) > data.size()) return fail("truncated XPR2 header");

  size_t xds_off = 0;
  bool found = false;
  uint32_t matched_txcm = 0;
  for (uint32_t i = 0; i < res_count; ++i) {
    const size_t entry = 16 + size_t(i) * 16;
    if (entry + 16 > data.size()) break;
    if (std::memcmp(data.data() + entry, "TXCM", 4) != 0) continue;
    const size_t cand_off = 12 + size_t(load_be32(data.data() + entry + 4));
    if (!resource_name.empty()) {
      const size_t name_off = 12 + size_t(load_be32(data.data() + entry + 12));
      if (name_off < 12 + size_t(header_size)) {
        size_t name_end = name_off;
        while (name_end < 12 + size_t(header_size) && data[name_end] != 0) ++name_end;
        const std::string_view entry_name(reinterpret_cast<const char*>(data.data() + name_off),
                                          name_end - name_off);
        if (ascii_iequal(entry_name, resource_name)) {
          xds_off = cand_off;
          found = true;
          break;
        }
      }
    } else {
      if (matched_txcm == txcm_index) {
        xds_off = cand_off;
        found = true;
        break;
      }
      ++matched_txcm;
    }
  }
  if (!found || xds_off + kHeaderSize > data.size()) return fail("no TXCM cube resource in XPR2");

  XdsHeader hdr;
  if (!parse_xds_header(data.subspan(xds_off, kHeaderSize), hdr, error)) return false;
  if (hdr.dimension != XdsDimension::kCube || hdr.width == 0 || hdr.width != hdr.height)
    return fail("XPR2 TXCM is not a square cubemap");

  enum class CubeMode { kLogLuv, k2101010, kBlockDxt };
  CubeMode mode = CubeMode::kLogLuv;
  Kind block_kind = Kind::k8888;
  uint32_t block_texels = 1;
  uint32_t block_bytes = 4;
  switch (hdr.format) {
    case 6:
    case 50:
      mode = CubeMode::kLogLuv;
      block_texels = 1;
      block_bytes = 4;
      break;
    case 7:
    case 54:
      mode = CubeMode::k2101010;
      block_texels = 1;
      block_bytes = 4;
      break;
    case 18:
    case 51:
      mode = CubeMode::kBlockDxt;
      block_kind = Kind::kDxt1;
      block_texels = 4;
      block_bytes = 8;
      break;
    case 19:
    case 52:
      mode = CubeMode::kBlockDxt;
      block_kind = Kind::kDxt3;
      block_texels = 4;
      block_bytes = 16;
      break;
    case 20:
    case 53:
      mode = CubeMode::kBlockDxt;
      block_kind = Kind::kDxt5;
      block_texels = 4;
      block_bytes = 16;
      break;
    default:
      return fail("unsupported XPR2 cubemap format");
  }

  std::array<uint32_t, 6> fw{};
  for (size_t i = 0; i < 6; ++i) fw[i] = load_be32(&data[xds_off + kFetchOffset + 4 * i]);
  const size_t base_addr_off = size_t(fw[1] >> 12) * 4096u;
  const size_t mip_addr_off = size_t(fw[5] >> 12) * 4096u;

  const uint32_t size = hdr.width;
  const uint32_t mask = kEndianMasks[hdr.endian & 3] & (block_bytes - 1u);
  const uint32_t log2_bb = uint32_t(std::bit_width(block_bytes) - 1);
  const uint32_t tail = (hdr.packed_mips && hdr.tiled) ? packed_level(size, size) : hdr.levels;
  const bool all_tail = hdr.packed_mips && hdr.tiled && tail == 0;
  auto align_up_size = [](size_t v, size_t a) -> size_t { return (v + a - 1u) / a * a; };

  const uint32_t base_w_blocks =
      all_tail ? std::max((1u << log2_ceil(size)) / block_texels, 1u)
               : std::max((std::max(hdr.pitch, size) + block_texels - 1u) / block_texels, 1u);
  const uint32_t base_h_blocks =
      all_tail ? std::max((1u << log2_ceil(size)) / block_texels, 1u)
               : std::max((size + block_texels - 1u) / block_texels, 1u);
  const uint32_t base_pitch = hdr.tiled ? align_up(base_w_blocks, 32) : base_w_blocks;
  const uint32_t base_rows = hdr.tiled ? align_up(base_h_blocks, 32) : base_h_blocks;
  const size_t base_face_raw = size_t(base_pitch) * base_rows * block_bytes;
  const size_t base_face_bytes = hdr.tiled ? align_up_size(base_face_raw, 4096) : base_face_raw;
  const size_t data_start = 12 + size_t(header_size);
  const size_t base_start = data_start + base_addr_off;
  if (base_start > data.size() || base_face_bytes * 6 > data.size() - base_start)
    return fail("XPR2 cubemap face data truncated");

  // Compute exact inverse of LogLuv forward matrix M (SHOWROOM_LIGHTING.md):
  //   X' = 0.2209 R + 0.1138 G + 0.0102 B
  //   Y  = 0.3390 R + 0.6780 G + 0.1130 B
  //   Z' = 0.4184 R + 0.7319 G + 0.2969 B
  double inv[3][3]{};
  if (mode == CubeMode::kLogLuv) {
    const double M[3][3] = {
        {0.2209, 0.1138, 0.0102},
        {0.3390, 0.6780, 0.1130},
        {0.4184, 0.7319, 0.2969},
    };
    const double c00 = M[1][1] * M[2][2] - M[1][2] * M[2][1];
    const double c01 = -(M[1][0] * M[2][2] - M[1][2] * M[2][0]);
    const double c02 = M[1][0] * M[2][1] - M[1][1] * M[2][0];
    const double det = M[0][0] * c00 + M[0][1] * c01 + M[0][2] * c02;
    const double id = 1.0 / det;
    inv[0][0] = c00 * id;
    inv[1][0] = c01 * id;
    inv[2][0] = c02 * id;
    inv[0][1] = -(M[0][1] * M[2][2] - M[0][2] * M[2][1]) * id;
    inv[1][1] = (M[0][0] * M[2][2] - M[0][2] * M[2][0]) * id;
    inv[2][1] = -(M[0][0] * M[2][1] - M[0][1] * M[2][0]) * id;
    inv[0][2] = (M[0][1] * M[1][2] - M[0][2] * M[1][1]) * id;
    inv[1][2] = -(M[0][0] * M[1][2] - M[0][2] * M[1][0]) * id;
    inv[2][2] = (M[0][0] * M[1][1] - M[0][1] * M[1][0]) * id;
  }

  auto decode_logluv_texel = [&](const uint8_t* raw) -> std::array<float, 3> {
    uint8_t tx[4];
    for (uint32_t i = 0; i < 4; ++i) tx[i] = raw[i ^ mask];
    uint8_t ch[4];
    for (int c = 0; c < 4; ++c) {
      const uint32_t sel = (hdr.swizzle >> (3 * c)) & 7u;
      ch[c] = sel < 4 ? tx[sel] : (sel == 5 ? 255 : 0);
    }
    const double r = double(ch[0]) / 255.0;
    const double g = std::max(double(ch[1]) / 255.0, 1e-6);
    const double bl = double(ch[2]) / 255.0;
    const double a = double(ch[3]) / 255.0;
    const double Le = 255.0 * bl + a;
    const double Y = std::exp2((Le - 127.0) * 0.5);
    const double Zp = Y / g;
    const double Xp = r * Zp;
    const float R = float(std::max(0.0, inv[0][0] * Xp + inv[0][1] * Y + inv[0][2] * Zp));
    const float G = float(std::max(0.0, inv[1][0] * Xp + inv[1][1] * Y + inv[1][2] * Zp));
    const float B = float(std::max(0.0, inv[2][0] * Xp + inv[2][1] * Y + inv[2][2] * Zp));
    return {R, G, B};
  };

  auto srgb_to_linear = [](float c) -> float {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
  };
  const float exp_scale = std::exp2(float(hdr.exp_adjust));
  auto finalize_rgb = [&](float r, float g, float b) -> std::array<float, 3> {
    if (hdr.gamma) {
      r = srgb_to_linear(r);
      g = srgb_to_linear(g);
      b = srgb_to_linear(b);
    }
    r *= exp_scale;
    g *= exp_scale;
    b *= exp_scale;
    auto clean = [](float v) -> float { return (std::isfinite(v) && v > 0.0f) ? v : 0.0f; };
    return {clean(r), clean(g), clean(b)};
  };

  auto decode_2101010_texel = [&](const uint8_t* raw) -> std::array<float, 3> {
    uint8_t b[4];
    for (uint32_t i = 0; i < 4; ++i) b[i] = raw[i ^ mask];
    const uint32_t w = load_le32(b);
    const float comps[4] = {
        float(w & 0x3FFu) / 1023.0f,
        float((w >> 10) & 0x3FFu) / 1023.0f,
        float((w >> 20) & 0x3FFu) / 1023.0f,
        float((w >> 30) & 3u) / 3.0f,
    };
    float ch[3];
    for (int c = 0; c < 3; ++c) {
      const uint32_t sel = (hdr.swizzle >> (3 * c)) & 7u;
      ch[c] = sel < 4 ? comps[sel] : (sel == 5 ? 1.0f : 0.0f);
    }
    return finalize_rgb(ch[0], ch[1], ch[2]);
  };

  struct StoredMip {
    size_t start = 0;
    size_t face_stride = 0;
    uint32_t pitch = 0;
  };
  std::vector<StoredMip> stored_mips;
  stored_mips.push_back({base_start, base_face_bytes, base_pitch});
  size_t mip_at = (mip_addr_off > 0) ? (data_start + mip_addr_off) : (base_start + base_face_bytes * 6);
  for (uint32_t s = 1; s <= std::min(hdr.levels - 1, tail); ++s) {
    const uint32_t dim_s = std::max((1u << log2_ceil(size)) >> s, 1u);
    const uint32_t dim_blocks_s = (dim_s + block_texels - 1u) / block_texels;
    const uint32_t pitch_s = hdr.tiled ? align_up(dim_blocks_s, 32) : dim_blocks_s;
    const uint32_t rows_s = hdr.tiled ? align_up(dim_blocks_s, 32) : dim_blocks_s;
    const size_t raw_stride_s = size_t(pitch_s) * rows_s * block_bytes;
    const size_t stride_s = hdr.tiled ? align_up_size(raw_stride_s, 4096) : raw_stride_s;
    stored_mips.push_back({mip_at, stride_s, pitch_s});
    mip_at += stride_s * 6;
  }

  out.size = size;
  for (uint32_t level = 0; level < hdr.levels; ++level) {
    const uint32_t stored = std::min(level, tail);
    if (stored >= stored_mips.size()) break;
    const StoredMip& sm = stored_mips[stored];
    const uint32_t m_size = std::max(size >> level, 1u);
    uint32_t ox = 0, oy = 0;
    if (level >= tail && hdr.packed_mips && hdr.tiled) packed_offset(size, size, level, block_texels, ox, oy);

    XprCubemapMip mip;
    mip.size = m_size;
    bool ok = true;
    for (uint32_t face = 0; face < 6 && ok; ++face) {
      const size_t face_off = sm.start + size_t(face) * sm.face_stride;
      if (face_off > data.size()) {
        ok = false;
        break;
      }
      auto& dst = mip.faces[face];
      dst.resize(size_t(m_size) * m_size);
      if (mode == CubeMode::kBlockDxt) {
        const uint32_t w_blocks = (m_size + block_texels - 1u) / block_texels;
        const uint32_t h_blocks = (m_size + block_texels - 1u) / block_texels;
        std::array<uint8_t, 16> blk{};
        std::array<Texel, 16> texels{};
        for (uint32_t by = 0; by < h_blocks && ok; ++by) {
          for (uint32_t bx = 0; bx < w_blocks; ++bx) {
            const size_t local_off =
                hdr.tiled ? size_t(xenos_tiled_offset_2d(int32_t(bx + ox), int32_t(by + oy), sm.pitch, log2_bb))
                          : (size_t(by + oy) * sm.pitch + (bx + ox)) * block_bytes;
            if (local_off > data.size() - face_off || data.size() - face_off - local_off < block_bytes) {
              ok = false;
              break;
            }
            const size_t off = face_off + local_off;
            for (uint32_t i = 0; i < block_bytes; ++i) blk[i] = data[off + (i ^ mask)];
            decode_block(block_kind, blk.data(), texels);
            for (uint32_t i = 0; i < 16; ++i) {
              const uint32_t tx = bx * 4u + (i & 3u);
              const uint32_t ty = by * 4u + (i >> 2);
              if (tx >= m_size || ty >= m_size) continue;
              float ch[3];
              for (int c = 0; c < 3; ++c) {
                const uint32_t sel = (hdr.swizzle >> (3 * c)) & 7u;
                ch[c] = sel < 4 ? (float(texels[i][sel]) / 255.0f) : (sel == 5 ? 1.0f : 0.0f);
              }
              dst[size_t(ty) * m_size + tx] = finalize_rgb(ch[0], ch[1], ch[2]);
            }
          }
        }
      } else {
        for (uint32_t y = 0; y < m_size && ok; ++y) {
          for (uint32_t x = 0; x < m_size; ++x) {
            const size_t local_off =
                hdr.tiled ? size_t(xenos_tiled_offset_2d(int32_t(x + ox), int32_t(y + oy), sm.pitch, log2_bb))
                          : (size_t(y + oy) * sm.pitch + (x + ox)) * block_bytes;
            if (local_off > data.size() - face_off || data.size() - face_off - local_off < block_bytes) {
              ok = false;
              break;
            }
            const size_t off = face_off + local_off;
            dst[size_t(y) * m_size + x] = (mode == CubeMode::kLogLuv) ? decode_logluv_texel(data.data() + off)
                                                                      : decode_2101010_texel(data.data() + off);
          }
        }
      }
    }
    if (!ok) {
      if (level == 0) return fail("XPR2 cubemap face data truncated");
      break;
    }
    out.mips.push_back(std::move(mip));
  }
  if (out.mips.empty()) return fail("XPR2 cubemap decoded 0 mips");
  out.faces = out.mips[0].faces;
  return true;
}

}  // namespace fh1
