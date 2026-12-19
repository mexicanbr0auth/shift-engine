#pragma once

// Android texture-format policy: which GPU format BC source textures are
// transcoded to when uploaded. Selected in the launcher settings
// (SHIFT_TEXTURE_CODEC env), gated by real device support at upload time;
// unsupported choices fall back to Auto. BC4/BC5 always stay R8/RG8 on
// Android (smaller and exact), regardless of this policy.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "third_party/zap/zap_tex.h"

namespace carview {

enum class TextureCodecMode { kAuto, kBcNative, kRgba8, kEtc2, kAstc };

inline TextureCodecMode texture_codec_mode() {
  // Not cached: launcher and game share one process, and DriveActivity
  // re-sets SHIFT_TEXTURE_CODEC on each launch. A static cache pinned the
  // first launch's mode for the whole process lifetime, so changing the
  // setting and relaunching silently kept the old format.
  const char* v = std::getenv("SHIFT_TEXTURE_CODEC");
  if (!v) return TextureCodecMode::kAuto;
  if (!std::strcmp(v, "bc")) return TextureCodecMode::kBcNative;
  if (!std::strcmp(v, "rgba8") || !std::strcmp(v, "software")) return TextureCodecMode::kRgba8;
  if (!std::strcmp(v, "etc2")) return TextureCodecMode::kEtc2;
  if (!std::strcmp(v, "astc")) return TextureCodecMode::kAstc;
  return TextureCodecMode::kAuto;
}

inline size_t block_texture_bytes(uint32_t w, uint32_t h) {
  return size_t((w + 3) / 4) * ((h + 3) / 4) * 16;
}

// ---- ETC2 RGBA8 encoder (EAC alpha + ETC2 RGB individual/differential) ----
namespace etc2_detail {
inline constexpr int kModifier[8][4] = {{2, 8, -2, -8},   {5, 17, -5, -17},
                                        {9, 29, -9, -29}, {13, 42, -13, -42},
                                        {18, 60, -18, -60}, {24, 80, -24, -80},
                                        {33, 106, -33, -106}, {47, 183, -47, -183}};
inline constexpr int kAlphaModifier[16][8] = {
    {-3, -6, -9, -15, 2, 5, 8, 14},     {-3, -7, -10, -13, 2, 6, 9, 12},
    {-2, -5, -8, -13, 1, 4, 7, 12},     {-2, -4, -6, -13, 1, 3, 5, 12},
    {-3, -6, -8, -12, 2, 5, 7, 11},     {-3, -7, -9, -11, 2, 6, 8, 10},
    {-4, -7, -8, -11, 3, 6, 7, 10},     {-3, -5, -8, -11, 2, 4, 7, 10},
    {-2, -6, -8, -10, 1, 5, 7, 9},      {-2, -5, -8, -10, 1, 4, 7, 9},
    {-2, -4, -8, -10, 1, 3, 7, 9},      {-2, -5, -7, -10, 1, 4, 6, 9},
    {-3, -4, -7, -10, 2, 3, 6, 9},      {-1, -2, -3, -10, 0, 1, 2, 9},
    {-4, -6, -8, -9, 3, 5, 7, 8},       {-3, -5, -7, -9, 2, 4, 6, 8}};
inline int clamp255(int v) { return std::clamp(v, 0, 255); }
inline int expand4(int v) { return (v << 4) | v; }
inline int expand5(int v) { return (v << 3) | (v >> 2); }
}  // namespace etc2_detail

inline void encode_etc2_rgba_block(const uint8_t px[16][4], uint8_t out[16]) {
  using namespace etc2_detail;
  // --- alpha (EAC) ---
  int amin = 255, amax = 0, asum = 0;
  for (int i = 0; i < 16; ++i) {
    amin = std::min(amin, int(px[i][3]));
    amax = std::max(amax, int(px[i][3]));
    asum += px[i][3];
  }
  // Fast search: base near the mean, multiplier from the alpha range.
  // The exhaustive search cost minutes per 1024^2 texture on a phone and
  // presented as a black screen while the world loaded.
  int best_err = INT32_MAX, best_base = asum / 16, best_mult = 1, best_table = 0;
  uint8_t best_idx[16]{};
  const int range = amax - amin;
  const int mult0 = std::clamp((range + 14) / 15, 1, 15);
  for (int base = asum / 16; base <= asum / 16; ++base) {
    for (int mult = mult0; mult <= std::min(15, mult0 + 1); ++mult) {
      for (int table = 0; table < 16; ++table) {
        int err = 0;
        uint8_t idx[16];
        for (int i = 0; i < 16; ++i) {
          int bi = 0, be = INT32_MAX;
          for (int k = 0; k < 8; ++k) {
            const int v = clamp255(base + kAlphaModifier[table][k] * mult);
            const int e = (v - px[i][3]) * (v - px[i][3]);
            if (e < be) { be = e; bi = k; }
          }
          idx[i] = uint8_t(bi);
          err += be;
          if (err >= best_err) break;
        }
        if (err < best_err) {
          best_err = err; best_base = base; best_mult = mult; best_table = table;
          std::memcpy(best_idx, idx, 16);
        }
      }
    }
  }
  uint64_t alpha_block = (uint64_t(best_base) << 56) | (uint64_t(best_mult) << 52) |
                         (uint64_t(best_table) << 48);
  // EAC texel order matches ETC column-major order.
  for (int i = 0; i < 16; ++i) {
    const int x = i % 4, y = i / 4;
    const int pos = x * 4 + y;
    alpha_block |= uint64_t(best_idx[i]) << (45 - 3 * pos);
  }
  for (int i = 0; i < 8; ++i) out[i] = uint8_t(alpha_block >> (56 - 8 * i));

  // --- RGB (ETC2 individual / differential) ---
  struct Candidate {
    int err = INT32_MAX;
    uint64_t block = 0;
  };
  Candidate best;
  for (int flip = 0; flip <= 1; ++flip) {
    // Subblock pixel lists.
    int sub[2][8], sub_n[2] = {0, 0};
    for (int i = 0; i < 16; ++i) {
      const int x = i % 4, y = i / 4;
      const int s = flip ? (y >= 2) : (x >= 2);
      sub[s][sub_n[s]++] = i;
    }
    auto fit_sub = [&](const int* list, int n, const int base_rgb[3], int table,
                       uint8_t* idx_out) {
      int err = 0;
      for (int j = 0; j < n; ++j) {
        int bi = 0, be = INT32_MAX;
        for (int k = 0; k < 4; ++k) {
          int e = 0;
          for (int c = 0; c < 3; ++c) {
            const int v = clamp255(base_rgb[c] + kModifier[table][k]);
            e += (v - px[list[j]][c]) * (v - px[list[j]][c]);
          }
          if (e < be) { be = e; bi = k; }
        }
        idx_out[list[j]] = uint8_t(bi);
        err += be;
      }
      return err;
    };
    auto pack_indices = [&](const uint8_t idx[16]) {
      uint32_t msb = 0, lsb = 0;
      for (int i = 0; i < 16; ++i) {
        const int x = i % 4, y = i / 4;
        const int pos = x * 4 + y;  // ETC column-major bit order
        // Modifier index encoding: value = (msb<<1)|lsb mapped through
        // {0:+a, 1:+b, 2:-a, 3:-b} as stored bits (msb,lsb):
        // +a=(0,0) +b=(0,1) -a=(1,0) -b=(1,1) in our table order.
        const int m = idx[i] < 2 ? idx[i] : idx[i] + 2;  // 0,1,4,5 -> bits below
        const int b_msb = (m >> 2) & 1, b_lsb = m & 1;
        msb |= uint32_t(b_msb) << (15 - pos);
        lsb |= uint32_t(b_lsb) << (15 - pos);
      }
      return (uint64_t(msb) << 16) | lsb;
    };
      const auto table_candidates = [&](int s) {
        int lo = 255, hi = 0;
        for (int j = 0; j < sub_n[s]; ++j)
          for (int c = 0; c < 3; ++c) {
            lo = std::min(lo, int(px[sub[s][j]][c]));
            hi = std::max(hi, int(px[sub[s][j]][c]));
          }
        const int want = (hi - lo) / 2;
        int best_t = 0;
        for (int t = 0; t < 8; ++t)
          if (std::abs(kModifier[t][1] - want) < std::abs(kModifier[best_t][1] - want)) best_t = t;
        return best_t;
      };
      const int cand0 = table_candidates(0), cand1 = table_candidates(1);
    // Individual mode: 4-bit bases per subblock.
    {
      int bases[2][3];
      for (int s = 0; s < 2; ++s)
        for (int c = 0; c < 3; ++c) {
          int sum = 0;
          for (int j = 0; j < sub_n[s]; ++j) sum += px[sub[s][j]][c];
          bases[s][c] = std::clamp((sum / sub_n[s] + 8) / 17, 0, 15);
        }
      for (int t0 = std::max(0, cand0 - 1); t0 <= std::min(7, cand0 + 1); ++t0)
        for (int t1 = std::max(0, cand1 - 1); t1 <= std::min(7, cand1 + 1); ++t1) {
          uint8_t idx[16]{};
          int e = 0;
          for (int s = 0; s < 2; ++s) {
            const int rgb[3] = {expand4(bases[s][0]), expand4(bases[s][1]), expand4(bases[s][2])};
            e += fit_sub(sub[s], sub_n[s], rgb, s ? t1 : t0, idx);
          }
          if (e < best.err) {
            uint64_t blk = 0;
            blk |= uint64_t(bases[0][0]) << 60 | uint64_t(bases[1][0]) << 56;
            blk |= uint64_t(bases[0][1]) << 52 | uint64_t(bases[1][1]) << 48;
            blk |= uint64_t(bases[0][2]) << 44 | uint64_t(bases[1][2]) << 40;
            blk |= uint64_t(t0) << 37 | uint64_t(t1) << 34 | uint64_t(flip) << 32;
            blk |= pack_indices(idx);
            best = {e, blk};
          }
        }
    }
    // Differential mode: 5-bit base + signed 3-bit deltas.
    {
      int avg[2][3];
      for (int s = 0; s < 2; ++s)
        for (int c = 0; c < 3; ++c) {
          int sum = 0;
          for (int j = 0; j < sub_n[s]; ++j) sum += px[sub[s][j]][c];
          avg[s][c] = sum / sub_n[s];
        }
      int base5[3], delta[3];
      bool ok = true;
      for (int c = 0; c < 3; ++c) {
        base5[c] = std::clamp((avg[0][c] * 31 + 127) / 255, 0, 31);
        const int want = std::clamp((avg[1][c] * 31 + 127) / 255, 0, 31);
        delta[c] = want - base5[c];
        if (delta[c] < -4 || delta[c] > 3) ok = false;
      }
      if (ok) {
        for (int t0 = std::max(0, cand0 - 1); t0 <= std::min(7, cand0 + 1); ++t0)
          for (int t1 = std::max(0, cand1 - 1); t1 <= std::min(7, cand1 + 1); ++t1) {
            uint8_t idx[16]{};
            int e = 0;
            for (int s = 0; s < 2; ++s) {
              const int rgb[3] = {expand5(base5[0] + (s ? delta[0] : 0)),
                                  expand5(base5[1] + (s ? delta[1] : 0)),
                                  expand5(base5[2] + (s ? delta[2] : 0))};
              e += fit_sub(sub[s], sub_n[s], rgb, s ? t1 : t0, idx);
            }
            if (e < best.err) {
              uint64_t blk = 0;
              blk |= uint64_t(base5[0]) << 59 | uint64_t(delta[0] & 7) << 56;
              blk |= uint64_t(base5[1]) << 51 | uint64_t(delta[1] & 7) << 48;
              blk |= uint64_t(base5[2]) << 43 | uint64_t(delta[2] & 7) << 40;
              blk |= uint64_t(t0) << 37 | uint64_t(t1) << 34 | uint64_t(flip) << 32 |
                     uint64_t(1) << 33;  // diff bit
              blk |= pack_indices(idx);
              best = {e, blk};
            }
          }
      }
    }
  }
  for (int i = 0; i < 8; ++i) out[8 + i] = uint8_t(best.block >> (56 - 8 * i));
}

// Encoders run on up to 2 threads by block-row bands, and at most 2 encodes
// run at once process-wide: scene/world loaders already transcode from
// several worker threads, so per-texture fan-out oversubscribed the CPU
// (workers x 4 encode threads) and first load presented as a black screen
// with no texture completing on Mali-G57/G710. Small textures stay
// single-threaded; thread spawn would cost more than the encode.
inline unsigned codec_threads(uint32_t block_rows) {
  if (block_rows < 64) return 1;
  const unsigned hw = std::thread::hardware_concurrency();
  return std::max(1u, std::min({2u, hw ? hw : 1u, block_rows}));
}

struct EncodeSlot {
  EncodeSlot() {
    static std::mutex mutex;
    static std::condition_variable cv;
    static int active = 0;
    mutex_ = &mutex;
    cv_ = &cv;
    active_ = &active;
    std::unique_lock lock(mutex);
    cv.wait(lock, [&] { return active < 2; });
    ++active;
  }
  ~EncodeSlot() {
    {
      std::lock_guard lock(*mutex_);
      --*active_;
    }
    cv_->notify_one();
  }
  EncodeSlot(const EncodeSlot&) = delete;
  EncodeSlot& operator=(const EncodeSlot&) = delete;
  std::mutex* mutex_;
  std::condition_variable* cv_;
  int* active_;
};

inline std::vector<uint8_t> encode_etc2_rgba(const uint8_t* rgba, uint32_t w, uint32_t h) {
  EncodeSlot slot;
  std::vector<uint8_t> out(block_texture_bytes(w, h));
  const uint32_t rows = (h + 3) / 4, cols = (w + 3) / 4;
  auto band = [&](uint32_t row_begin, uint32_t row_end) {
    for (uint32_t by = row_begin; by < row_end; ++by)
      for (uint32_t bx = 0; bx < cols; ++bx) {
        uint8_t px[16][4];
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 4; ++x) {
            const uint32_t sx = std::min(bx * 4 + x, w - 1), sy = std::min(by * 4 + y, h - 1);
            std::memcpy(px[y * 4 + x], rgba + (size_t(sy) * w + sx) * 4, 4);
          }
        encode_etc2_rgba_block(px, out.data() + (size_t(by) * cols + bx) * 16);
      }
  };
  const unsigned threads = codec_threads(rows);
  if (threads == 1) {
    band(0, rows);
  } else {
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
      pool.emplace_back(band, rows * t / threads, rows * (t + 1) / threads);
    for (auto& th : pool) th.join();
  }
  return out;
}

inline std::vector<uint8_t> encode_astc_4x4(const uint8_t* rgba, uint32_t w, uint32_t h) {
  EncodeSlot slot;
  std::vector<uint8_t> out(block_texture_bytes(w, h));
  const uint32_t rows = (h + 3) / 4, cols = (w + 3) / 4;
  auto band = [&](uint32_t row_begin, uint32_t row_end) {
    if (row_begin >= row_end) return;
    const uint32_t y0 = row_begin * 4;
    const uint32_t band_h = std::min(h, row_end * 4) - y0;
    zap_astc_encode(rgba + size_t(y0) * w * 4, int(w), int(band_h), size_t(w) * 4,
                    out.data() + size_t(row_begin) * cols * 16);
  };
  const unsigned threads = codec_threads(rows);
  if (threads == 1) {
    band(0, rows);
  } else {
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
      pool.emplace_back(band, rows * t / threads, rows * (t + 1) / threads);
    for (auto& th : pool) th.join();
  }
  return out;
}

}  // namespace carview
