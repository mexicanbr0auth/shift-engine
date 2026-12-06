#include "cars/livery_compositor.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <locale>
#include <sstream>
#include <thread>

namespace cars::livery {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr int kMaxGroupRecursionDepth = 16;

constexpr bool is_valid_side(VinylSide side) noexcept {
  return static_cast<size_t>(side) < kVinylSideCount;
}

std::string to_lower_ascii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

// Squared distance from point (px, py) to line segment (ax, ay)-(bx, by).
inline float sd_segment_sq(float px, float py, float ax, float ay, float bx, float by) noexcept {
  const float pax = px - ax;
  const float pay = py - ay;
  const float bax = bx - ax;
  const float bay = by - ay;
  const float denom = bax * bax + bay * bay;
  const float h = denom > 1e-8f ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
  const float dx = pax - bax * h;
  const float dy = pay - bay * h;
  return dx * dx + dy * dy;
}

// Evaluates crisp motorsport block digit SDF (negative inside stroke) in local [-0.5, 0.5]^2.
float sd_racing_digit(int digit, float x, float y) noexcept {
  constexpr float kL = -0.34f;
  constexpr float kR = 0.34f;
  constexpr float kT = -0.40f;
  constexpr float kM = 0.00f;
  constexpr float kB = 0.40f;
  constexpr float kStroke = 0.095f;

  float d2 = 100.0f;
  auto seg = [&](float ax, float ay, float bx, float by) {
    const float s2 = sd_segment_sq(x, y, ax, ay, bx, by);
    if (s2 < d2) d2 = s2;
  };

  switch (digit) {
    case 0:
      seg(kL, kT, kR, kT);
      seg(kR, kT, kR, kB);
      seg(kR, kB, kL, kB);
      seg(kL, kB, kL, kT);
      break;
    case 1:
      seg(0.06f, kT, 0.06f, kB);
      seg(-0.18f, kT + 0.16f, 0.06f, kT);
      seg(-0.22f, kB, 0.30f, kB);
      break;
    case 2:
      seg(kL, kT, kR, kT);
      seg(kR, kT, kR, kM);
      seg(kR, kM, kL, kM);
      seg(kL, kM, kL, kB);
      seg(kL, kB, kR, kB);
      break;
    case 3:
      seg(kL, kT, kR, kT);
      seg(kR, kT, kR, kB);
      seg(kL, kM, kR, kM);
      seg(kL, kB, kR, kB);
      break;
    case 4:
      seg(kL, kT, kL, kM);
      seg(kL, kM, kR, kM);
      seg(kR, kT, kR, kB);
      break;
    case 5:
      seg(kR, kT, kL, kT);
      seg(kL, kT, kL, kM);
      seg(kL, kM, kR, kM);
      seg(kR, kM, kR, kB);
      seg(kR, kB, kL, kB);
      break;
    case 6:
      seg(kR, kT, kL, kT);
      seg(kL, kT, kL, kB);
      seg(kL, kM, kR, kM);
      seg(kR, kM, kR, kB);
      seg(kL, kB, kR, kB);
      break;
    case 7:
      seg(kL, kT, kR, kT);
      seg(kR, kT, -0.08f, kB);
      break;
    case 8:
      seg(kL, kT, kR, kT);
      seg(kL, kM, kR, kM);
      seg(kL, kB, kR, kB);
      seg(kL, kT, kL, kB);
      seg(kR, kT, kR, kB);
      break;
    case 9:
      seg(kL, kT, kR, kT);
      seg(kL, kT, kL, kM);
      seg(kL, kM, kR, kM);
      seg(kR, kT, kR, kB);
      seg(kL, kB, kR, kB);
      break;
    default:
      break;
  }
  return std::sqrt(d2) - kStroke;
}

// Signed distance to rounded rectangle centered at (0,0) with half-extents (hx, hy) and radius r.
inline float sd_rounded_box(float x, float y, float hx, float hy, float r) noexcept {
  const float qx = std::fabs(x) - (hx - r);
  const float qy = std::fabs(y) - (hy - r);
  const float ox = std::max(qx, 0.0f);
  const float oy = std::max(qy, 0.0f);
  return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

constexpr float kTwoPi = 2.0f * kPi;
constexpr float kInvTwoPi = 1.0f / kTwoPi;

// Fast continuous sine approximation (max error ~0.001, zero libm calls).
inline float fast_sin(float x) noexcept {
  const float turns = x * kInvTwoPi;
  const int k = static_cast<int>(turns >= 0.0f ? (turns + 0.5f) : (turns - 0.5f));
  const float xr = x - static_cast<float>(k) * kTwoPi;
  constexpr float kB = 4.0f / kPi;
  constexpr float kC = -4.0f / (kPi * kPi);
  const float y = kB * xr + kC * xr * std::fabs(xr);
  return 0.225f * (y * std::fabs(y) - y) + y;
}

// Precomputed 5-pointed star arm directions (sin, -cos) for k=0..4 (top point at (0, -1)).
struct StarArm {
  float dx;
  float dy;
};
constexpr std::array<StarArm, 5> kStarArms = {{
    {0.0f, -1.0f},
    {0.951056516f, -0.309016994f},
    {0.587785252f, 0.809016994f},
    {-0.587785252f, 0.809016994f},
    {-0.951056516f, -0.309016994f},
}};
// Edge normal for outer R=0.50, inner r=0.20 at sector pi/5:
// ex = 0.20*sin(36 deg) = 0.11755705, ey = 0.20*cos(36 deg) - 0.50 = -0.33819660, |E| = 0.35804675
constexpr float kStarNx = -0.94456003f;
constexpr float kStarNy = -0.32832878f;

// Blends one pixel using fast-paths for opaque src, empty dst, and opaque dst.
inline void blend_pixel_alpha(uint8_t* dst, uint8_t& fmask, uint8_t sr_u8, uint8_t sg_u8, uint8_t sb_u8,
                              float sr, float sg, float sb, float sa, uint8_t finish_u8) noexcept {
  if (sa <= 1e-4f) return;
  if (sa >= 0.996f) {
    dst[0] = sr_u8;
    dst[1] = sg_u8;
    dst[2] = sb_u8;
    dst[3] = 255u;
    fmask = finish_u8;
    return;
  }
  const uint8_t da_u8 = dst[3];
  if (da_u8 == 0u) {
    dst[0] = sr_u8;
    dst[1] = sg_u8;
    dst[2] = sb_u8;
    dst[3] = static_cast<uint8_t>(sa * 255.0f + 0.5f);
    if (sa >= 0.25f) fmask = finish_u8;
    return;
  }
  if (da_u8 == 255u) {
    const uint32_t w = static_cast<uint32_t>(sa * 256.0f + 0.5f);
    const uint32_t inv_w = 256u - w;
    dst[0] = static_cast<uint8_t>((sr_u8 * w + dst[0] * inv_w + 128u) >> 8);
    dst[1] = static_cast<uint8_t>((sg_u8 * w + dst[1] * inv_w + 128u) >> 8);
    dst[2] = static_cast<uint8_t>((sb_u8 * w + dst[2] * inv_w + 128u) >> 8);
    if (sa >= 0.25f) fmask = finish_u8;
    return;
  }
  const float da = static_cast<float>(da_u8) * (1.0f / 255.0f);
  const float inv_sa = 1.0f - sa;
  const float oa = sa + da * inv_sa;
  const float inv_oa = 1.0f / oa;
  const float w_dst = da * inv_sa;
  dst[0] = static_cast<uint8_t>(std::clamp((sr * sa + static_cast<float>(dst[0]) * w_dst) * inv_oa, 0.0f, 255.0f) + 0.5f);
  dst[1] = static_cast<uint8_t>(std::clamp((sg * sa + static_cast<float>(dst[1]) * w_dst) * inv_oa, 0.0f, 255.0f) + 0.5f);
  dst[2] = static_cast<uint8_t>(std::clamp((sb * sa + static_cast<float>(dst[2]) * w_dst) * inv_oa, 0.0f, 255.0f) + 0.5f);
  dst[3] = static_cast<uint8_t>(std::clamp(oa * 255.0f, 0.0f, 255.0f) + 0.5f);
  if (sa >= 0.25f) fmask = finish_u8;
}

inline void blend_pixel_mode(uint8_t* dst, uint8_t& fmask, VinylBlendMode mode, uint8_t sr_u8, uint8_t sg_u8,
                             uint8_t sb_u8, float sr, float sg, float sb, float sa, uint8_t finish_u8,
                             uint8_t base_finish_u8) noexcept {
  if (sa <= 1e-4f) return;
  switch (mode) {
    case VinylBlendMode::kAlpha:
      blend_pixel_alpha(dst, fmask, sr_u8, sg_u8, sb_u8, sr, sg, sb, sa, finish_u8);
      return;
    case VinylBlendMode::kAdditive: {
      const float da = static_cast<float>(dst[3]) * (1.0f / 255.0f);
      const float oa = sa + da * (1.0f - sa);
      if (oa <= 1e-5f) return;
      const float inv_oa = 1.0f / oa;
      dst[0] = static_cast<uint8_t>(std::clamp((static_cast<float>(dst[0]) * da + sr * sa) * inv_oa, 0.0f, 255.0f) + 0.5f);
      dst[1] = static_cast<uint8_t>(std::clamp((static_cast<float>(dst[1]) * da + sg * sa) * inv_oa, 0.0f, 255.0f) + 0.5f);
      dst[2] = static_cast<uint8_t>(std::clamp((static_cast<float>(dst[2]) * da + sb * sa) * inv_oa, 0.0f, 255.0f) + 0.5f);
      dst[3] = static_cast<uint8_t>(std::clamp(oa * 255.0f, 0.0f, 255.0f) + 0.5f);
      if (sa >= 0.25f) fmask = finish_u8;
      return;
    }
    case VinylBlendMode::kMultiply: {
      const float da = static_cast<float>(dst[3]) * (1.0f / 255.0f);
      const float oa = sa + da * (1.0f - sa);
      if (oa <= 1e-5f) return;
      const float inv_oa = 1.0f / oa;
      const float sr_n = sr * (1.0f / 255.0f);
      const float sg_n = sg * (1.0f / 255.0f);
      const float sb_n = sb * (1.0f / 255.0f);
      const float dr = static_cast<float>(dst[0]);
      const float dg = static_cast<float>(dst[1]);
      const float db = static_cast<float>(dst[2]);
      const float sa_da = sa * da;
      const float sa_1mda = sa * (1.0f - da);
      const float da_1msa = da * (1.0f - sa);
      const float out_r = (sa_da * (dr * sr_n) + sa_1mda * sr + da_1msa * dr) * inv_oa;
      const float out_g = (sa_da * (dg * sg_n) + sa_1mda * sg + da_1msa * dg) * inv_oa;
      const float out_b = (sa_da * (db * sb_n) + sa_1mda * sb + da_1msa * db) * inv_oa;
      dst[0] = static_cast<uint8_t>(std::clamp(out_r, 0.0f, 255.0f) + 0.5f);
      dst[1] = static_cast<uint8_t>(std::clamp(out_g, 0.0f, 255.0f) + 0.5f);
      dst[2] = static_cast<uint8_t>(std::clamp(out_b, 0.0f, 255.0f) + 0.5f);
      dst[3] = static_cast<uint8_t>(std::clamp(oa * 255.0f, 0.0f, 255.0f) + 0.5f);
      if (sa >= 0.25f) fmask = finish_u8;
      return;
    }
    case VinylBlendMode::kMaskCutout: {
      const float da = static_cast<float>(dst[3]) * (1.0f / 255.0f);
      const float oa = da * (1.0f - sa);
      const uint8_t oa_u8 = static_cast<uint8_t>(std::clamp(oa * 255.0f, 0.0f, 255.0f) + 0.5f);
      dst[3] = oa_u8;
      if (oa_u8 == 0u) {
        dst[0] = 0u;
        dst[1] = 0u;
        dst[2] = 0u;
      }
      if (oa < 0.25f) fmask = base_finish_u8;
      return;
    }
  }
}

struct RasterState {
  uint8_t* rgba = nullptr;
  uint8_t* finish_mask = nullptr;
  uint32_t res = 0;
  int min_x = 0, max_x = -1, min_y = 0, max_y = -1;
  float u_origin = 0.0f, v_origin = 0.0f;
  float du_dx = 0.0f, du_dy = 0.0f;
  float dv_dx = 0.0f, dv_dy = 0.0f;
  float aa_u = 1e-4f, aa_v = 1e-4f, aa_r = 1e-4f;
  float inv_aa_u = 1e4f, inv_aa_v = 1e4f, inv_aa_r = 1e4f;
  VinylBlendMode blend = VinylBlendMode::kAlpha;
  uint8_t sr_u8 = 255u, sg_u8 = 255u, sb_u8 = 255u;
  float sr = 255.0f, sg = 255.0f, sb = 255.0f;
  float layer_a = 1.0f;
  uint8_t finish_u8 = 0u;
  uint8_t base_finish_u8 = 0u;
};

// Analytically clips horizontal span k in [0..max_k] to |u0 + k*du| <= u_lim and |v0 + k*dv| <= v_lim.
inline bool clip_obb_span(int max_k, float u0, float du, float u_lim, float v0, float dv, float v_lim,
                          int& k_start, int& k_end) noexcept {
  float f0 = 0.0f;
  float f1 = static_cast<float>(max_k);
  auto clip_axis = [&](float p0, float dp, float lim) noexcept -> bool {
    if (std::fabs(dp) <= 1e-7f) return std::fabs(p0) <= lim;
    const float inv_dp = 1.0f / dp;
    float t0 = (-lim - p0) * inv_dp;
    float t1 = (lim - p0) * inv_dp;
    if (t0 > t1) std::swap(t0, t1);
    if (t0 > f0) f0 = t0;
    if (t1 < f1) f1 = t1;
    return f0 <= f1;
  };
  if (!clip_axis(u0, du, u_lim) || !clip_axis(v0, dv, v_lim)) return false;
  k_start = std::max(0, static_cast<int>(std::ceil(f0)));
  k_end = std::min(max_k, static_cast<int>(std::floor(f1)));
  return k_start <= k_end;
}

template <typename CoverageFn>
void rasterize_monochrome(const RasterState& st, CoverageFn&& eval_cov) {
  const float u_limit = 0.5f + st.aa_u;
  const float v_limit = 0.5f + st.aa_v;
  const int max_k = st.max_x - st.min_x;
  if (st.blend == VinylBlendMode::kAlpha) {
    for (int py = st.min_y; py <= st.max_y; ++py) {
      const float dy = static_cast<float>(py - st.min_y);
      const float u_row = st.u_origin + dy * st.du_dy;
      const float v_row = st.v_origin + dy * st.dv_dy;
      int k0 = 0, k1 = max_k;
      if (!clip_obb_span(max_k, u_row, st.du_dx, u_limit, v_row, st.dv_dx, v_limit, k0, k1)) continue;
      float u = u_row + static_cast<float>(k0) * st.du_dx;
      float v = v_row + static_cast<float>(k0) * st.dv_dx;
      const size_t row_base = static_cast<size_t>(py) * st.res + static_cast<size_t>(st.min_x);
      for (int k = k0; k <= k1; ++k, u += st.du_dx, v += st.dv_dx) {
        const float cov = eval_cov(u, v);
        if (cov <= 1e-4f) continue;
        const size_t idx = row_base + static_cast<size_t>(k);
        blend_pixel_alpha(st.rgba + idx * 4u, st.finish_mask[idx], st.sr_u8, st.sg_u8, st.sb_u8,
                          st.sr, st.sg, st.sb, cov * st.layer_a, st.finish_u8);
      }
    }
  } else {
    for (int py = st.min_y; py <= st.max_y; ++py) {
      const float dy = static_cast<float>(py - st.min_y);
      const float u_row = st.u_origin + dy * st.du_dy;
      const float v_row = st.v_origin + dy * st.dv_dy;
      int k0 = 0, k1 = max_k;
      if (!clip_obb_span(max_k, u_row, st.du_dx, u_limit, v_row, st.dv_dx, v_limit, k0, k1)) continue;
      float u = u_row + static_cast<float>(k0) * st.du_dx;
      float v = v_row + static_cast<float>(k0) * st.dv_dx;
      const size_t row_base = static_cast<size_t>(py) * st.res + static_cast<size_t>(st.min_x);
      for (int k = k0; k <= k1; ++k, u += st.du_dx, v += st.dv_dx) {
        const float cov = eval_cov(u, v);
        if (cov <= 1e-4f) continue;
        const size_t idx = row_base + static_cast<size_t>(k);
        blend_pixel_mode(st.rgba + idx * 4u, st.finish_mask[idx], st.blend, st.sr_u8, st.sg_u8, st.sb_u8,
                         st.sr, st.sg, st.sb, cov * st.layer_a, st.finish_u8, st.base_finish_u8);
      }
    }
  }
}

void stamp_group_recursive(LiveryDocument& doc, const VinylGroup& group, VinylSide side,
                           float cx, float cy, float sx, float sy, float rot_deg,
                           int depth, size_t& added) {
  if (depth > kMaxGroupRecursionDepth || !is_valid_side(side)) return;
  const float rad = rot_deg * kDegToRad;
  const float c = std::cos(rad);
  const float s = std::sin(rad);
  const float abs_sx = std::fabs(sx);
  const float abs_sy = std::fabs(sy);
  const bool neg_x = sx < 0.0f;
  const bool neg_y = sy < 0.0f;

  for (const VinylLayer& src : group.layers) {
    const float lx = (src.x - 0.5f) * sx;
    const float ly = (src.y - 0.5f) * sy;
    VinylLayer dst = src;
    dst.side = side;
    dst.x = cx + lx * c - ly * s;
    dst.y = cy + lx * s + ly * c;
    dst.scale_x = src.scale_x * abs_sx;
    dst.scale_y = src.scale_y * abs_sy;
    dst.rotation_deg = src.rotation_deg + rot_deg;
    if (neg_x) {
      dst.mirror_x = !dst.mirror_x;
      dst.skew_x = -dst.skew_x;
    }
    if (neg_y) {
      dst.mirror_y = !dst.mirror_y;
      dst.skew_x = -dst.skew_x;
    }
    if (!doc.add_layer(dst)) return;
    ++added;
  }

  for (const VinylGroup& child : group.child_groups) {
    const float ox = child.offset_x * sx;
    const float oy = child.offset_y * sy;
    const float child_cx = cx + ox * c - oy * s;
    const float child_cy = cy + ox * s + oy * c;
    stamp_group_recursive(doc, child, side, child_cx, child_cy, sx * child.scale_x, sy * child.scale_y,
                          rot_deg + child.rotation_deg, depth + 1, added);
  }
}

// Escapes a string with quotes so spaces, backslashes, and quotes survive text serialization.
std::string quote_string(std::string_view sv) {
  std::string out;
  out.reserve(sv.size() + 2);
  out.push_back('"');
  for (char ch : sv) {
    if (ch == '\\' || ch == '"') {
      out.push_back('\\');
      out.push_back(ch);
    } else if (ch == '\n') {
      out.append("\\n");
    } else if (ch == '\r') {
      out.append("\\r");
    } else {
      out.push_back(ch);
    }
  }
  out.push_back('"');
  return out;
}

bool parse_quoted_string(std::string_view& line, std::string& out) {
  while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
  if (line.empty() || line.front() != '"') return false;
  line.remove_prefix(1);
  out.clear();
  while (!line.empty()) {
    const char ch = line.front();
    line.remove_prefix(1);
    if (ch == '"') return true;
    if (ch == '\\') {
      if (line.empty()) return false;
      const char esc = line.front();
      line.remove_prefix(1);
      if (esc == 'n') out.push_back('\n');
      else if (esc == 'r') out.push_back('\r');
      else out.push_back(esc);
    } else {
      out.push_back(ch);
    }
  }
  return false;
}

std::string fmt_float(float v) {
  char buf[32];
  const auto res = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general, 9);
  if (res.ec == std::errc{}) return std::string(buf, res.ptr);
  std::snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(v));
  return std::string(buf);
}

bool next_token(std::string_view& line, std::string_view& tok) {
  while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
  if (line.empty()) return false;
  size_t pos = 0;
  while (pos < line.size() && line[pos] != ' ' && line[pos] != '\t') ++pos;
  tok = line.substr(0, pos);
  line.remove_prefix(pos);
  return true;
}

template <typename Float>
bool parse_float_tok(std::string_view& line, Float& out) {
  std::string_view tok;
  if (!next_token(line, tok)) return false;
  Float val = 0;
  if constexpr (requires { std::from_chars(tok.data(), tok.data() + tok.size(), val); }) {
    const auto res = std::from_chars(tok.data(), tok.data() + tok.size(), val);
    if (res.ec != std::errc{} || res.ptr != tok.data() + tok.size()) return false;
  } else {
    // Android NDK r27's libc++ omits floating-point from_chars.
    if (tok.front() == '+') return false;
    std::istringstream input{std::string(tok)};
    input.imbue(std::locale::classic());
    if (!(input >> std::noskipws >> val) || !input.eof()) return false;
  }
  if (!std::isfinite(val)) return false;
  out = val;
  return true;
}

template <typename IntT>
bool parse_int_tok(std::string_view& line, IntT& out) {
  std::string_view tok;
  if (!next_token(line, tok)) return false;
  IntT val = 0;
  const auto res = std::from_chars(tok.data(), tok.data() + tok.size(), val);
  if (res.ec != std::errc{} || res.ptr != tok.data() + tok.size()) return false;
  out = val;
  return true;
}

void write_layer_line(std::string& out, std::string_view tag, const VinylLayer& l) {
  out.append(tag);
  out.push_back(' ');
  out.append(std::to_string(static_cast<unsigned>(l.side)));
  out.push_back(' ');
  out.append(std::to_string(static_cast<unsigned>(l.shape)));
  out.push_back(' ');
  out.append(std::to_string(static_cast<unsigned>(l.blend)));
  out.push_back(' ');
  out.append(std::to_string(static_cast<unsigned>(l.finish)));
  out.push_back(' ');
  out.append(fmt_float(l.x));
  out.push_back(' ');
  out.append(fmt_float(l.y));
  out.push_back(' ');
  out.append(fmt_float(l.scale_x));
  out.push_back(' ');
  out.append(fmt_float(l.scale_y));
  out.push_back(' ');
  out.append(fmt_float(l.rotation_deg));
  out.push_back(' ');
  out.append(fmt_float(l.skew_x));
  out.push_back(' ');
  out.append(fmt_float(l.rgba[0]));
  out.push_back(' ');
  out.append(fmt_float(l.rgba[1]));
  out.push_back(' ');
  out.append(fmt_float(l.rgba[2]));
  out.push_back(' ');
  out.append(fmt_float(l.rgba[3]));
  out.push_back(' ');
  out.append(std::to_string(l.number_value));
  out.push_back(' ');
  out.append(std::to_string(l.custom_stamp_id));
  out.push_back(' ');
  out.push_back(l.mirror_x ? '1' : '0');
  out.push_back(' ');
  out.push_back(l.mirror_y ? '1' : '0');
  out.push_back(' ');
  out.push_back(l.visible ? '1' : '0');
  out.push_back('\n');
}

bool parse_layer_fields(std::string_view rest, VinylLayer& out) {
  unsigned side_u = 0, shape_u = 0, blend_u = 0, finish_u = 0;
  unsigned mx = 0, my = 0, vis = 0;
  if (!parse_int_tok(rest, side_u) || !parse_int_tok(rest, shape_u) || !parse_int_tok(rest, blend_u) ||
      !parse_int_tok(rest, finish_u)) {
    return false;
  }
  if (side_u >= kVinylSideCount || shape_u > static_cast<unsigned>(VinylShapeKind::kCustomStamp) ||
      blend_u > static_cast<unsigned>(VinylBlendMode::kMaskCutout) ||
      finish_u > static_cast<unsigned>(VinylFinish::kChrome)) {
    return false;
  }
  if (!parse_float_tok(rest, out.x) || !parse_float_tok(rest, out.y) ||
      !parse_float_tok(rest, out.scale_x) || !parse_float_tok(rest, out.scale_y) ||
      !parse_float_tok(rest, out.rotation_deg) || !parse_float_tok(rest, out.skew_x) ||
      !parse_float_tok(rest, out.rgba[0]) || !parse_float_tok(rest, out.rgba[1]) ||
      !parse_float_tok(rest, out.rgba[2]) || !parse_float_tok(rest, out.rgba[3]) ||
      !parse_int_tok(rest, out.number_value) || !parse_int_tok(rest, out.custom_stamp_id) ||
      !parse_int_tok(rest, mx) || !parse_int_tok(rest, my) || !parse_int_tok(rest, vis)) {
    return false;
  }
  out.side = static_cast<VinylSide>(side_u);
  out.shape = static_cast<VinylShapeKind>(shape_u);
  out.blend = static_cast<VinylBlendMode>(blend_u);
  out.finish = static_cast<VinylFinish>(finish_u);
  out.mirror_x = (mx != 0u);
  out.mirror_y = (my != 0u);
  out.visible = (vis != 0u);
  return true;
}

void write_group_recursive(std::string& out, const VinylGroup& g, int depth) {
  if (depth > kMaxGroupRecursionDepth) return;
  out.append("group_begin ");
  out.append(quote_string(g.name));
  out.push_back(' ');
  out.append(fmt_float(g.offset_x));
  out.push_back(' ');
  out.append(fmt_float(g.offset_y));
  out.push_back(' ');
  out.append(fmt_float(g.scale_x));
  out.push_back(' ');
  out.append(fmt_float(g.scale_y));
  out.push_back(' ');
  out.append(fmt_float(g.rotation_deg));
  out.push_back('\n');
  for (const VinylLayer& l : g.layers) {
    write_layer_line(out, "glayer", l);
  }
  for (const VinylGroup& child : g.child_groups) {
    write_group_recursive(out, child, depth + 1);
  }
  out.append("group_end\n");
}

}  // namespace

// ---------------------------------------------------------------------------
// LiveryDocument
// ---------------------------------------------------------------------------

bool LiveryDocument::add_layer(const VinylLayer& layer) {
  if (!is_valid_side(layer.side)) return false;
  if (count_layers_on_side(layer.side) >= kMaxLayersPerSide) return false;
  layers.push_back(layer);
  return true;
}

size_t LiveryDocument::count_layers_on_side(VinylSide side) const {
  size_t count = 0;
  for (const VinylLayer& l : layers) {
    if (l.side == side) ++count;
  }
  return count;
}

size_t LiveryDocument::stamp_group(const VinylGroup& group, VinylSide side, float cx, float cy,
                                   float sx, float sy, float rot_deg) {
  size_t added = 0;
  stamp_group_recursive(*this, group, side, cx, cy, sx, sy, rot_deg, 0, added);
  return added;
}

size_t LiveryDocument::mirror_side_left_to_right() {
  std::vector<VinylLayer> left_snapshot;
  left_snapshot.reserve(count_layers_on_side(VinylSide::kLeft));
  for (const VinylLayer& l : layers) {
    if (l.side == VinylSide::kLeft) left_snapshot.push_back(l);
  }
  size_t added = 0;
  for (const VinylLayer& src : left_snapshot) {
    VinylLayer mirrored = src;
    mirrored.side = VinylSide::kRight;
    mirrored.x = 1.0f - src.x;
    mirrored.rotation_deg = -src.rotation_deg;
    mirrored.skew_x = -src.skew_x;
    mirrored.mirror_x = !src.mirror_x;
    if (!add_layer(mirrored)) break;
    ++added;
  }
  return added;
}

// ---------------------------------------------------------------------------
// LiveryCompositor
// ---------------------------------------------------------------------------

LiveryCompositor::LiveryCompositor() {
  for (size_t i = 0; i < kVinylSideCount; ++i) {
    side_rects_[i] = default_side_uv_rect(static_cast<VinylSide>(i), false);
  }
}

void LiveryCompositor::register_custom_stamp(uint32_t stamp_id, uint32_t w, uint32_t h,
                                             std::span<const uint8_t> rgba) {
  if (w == 0 || h == 0 || rgba.size() != static_cast<size_t>(w) * h * 4u) return;
  CustomStamp stamp;
  stamp.width = w;
  stamp.height = h;
  stamp.rgba.assign(rgba.begin(), rgba.end());
  custom_stamps_[stamp_id] = std::move(stamp);
}

void LiveryCompositor::set_side_uv_rect(VinylSide side, SideUvRect rect) {
  if (!is_valid_side(side)) return;
  rect.u0 = std::clamp(rect.u0, 0.0f, 1.0f);
  rect.v0 = std::clamp(rect.v0, 0.0f, 1.0f);
  rect.u1 = std::clamp(rect.u1, rect.u0, 1.0f);
  rect.v1 = std::clamp(rect.v1, rect.v0, 1.0f);
  side_rects_[static_cast<size_t>(side)] = rect;
}

SideUvRect LiveryCompositor::default_side_uv_rect(VinylSide side, bool full_uv_mode) noexcept {
  if (full_uv_mode) return SideUvRect{0.0f, 0.0f, 1.0f, 1.0f};
  // Clean non-overlapping 6-side UV atlas layout covering [0..1] x [0..1]:
  //   Top   : [0.00, 0.50] x [0.00, 0.50]
  //   Left  : [0.50, 1.00] x [0.00, 0.50]
  //   Right : [0.00, 0.50] x [0.50, 1.00]  (exact same dimensions as Left for 1:1 mirror symmetry)
  //   Front : [0.50, 0.75] x [0.50, 0.75]
  //   Rear  : [0.75, 1.00] x [0.50, 0.75]
  //   Wing  : [0.50, 1.00] x [0.75, 1.00]
  switch (side) {
    case VinylSide::kTop: return SideUvRect{0.00f, 0.00f, 0.50f, 0.50f};
    case VinylSide::kLeft: return SideUvRect{0.50f, 0.00f, 1.00f, 0.50f};
    case VinylSide::kRight: return SideUvRect{0.00f, 0.50f, 0.50f, 1.00f};
    case VinylSide::kFront: return SideUvRect{0.50f, 0.50f, 0.75f, 0.75f};
    case VinylSide::kRear: return SideUvRect{0.75f, 0.50f, 1.00f, 0.75f};
    case VinylSide::kWing: return SideUvRect{0.50f, 0.75f, 1.00f, 1.00f};
  }
  return SideUvRect{0.0f, 0.0f, 1.0f, 1.0f};
}

bool LiveryCompositor::composite(const LiveryDocument& doc, uint32_t resolution, LiveryCanvas& out,
                                 bool apply_seam_bleed, bool full_uv_mode) const {
  if (resolution == 0 || resolution > 4096) return false;

  const auto t0 = std::chrono::steady_clock::now();
  const size_t pixel_count = static_cast<size_t>(resolution) * resolution;
  const uint8_t base_finish_u8 = vinyl_finish_to_mask_u8(doc.base_finish);

  out.width = resolution;
  out.height = resolution;
  out.rgba.assign(pixel_count * 4u, 0u);
  out.finish_mask.assign(pixel_count, base_finish_u8);
  out.layers_composited = 0;
  out.compose_ms = 0.0;

  const float res_f = static_cast<float>(resolution);
  int dirty_min_x = static_cast<int>(resolution);
  int dirty_min_y = static_cast<int>(resolution);
  int dirty_max_x = -1;
  int dirty_max_y = -1;

  // Prepare all visible layers (tight OBB -> AABB + affine Jacobian) upfront so
  // large layer stacks can be rasterized across disjoint horizontal scanline bands
  // with zero locks, zero atomics, and bit-identical deterministic output.
  struct PreparedLayer {
    RasterState st;
    VinylShapeKind shape = VinylShapeKind::kRect;
    int32_t number_value = 0;
    const CustomStamp* stamp = nullptr;
    float tint_r = 1.0f, tint_g = 1.0f, tint_b = 1.0f;
  };
  std::vector<PreparedLayer> prepared;
  prepared.reserve(doc.layers.size());

  // Track per-side cap even if layers were pushed directly into doc.layers.
  std::array<size_t, kVinylSideCount> side_counts{};

  for (const VinylLayer& layer : doc.layers) {
    if (!is_valid_side(layer.side)) continue;
    const size_t side_idx = static_cast<size_t>(layer.side);
    if (side_counts[side_idx] >= kMaxLayersPerSide) continue;
    ++side_counts[side_idx];

    if (!layer.visible) continue;
    const float layer_a = std::clamp(layer.rgba[3], 0.0f, 1.0f);
    if (layer_a <= 1e-4f) continue;
    const float sx = std::fabs(layer.scale_x);
    const float sy = std::fabs(layer.scale_y);
    if (sx <= 1e-5f || sy <= 1e-5f) continue;

    const CustomStamp* stamp_ptr = nullptr;
    if (layer.shape == VinylShapeKind::kCustomStamp) {
      const auto it = custom_stamps_.find(layer.custom_stamp_id);
      if (it == custom_stamps_.end() || it->second.rgba.empty()) continue;
      stamp_ptr = &it->second;
    }

    const SideUvRect rect = full_uv_mode ? SideUvRect{0.0f, 0.0f, 1.0f, 1.0f} : side_rects_[side_idx];
    const float rw = rect.u1 - rect.u0;
    const float rh = rect.v1 - rect.v0;
    if (rw <= 1e-6f || rh <= 1e-6f) continue;

    // Strict pixel bounds of this side's UV quadrant (prevents bleed across atlas quadrants).
    const int reg_x0 = std::clamp(static_cast<int>(std::floor(rect.u0 * res_f)), 0, static_cast<int>(resolution) - 1);
    const int reg_y0 = std::clamp(static_cast<int>(std::floor(rect.v0 * res_f)), 0, static_cast<int>(resolution) - 1);
    const int reg_x1 = std::clamp(static_cast<int>(std::ceil(rect.u1 * res_f)) - 1, reg_x0, static_cast<int>(resolution) - 1);
    const int reg_y1 = std::clamp(static_cast<int>(std::ceil(rect.v1 * res_f)) - 1, reg_y0, static_cast<int>(resolution) - 1);

    // Forward affine mapping from local shape space (u, v) in [-0.5, 0.5]^2 to canvas pixels:
    //   1. Mirror: (mx * u, my * v)
    //   2. Scale : (sx * mx * u, sy * my * v)
    //   3. Skew X: (u2 + skew_x * v2, v2)
    //   4. Rotate: clockwise by rotation_deg
    //   5. Map from side [0..1]^2 into atlas pixel coordinates.
    const float mx = layer.mirror_x ? -1.0f : 1.0f;
    const float my = layer.mirror_y ? -1.0f : 1.0f;
    const float rad = layer.rotation_deg * kDegToRad;
    const float cos_r = std::cos(rad);
    const float sin_r = std::sin(rad);

    const float px_origin_x = (rect.u0 + layer.x * rw) * res_f;
    const float px_origin_y = (rect.v0 + layer.y * rh) * res_f;
    const float rw_px = rw * res_f;
    const float rh_px = rh * res_f;

    const float s_u = sx * mx;
    const float s_v = sy * my;
    const float f_xu = (s_u * cos_r) * rw_px;
    const float f_yu = (s_u * sin_r) * rh_px;
    const float f_xv = (s_v * (layer.skew_x * cos_r - sin_r)) * rw_px;
    const float f_yv = (s_v * (layer.skew_x * sin_r + cos_r)) * rh_px;

    // Tight oriented bounding box (OBB) projected to clamped pixel AABB.
    const float half_ext_x = 0.5f * (std::fabs(f_xu) + std::fabs(f_xv));
    const float half_ext_y = 0.5f * (std::fabs(f_yu) + std::fabs(f_yv));
    const int min_x = std::max(reg_x0, static_cast<int>(std::floor(px_origin_x - half_ext_x)) - 1);
    const int max_x = std::min(reg_x1, static_cast<int>(std::ceil(px_origin_x + half_ext_x)) + 1);
    const int min_y = std::max(reg_y0, static_cast<int>(std::floor(px_origin_y - half_ext_y)) - 1);
    const int max_y = std::min(reg_y1, static_cast<int>(std::ceil(px_origin_y + half_ext_y)) + 1);
    if (min_x > max_x || min_y > max_y) continue;

    // Invert 2x2 Jacobian to obtain exact per-pixel local (u, v) step deltas.
    const float det = f_xu * f_yv - f_xv * f_yu;
    if (std::fabs(det) < 1e-9f) continue;
    const float inv_det = 1.0f / det;

    PreparedLayer pl{};
    pl.shape = layer.shape;
    pl.number_value = layer.number_value;
    pl.stamp = stamp_ptr;
    pl.tint_r = std::clamp(layer.rgba[0], 0.0f, 1.0f);
    pl.tint_g = std::clamp(layer.rgba[1], 0.0f, 1.0f);
    pl.tint_b = std::clamp(layer.rgba[2], 0.0f, 1.0f);

    RasterState& st = pl.st;
    st.rgba = out.rgba.data();
    st.finish_mask = out.finish_mask.data();
    st.res = resolution;
    st.min_x = min_x;
    st.max_x = max_x;
    st.min_y = min_y;
    st.max_y = max_y;
    st.du_dx = f_yv * inv_det;
    st.du_dy = -f_xv * inv_det;
    st.dv_dx = -f_yu * inv_det;
    st.dv_dy = f_xu * inv_det;

    const float start_dx = (static_cast<float>(min_x) + 0.5f) - px_origin_x;
    const float start_dy = (static_cast<float>(min_y) + 0.5f) - px_origin_y;
    st.u_origin = st.du_dx * start_dx + st.du_dy * start_dy;
    st.v_origin = st.dv_dx * start_dx + st.dv_dy * start_dy;

    st.aa_u = std::max(1e-5f, std::hypot(st.du_dx, st.du_dy));
    st.aa_v = std::max(1e-5f, std::hypot(st.dv_dx, st.dv_dy));
    st.aa_r = std::max(st.aa_u, st.aa_v);
    st.inv_aa_u = 1.0f / st.aa_u;
    st.inv_aa_v = 1.0f / st.aa_v;
    st.inv_aa_r = 1.0f / st.aa_r;

    st.blend = layer.blend;
    st.sr = pl.tint_r * 255.0f;
    st.sg = pl.tint_g * 255.0f;
    st.sb = pl.tint_b * 255.0f;
    st.sr_u8 = static_cast<uint8_t>(st.sr + 0.5f);
    st.sg_u8 = static_cast<uint8_t>(st.sg + 0.5f);
    st.sb_u8 = static_cast<uint8_t>(st.sb + 0.5f);
    st.layer_a = layer_a;
    st.finish_u8 = vinyl_finish_to_mask_u8(layer.finish);
    st.base_finish_u8 = base_finish_u8;

    dirty_min_x = std::min(dirty_min_x, min_x);
    dirty_min_y = std::min(dirty_min_y, min_y);
    dirty_max_x = std::max(dirty_max_x, max_x);
    dirty_max_y = std::max(dirty_max_y, max_y);
    prepared.push_back(pl);
  }

  out.layers_composited = static_cast<uint32_t>(prepared.size());

  auto rasterize_band = [&](int band_y0, int band_y1) {
    for (const PreparedLayer& pl : prepared) {
      if (pl.st.max_y < band_y0 || pl.st.min_y > band_y1) continue;
      RasterState st = pl.st;
      if (st.min_y < band_y0) {
        const float shift = static_cast<float>(band_y0 - st.min_y);
        st.u_origin += shift * st.du_dy;
        st.v_origin += shift * st.dv_dy;
        st.min_y = band_y0;
      }
      if (st.max_y > band_y1) st.max_y = band_y1;

      switch (pl.shape) {
        case VinylShapeKind::kRect:
        case VinylShapeKind::kStripe: {
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float cu = std::clamp((0.5f - std::fabs(u)) * st.inv_aa_u + 0.5f, 0.0f, 1.0f);
            const float cv = std::clamp((0.5f - std::fabs(v)) * st.inv_aa_v + 0.5f, 0.0f, 1.0f);
            return cu * cv;
          });
          break;
        }
        case VinylShapeKind::kCircle: {
          const float r_out = 0.5f + st.aa_r;
          const float r_in = std::max(0.0f, 0.5f - st.aa_r);
          const float r_out_sq = r_out * r_out;
          const float r_in_sq = r_in * r_in;
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float r2 = u * u + v * v;
            if (r2 >= r_out_sq) return 0.0f;
            if (r2 <= r_in_sq) return 1.0f;
            return std::clamp((0.5f - std::sqrt(r2)) * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
          });
          break;
        }
        case VinylShapeKind::kRing: {
          const float r_out = 0.50f + st.aa_r;
          const float r_hole = std::max(0.0f, 0.34f - st.aa_r);
          const float r_band_lo = 0.34f + st.aa_r;
          const float r_band_hi = 0.50f - st.aa_r;
          const float r_out_sq = r_out * r_out;
          const float r_hole_sq = r_hole * r_hole;
          const float r_blo_sq = r_band_lo * r_band_lo;
          const float r_bhi_sq = r_band_hi * r_band_hi;
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float r2 = u * u + v * v;
            if (r2 >= r_out_sq || r2 <= r_hole_sq) return 0.0f;
            if (r2 >= r_blo_sq && r2 <= r_bhi_sq) return 1.0f;
            const float r = std::sqrt(r2);
            const float d = std::max(r - 0.50f, 0.34f - r);
            return std::clamp(-d * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
          });
          break;
        }
        case VinylShapeKind::kTriangle: {
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            constexpr float kInvEdgeLen = 0.89442719f;  // 1 / sqrt(1.25)
            const float d_ab = (-u + 0.5f * v + 0.25f) * kInvEdgeLen;
            const float d_ca = (u + 0.5f * v + 0.25f) * kInvEdgeLen;
            const float d_bc = 0.5f - v;
            const float d_in = std::min({d_ab, d_ca, d_bc});
            return std::clamp(d_in * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
          });
          break;
        }
        case VinylShapeKind::kChevron: {
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            constexpr float kInvSlopeLen = 0.74329415f;  // 1 / sqrt(1 + 0.9^2)
            const float au = std::fabs(u);
            const float v_top = -0.45f + 0.90f * au;
            const float v_bot = v_top + 0.40f;
            const float d_in = std::min({(v - v_top) * kInvSlopeLen, (v_bot - v) * kInvSlopeLen, 0.5f - au});
            return std::clamp(d_in * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
          });
          break;
        }
        case VinylShapeKind::kStar: {
          constexpr float kOuterR = 0.50f;
          const float r_out_sq = (kOuterR + st.aa_r) * (kOuterR + st.aa_r);
          const float r_in_sq = 0.16f * 0.16f;
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float r2 = u * u + v * v;
            if (r2 > r_out_sq) return 0.0f;
            if (r2 <= r_in_sq) return 1.0f;
            float best_d = -10.0f;
            for (const StarArm& arm : kStarArms) {
              const float y_arm = u * arm.dx + v * arm.dy;
              if (y_arm <= best_d) continue;
              const float x_arm = std::fabs(-u * arm.dy + v * arm.dx);
              const float d_edge = x_arm * kStarNx + (y_arm - kOuterR) * kStarNy;
              const float d_arm = std::min(y_arm, d_edge);
              if (d_arm > best_d) best_d = d_arm;
            }
            return std::clamp(best_d * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
          });
          break;
        }
        case VinylShapeKind::kChecker: {
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float cu_box = std::clamp((0.5f - std::fabs(u)) * st.inv_aa_u + 0.5f, 0.0f, 1.0f);
            const float cv_box = std::clamp((0.5f - std::fabs(v)) * st.inv_aa_v + 0.5f, 0.0f, 1.0f);
            const float box_cov = cu_box * cv_box;
            if (box_cov <= 1e-4f) return 0.0f;
            const float cu = (u + 0.5f) * 4.0f + 4.0f;
            const float cv = (v + 0.5f) * 4.0f + 4.0f;
            const int iu = static_cast<int>(cu);
            const int iv = static_cast<int>(cv);
            const float fu = cu - static_cast<float>(iu);
            const float fv = cv - static_cast<float>(iv);
            const float du_edge = std::min(fu, 1.0f - fu) * 0.25f * st.inv_aa_u;
            const float dv_edge = std::min(fv, 1.0f - fv) * 0.25f * st.inv_aa_v;
            const float d_edge = std::min(du_edge, dv_edge);
            const bool on = (((iu + iv) & 1) == 0);
            const float cell_cov = on ? std::clamp(0.5f + d_edge, 0.5f, 1.0f) : std::clamp(0.5f - d_edge, 0.0f, 0.5f);
            return box_cov * cell_cov;
          });
          break;
        }
        case VinylShapeKind::kFlame: {
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float t = u + 0.5f;
            if (t < -st.aa_u || t > 1.0f + st.aa_u) return 0.0f;
            const float tc = std::clamp(t, 0.0f, 1.0f);
            const float root = tc >= 0.25f ? 1.0f : std::sqrt(tc * 4.0f);
            const float vc0 = 0.08f * fast_sin(tc * 7.5f);
            const float hw0 = 0.30f * (1.0f - tc) * root;
            const float vc1 = -0.21f + 0.06f * fast_sin(tc * 9.0f + 1.2f);
            const float hw1 = 0.17f * std::max(0.0f, 0.84f - tc) * std::min(1.0f, tc * 5.0f);
            const float vc2 = 0.21f - 0.06f * fast_sin(tc * 8.5f + 2.4f);
            const float hw2 = 0.17f * std::max(0.0f, 0.86f - tc) * std::min(1.0f, tc * 5.0f);
            const float d_tongues = std::max({hw0 - std::fabs(v - vc0), hw1 - std::fabs(v - vc1), hw2 - std::fabs(v - vc2)});
            const float d_in = std::min({d_tongues, t, 1.0f - t, 0.5f - std::fabs(v)});
            return std::clamp(d_in * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
          });
          break;
        }
        case VinylShapeKind::kSunburst: {
          const float r_out_sq = (0.5f + st.aa_r) * (0.5f + st.aa_r);
          const float r_core_sq = std::max(0.0f, 0.11f - st.aa_r) * std::max(0.0f, 0.11f - st.aa_r);
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float r2 = u * u + v * v;
            if (r2 > r_out_sq) return 0.0f;
            if (r2 <= r_core_sq) return 1.0f;
            const float r = std::sqrt(r2);
            const float r_cov = std::clamp((0.5f - r) * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
            const float core_cov = std::clamp((0.11f - r) * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
            const float inv_r = 1.0f / r;
            const float c = u * inv_r;
            const float s = v * inv_r;
            const float c2 = c * c - s * s;
            const float s2 = 2.0f * c * s;
            const float s4 = 2.0f * c2 * s2;
            const float s12 = s4 * (3.0f - 4.0f * s4 * s4);  // exact sin(12 * atan2(v, u))
            const float ray_cov = std::clamp((s12 * r * (1.0f / 12.0f)) * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
            return r_cov * std::max(core_cov, ray_cov);
          });
          break;
        }
        case VinylShapeKind::kGradient: {
          rasterize_monochrome(st, [&](float u, float v) noexcept -> float {
            const float cu = std::clamp((0.5f - std::fabs(u)) * st.inv_aa_u + 0.5f, 0.0f, 1.0f);
            const float cv = std::clamp((0.5f - std::fabs(v)) * st.inv_aa_v + 0.5f, 0.0f, 1.0f);
            const float ramp = std::clamp(0.5f - u, 0.0f, 1.0f);
            return cu * cv * ramp;
          });
          break;
        }
        case VinylShapeKind::kNumberPlate: {
          const int num = std::abs(pl.number_value) % 100;
          const int d_tens = num / 10;
          const int d_ones = num % 10;
          const float luma = (0.299f * st.sr + 0.587f * st.sg + 0.114f * st.sb) * (1.0f / 255.0f);
          const float ink_r = luma >= 0.45f ? 18.0f : 246.0f;
          const float ink_g = luma >= 0.45f ? 20.0f : 248.0f;
          const float ink_b = luma >= 0.45f ? 24.0f : 252.0f;
          const float u_limit = 0.48f + st.aa_u;
          const float v_limit = 0.44f + st.aa_v;
          const int max_k = st.max_x - st.min_x;
          constexpr float kDigitInvW = 1.0f / 0.32f;
          constexpr float kDigitInvH = 1.0f / 0.58f;
          const float digit_aa = std::max(st.aa_u * kDigitInvW, st.aa_v * kDigitInvH);
          const float inv_digit_aa = 1.0f / std::max(1e-5f, digit_aa);
          const float inner_u = 0.40f - st.aa_r;
          const float inner_v = 0.36f - st.aa_r;

          for (int py = st.min_y; py <= st.max_y; ++py) {
            const float dy = static_cast<float>(py - st.min_y);
            const float u_row = st.u_origin + dy * st.du_dy;
            const float v_row = st.v_origin + dy * st.dv_dy;
            int k0 = 0, k1 = max_k;
            if (!clip_obb_span(max_k, u_row, st.du_dx, u_limit, v_row, st.dv_dx, v_limit, k0, k1)) continue;
            float u = u_row + static_cast<float>(k0) * st.du_dx;
            float v = v_row + static_cast<float>(k0) * st.dv_dx;
            const size_t row_base = static_cast<size_t>(py) * st.res + static_cast<size_t>(st.min_x);
            for (int k = k0; k <= k1; ++k, u += st.du_dx, v += st.dv_dx) {
              float plate_cov = 1.0f;
              float ink_cov = 0.0f;
              if (std::fabs(u) >= inner_u || std::fabs(v) >= inner_v) {
                const float d_plate = sd_rounded_box(u, v, 0.48f, 0.44f, 0.08f);
                plate_cov = std::clamp(-d_plate * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
                if (plate_cov <= 1e-4f) continue;
                const float d_border = std::fabs(d_plate + 0.045f) - 0.016f;
                ink_cov = std::clamp(-d_border * st.inv_aa_r + 0.5f, 0.0f, 1.0f);
              }
              if (std::fabs(v) < 0.33f) {
                const float dv = v * kDigitInvH;
                if (u >= -0.36f && u <= -0.02f) {
                  const float dl = sd_racing_digit(d_tens, (u + 0.19f) * kDigitInvW, dv);
                  ink_cov = std::max(ink_cov, std::clamp(-dl * inv_digit_aa + 0.5f, 0.0f, 1.0f));
                } else if (u >= 0.02f && u <= 0.36f) {
                  const float dr = sd_racing_digit(d_ones, (u - 0.19f) * kDigitInvW, dv);
                  ink_cov = std::max(ink_cov, std::clamp(-dr * inv_digit_aa + 0.5f, 0.0f, 1.0f));
                }
              }

              const float cr = st.sr + (ink_r - st.sr) * ink_cov;
              const float cg = st.sg + (ink_g - st.sg) * ink_cov;
              const float cb = st.sb + (ink_b - st.sb) * ink_cov;
              const uint8_t cr_u8 = static_cast<uint8_t>(std::clamp(cr, 0.0f, 255.0f) + 0.5f);
              const uint8_t cg_u8 = static_cast<uint8_t>(std::clamp(cg, 0.0f, 255.0f) + 0.5f);
              const uint8_t cb_u8 = static_cast<uint8_t>(std::clamp(cb, 0.0f, 255.0f) + 0.5f);
              const size_t idx = row_base + static_cast<size_t>(k);
              if (st.blend == VinylBlendMode::kAlpha) {
                blend_pixel_alpha(st.rgba + idx * 4u, st.finish_mask[idx], cr_u8, cg_u8, cb_u8,
                                  cr, cg, cb, plate_cov * st.layer_a, st.finish_u8);
              } else {
                blend_pixel_mode(st.rgba + idx * 4u, st.finish_mask[idx], st.blend, cr_u8, cg_u8, cb_u8,
                                 cr, cg, cb, plate_cov * st.layer_a, st.finish_u8, st.base_finish_u8);
              }
            }
          }
          break;
        }
        case VinylShapeKind::kCustomStamp: {
          if (!pl.stamp) break;
          const CustomStamp& stamp = *pl.stamp;
          const float sw_m1 = static_cast<float>(stamp.width - 1u);
          const float sh_m1 = static_cast<float>(stamp.height - 1u);
          const float u_limit = 0.5f + st.aa_u;
          const float v_limit = 0.5f + st.aa_v;
          const int max_k = st.max_x - st.min_x;

          for (int py = st.min_y; py <= st.max_y; ++py) {
            const float dy = static_cast<float>(py - st.min_y);
            const float u_row = st.u_origin + dy * st.du_dy;
            const float v_row = st.v_origin + dy * st.dv_dy;
            int k0 = 0, k1 = max_k;
            if (!clip_obb_span(max_k, u_row, st.du_dx, u_limit, v_row, st.dv_dx, v_limit, k0, k1)) continue;
            float u = u_row + static_cast<float>(k0) * st.du_dx;
            float v = v_row + static_cast<float>(k0) * st.dv_dx;
            const size_t row_base = static_cast<size_t>(py) * st.res + static_cast<size_t>(st.min_x);
            for (int k = k0; k <= k1; ++k, u += st.du_dx, v += st.dv_dx) {
              const float cu = std::clamp((0.5f - std::fabs(u)) * st.inv_aa_u + 0.5f, 0.0f, 1.0f);
              const float cv = std::clamp((0.5f - std::fabs(v)) * st.inv_aa_v + 0.5f, 0.0f, 1.0f);
              const float box_cov = cu * cv;
              if (box_cov <= 1e-4f) continue;

              const float fx = std::clamp(u + 0.5f, 0.0f, 1.0f) * sw_m1;
              const float fy = std::clamp(v + 0.5f, 0.0f, 1.0f) * sh_m1;
              const uint32_t x0 = static_cast<uint32_t>(fx);
              const uint32_t y0 = static_cast<uint32_t>(fy);
              const uint32_t x1 = std::min(x0 + 1u, stamp.width - 1u);
              const uint32_t y1 = std::min(y0 + 1u, stamp.height - 1u);
              const float tx = fx - static_cast<float>(x0);
              const float ty = fy - static_cast<float>(y0);

              const uint8_t* p00 = &stamp.rgba[(static_cast<size_t>(y0) * stamp.width + x0) * 4u];
              const uint8_t* p10 = &stamp.rgba[(static_cast<size_t>(y0) * stamp.width + x1) * 4u];
              const uint8_t* p01 = &stamp.rgba[(static_cast<size_t>(y1) * stamp.width + x0) * 4u];
              const uint8_t* p11 = &stamp.rgba[(static_cast<size_t>(y1) * stamp.width + x1) * 4u];

              const float w00 = (1.0f - tx) * (1.0f - ty);
              const float w10 = tx * (1.0f - ty);
              const float w01 = (1.0f - tx) * ty;
              const float w11 = tx * ty;

              const float a_s = (w00 * p00[3] + w10 * p10[3] + w01 * p01[3] + w11 * p11[3]) * (1.0f / 255.0f);
              const float eff_a = a_s * box_cov * st.layer_a;
              if (eff_a <= 1e-4f) continue;

              const float cr = (w00 * p00[0] + w10 * p10[0] + w01 * p01[0] + w11 * p11[0]) * pl.tint_r;
              const float cg = (w00 * p00[1] + w10 * p10[1] + w01 * p01[1] + w11 * p11[1]) * pl.tint_g;
              const float cb = (w00 * p00[2] + w10 * p10[2] + w01 * p01[2] + w11 * p11[2]) * pl.tint_b;
              const uint8_t cr_u8 = static_cast<uint8_t>(std::clamp(cr, 0.0f, 255.0f) + 0.5f);
              const uint8_t cg_u8 = static_cast<uint8_t>(std::clamp(cg, 0.0f, 255.0f) + 0.5f);
              const uint8_t cb_u8 = static_cast<uint8_t>(std::clamp(cb, 0.0f, 255.0f) + 0.5f);
              const size_t idx = row_base + static_cast<size_t>(k);
              blend_pixel_mode(st.rgba + idx * 4u, st.finish_mask[idx], st.blend, cr_u8, cg_u8, cb_u8,
                               cr, cg, cb, eff_a, st.finish_u8, st.base_finish_u8);
            }
          }
          break;
        }
      }
    }
  };

  if (!prepared.empty()) {
    const int dirty_h = dirty_max_y - dirty_min_y + 1;
    const unsigned hw = std::thread::hardware_concurrency();
    const unsigned bands = (prepared.size() >= 64u && dirty_h >= 64 && hw > 1u)
                               ? std::min<unsigned>(std::min<unsigned>(hw, 8u), static_cast<unsigned>(dirty_h / 16))
                               : 1u;
    if (bands <= 1u) {
      rasterize_band(dirty_min_y, dirty_max_y);
    } else {
      std::vector<std::thread> workers;
      workers.reserve(bands - 1u);
      for (unsigned b = 1u; b < bands; ++b) {
        const int by0 = dirty_min_y + static_cast<int>((static_cast<uint64_t>(b) * dirty_h) / bands);
        const int by1 = dirty_min_y + static_cast<int>((static_cast<uint64_t>(b + 1u) * dirty_h) / bands) - 1;
        workers.emplace_back([&, by0, by1]() { rasterize_band(by0, by1); });
      }
      const int by0 = dirty_min_y;
      const int by1 = dirty_min_y + static_cast<int>(dirty_h / bands) - 1;
      rasterize_band(by0, by1);
      for (std::thread& w : workers) w.join();
    }
  }

  // 2-pixel seam-bleed dilation around opaque/covered vinyl borders:
  // Eliminates dark bilinear/mipmap fringes and UV seam border halos while
  // keeping transparent alpha intact.
  if (apply_seam_bleed && dirty_max_x >= dirty_min_x && dirty_max_y >= dirty_min_y) {
    const int bx0 = std::max(0, dirty_min_x - 2);
    const int by0 = std::max(0, dirty_min_y - 2);
    const int bx1 = std::min(static_cast<int>(resolution) - 1, dirty_max_x + 2);
    const int by1 = std::min(static_cast<int>(resolution) - 1, dirty_max_y + 2);
    const int bw = bx1 - bx0 + 1;
    const int bh = by1 - by0 + 1;

    std::vector<uint8_t> pop(static_cast<size_t>(bw) * bh, 0u);
    for (int ly = 0; ly < bh; ++ly) {
      const size_t row_off = static_cast<size_t>(by0 + ly) * resolution + static_cast<size_t>(bx0);
      uint8_t* prow = &pop[static_cast<size_t>(ly) * bw];
      for (int lx = 0; lx < bw; ++lx) {
        if (out.rgba[(row_off + static_cast<size_t>(lx)) * 4u + 3u] > 0u) {
          prow[lx] = 1u;
        }
      }
    }

    struct BleedPixel {
      int lx, ly;
      uint8_t r, g, b, finish;
    };
    std::vector<BleedPixel> pass1;
    std::vector<BleedPixel> pass2;

    auto eval_bleed_pixel = [&](int lx, int ly, BleedPixel& bp) -> bool {
      uint32_t sum_r = 0, sum_g = 0, sum_b = 0, sum_w = 0;
      uint32_t best_w = 0;
      uint8_t best_finish = base_finish_u8;
      const int ny0 = std::max(0, ly - 1);
      const int ny1 = std::min(bh - 1, ly + 1);
      const int nx0 = std::max(0, lx - 1);
      const int nx1 = std::min(bw - 1, lx + 1);
      for (int ny = ny0; ny <= ny1; ++ny) {
        const uint8_t* prow = &pop[static_cast<size_t>(ny) * bw];
        const size_t canvas_row = static_cast<size_t>(by0 + ny) * resolution + static_cast<size_t>(bx0);
        for (int nx = nx0; nx <= nx1; ++nx) {
          if (prow[nx] != 1u) continue;
          const size_t cidx = canvas_row + static_cast<size_t>(nx);
          const uint8_t* p = &out.rgba[cidx * 4u];
          const uint32_t w = p[3] > 0u ? static_cast<uint32_t>(p[3]) : 1u;
          sum_r += static_cast<uint32_t>(p[0]) * w;
          sum_g += static_cast<uint32_t>(p[1]) * w;
          sum_b += static_cast<uint32_t>(p[2]) * w;
          sum_w += w;
          if (w > best_w) {
            best_w = w;
            best_finish = out.finish_mask[cidx];
          }
        }
      }
      if (sum_w == 0u) return false;
      bp.lx = lx;
      bp.ly = ly;
      bp.r = static_cast<uint8_t>((sum_r + sum_w / 2u) / sum_w);
      bp.g = static_cast<uint8_t>((sum_g + sum_w / 2u) / sum_w);
      bp.b = static_cast<uint8_t>((sum_b + sum_w / 2u) / sum_w);
      bp.finish = best_finish;
      return true;
    };

    // Pass 1: 1-pixel halo around all populated vinyl borders.
    for (int ly = 0; ly < bh; ++ly) {
      const uint8_t* prow = &pop[static_cast<size_t>(ly) * bw];
      const uint8_t* pprev = ly > 0 ? &pop[static_cast<size_t>(ly - 1) * bw] : prow;
      const uint8_t* pnext = ly + 1 < bh ? &pop[static_cast<size_t>(ly + 1) * bw] : prow;
      for (int lx = 0; lx < bw; ++lx) {
        if (prow[lx] != 0u) continue;
        const int xm = lx > 0 ? lx - 1 : lx;
        const int xp = lx + 1 < bw ? lx + 1 : lx;
        if ((prow[xm] | prow[xp] | pprev[xm] | pprev[lx] | pprev[xp] | pnext[xm] | pnext[lx] | pnext[xp]) == 0u) {
          continue;
        }
        BleedPixel bp{};
        if (eval_bleed_pixel(lx, ly, bp)) pass1.push_back(bp);
      }
    }
    for (const BleedPixel& bp : pass1) {
      const size_t cidx = static_cast<size_t>(by0 + bp.ly) * resolution + static_cast<size_t>(bx0 + bp.lx);
      out.rgba[cidx * 4u + 0u] = bp.r;
      out.rgba[cidx * 4u + 1u] = bp.g;
      out.rgba[cidx * 4u + 2u] = bp.b;
      out.finish_mask[cidx] = bp.finish;
      pop[static_cast<size_t>(bp.ly) * bw + static_cast<size_t>(bp.lx)] = 1u;
    }

    // Pass 2: 2-pixel outer halo — only visits 8-neighbors of Pass 1 pixels.
    for (const BleedPixel& src : pass1) {
      const int ny0 = std::max(0, src.ly - 1);
      const int ny1 = std::min(bh - 1, src.ly + 1);
      const int nx0 = std::max(0, src.lx - 1);
      const int nx1 = std::min(bw - 1, src.lx + 1);
      for (int ny = ny0; ny <= ny1; ++ny) {
        for (int nx = nx0; nx <= nx1; ++nx) {
          uint8_t& cell = pop[static_cast<size_t>(ny) * bw + static_cast<size_t>(nx)];
          if (cell != 0u) continue;
          cell = 2u;  // mark visited for Pass 2 (not yet read as source)
          BleedPixel bp{};
          if (eval_bleed_pixel(nx, ny, bp)) pass2.push_back(bp);
        }
      }
    }
    for (const BleedPixel& bp : pass2) {
      const size_t cidx = static_cast<size_t>(by0 + bp.ly) * resolution + static_cast<size_t>(bx0 + bp.lx);
      out.rgba[cidx * 4u + 0u] = bp.r;
      out.rgba[cidx * 4u + 1u] = bp.g;
      out.rgba[cidx * 4u + 2u] = bp.b;
      out.finish_mask[cidx] = bp.finish;
    }
  }

  const auto t1 = std::chrono::steady_clock::now();
  out.compose_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  return true;
}

std::vector<std::vector<uint8_t>> LiveryCompositor::generate_mip_chain_rgba(const LiveryCanvas& base) {
  std::vector<std::vector<uint8_t>> mips;
  if (base.width == 0 || base.height == 0 ||
      base.rgba.size() != static_cast<size_t>(base.width) * base.height * 4u) {
    return mips;
  }

  mips.push_back(base.rgba);
  uint32_t w = base.width;
  uint32_t h = base.height;

  while (w > 1u || h > 1u) {
    const uint32_t nw = std::max(1u, w / 2u);
    const uint32_t nh = std::max(1u, h / 2u);
    const std::vector<uint8_t>& prev = mips.back();
    std::vector<uint8_t> next(static_cast<size_t>(nw) * nh * 4u, 0u);

    for (uint32_t oy = 0; oy < nh; ++oy) {
      const uint32_t sy0 = std::min(oy * 2u, h - 1u);
      const uint32_t sy1 = std::min(oy * 2u + 1u, h - 1u);
      for (uint32_t ox = 0; ox < nw; ++ox) {
        const uint32_t sx0 = std::min(ox * 2u, w - 1u);
        const uint32_t sx1 = std::min(ox * 2u + 1u, w - 1u);
        const uint8_t* p00 = &prev[(static_cast<size_t>(sy0) * w + sx0) * 4u];
        const uint8_t* p10 = &prev[(static_cast<size_t>(sy0) * w + sx1) * 4u];
        const uint8_t* p01 = &prev[(static_cast<size_t>(sy1) * w + sx0) * 4u];
        const uint8_t* p11 = &prev[(static_cast<size_t>(sy1) * w + sx1) * 4u];

        const uint32_t a00 = p00[3], a10 = p10[3], a01 = p01[3], a11 = p11[3];
        const uint32_t a_sum = a00 + a10 + a01 + a11;
        uint8_t* dst = &next[(static_cast<size_t>(oy) * nw + ox) * 4u];
        dst[3] = static_cast<uint8_t>((a_sum + 2u) / 4u);

        if (a_sum > 0u) {
          // Alpha-weighted RGB box filter prevents dark halo fringes on straight-alpha vinyls
          // while matching an exact 2x2 box average on uniformly opaque regions.
          const uint32_t half = a_sum / 2u;
          dst[0] = static_cast<uint8_t>((p00[0] * a00 + p10[0] * a10 + p01[0] * a01 + p11[0] * a11 + half) / a_sum);
          dst[1] = static_cast<uint8_t>((p00[1] * a00 + p10[1] * a10 + p01[1] * a01 + p11[1] * a11 + half) / a_sum);
          dst[2] = static_cast<uint8_t>((p00[2] * a00 + p10[2] * a10 + p01[2] * a01 + p11[2] * a11 + half) / a_sum);
        } else {
          dst[0] = static_cast<uint8_t>((p00[0] + p10[0] + p01[0] + p11[0] + 2u) / 4u);
          dst[1] = static_cast<uint8_t>((p00[1] + p10[1] + p01[1] + p11[1] + 2u) / 4u);
          dst[2] = static_cast<uint8_t>((p00[2] + p10[2] + p01[2] + p11[2] + 2u) / 4u);
        }
      }
    }

    mips.push_back(std::move(next));
    w = nw;
    h = nh;
  }

  return mips;
}

LiveryDocument LiveryCompositor::make_preset_livery(std::string_view preset_name) {
  const std::string key = to_lower_ascii(preset_name);
  LiveryDocument doc;

  auto make_layer = [](VinylSide side, VinylShapeKind shape, float x, float y, float sx, float sy,
                       float rot, std::array<float, 4> rgba, VinylFinish finish = VinylFinish::kGloss,
                       VinylBlendMode blend = VinylBlendMode::kAlpha, int32_t num = 0) {
    VinylLayer l;
    l.side = side;
    l.shape = shape;
    l.x = x;
    l.y = y;
    l.scale_x = sx;
    l.scale_y = sy;
    l.rotation_deg = rot;
    l.rgba = rgba;
    l.finish = finish;
    l.blend = blend;
    l.number_value = num;
    return l;
  };

  if (key == "horizon") {
    // Vibrant Horizon festival geometric livery: magenta / cyan / amber sunburst & chevrons.
    doc.name = "Horizon Festival Edition";
    doc.base_paint_rgb = {0.09f, 0.11f, 0.19f};
    doc.base_finish = VinylFinish::kMetallic;

    const std::array<float, 4> kMagenta{0.94f, 0.14f, 0.48f, 1.0f};
    const std::array<float, 4> kCyan{0.06f, 0.84f, 0.92f, 1.0f};
    const std::array<float, 4> kAmber{0.99f, 0.68f, 0.08f, 1.0f};
    const std::array<float, 4> kWhite{0.97f, 0.98f, 1.00f, 1.0f};

    // Hood / roof sunburst + geometric gradient fade.
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kGradient, 0.50f, 0.50f, 0.96f, 0.92f, -25.0f,
                             {0.94f, 0.14f, 0.48f, 0.65f}, VinylFinish::kMetallic));
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kSunburst, 0.50f, 0.36f, 0.62f, 0.62f, 15.0f,
                             kAmber, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kChevron, 0.50f, 0.68f, 0.54f, 0.24f, 0.0f,
                             kCyan, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kChevron, 0.50f, 0.80f, 0.42f, 0.18f, 0.0f,
                             kWhite, VinylFinish::kGloss));

    // Left side dynamic swept chevrons + sunburst accent -> mirrored cleanly to Right!
    VinylGroup chevron_pack;
    chevron_pack.name = "Horizon Chevron Pack";
    chevron_pack.layers.push_back(make_layer(VinylSide::kLeft, VinylShapeKind::kChevron, 0.38f, 0.50f, 0.22f, 0.46f,
                                             90.0f, kMagenta, VinylFinish::kGloss));
    chevron_pack.layers.push_back(make_layer(VinylSide::kLeft, VinylShapeKind::kChevron, 0.50f, 0.50f, 0.22f, 0.46f,
                                             90.0f, kCyan, VinylFinish::kGloss));
    chevron_pack.layers.push_back(make_layer(VinylSide::kLeft, VinylShapeKind::kChevron, 0.62f, 0.50f, 0.22f, 0.46f,
                                             90.0f, kAmber, VinylFinish::kChrome));
    doc.groups.push_back(chevron_pack);

    doc.add_layer(make_layer(VinylSide::kLeft, VinylShapeKind::kStripe, 0.50f, 0.66f, 0.94f, 0.14f, -8.0f,
                             kMagenta, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kLeft, VinylShapeKind::kSunburst, 0.24f, 0.48f, 0.36f, 0.36f, 10.0f,
                             kAmber, VinylFinish::kGloss));
    doc.stamp_group(chevron_pack, VinylSide::kLeft, 0.58f, 0.48f, 0.90f, 0.85f, -6.0f);
    doc.mirror_side_left_to_right();

    // Front splitter / rear / wing accents.
    doc.add_layer(make_layer(VinylSide::kFront, VinylShapeKind::kStripe, 0.50f, 0.72f, 0.90f, 0.16f, 0.0f,
                             kCyan, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kRear, VinylShapeKind::kStripe, 0.50f, 0.55f, 0.92f, 0.18f, 0.0f,
                             kMagenta, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kWing, VinylShapeKind::kStripe, 0.50f, 0.50f, 0.94f, 0.44f, 0.0f,
                             kAmber, VinylFinish::kMatte));
    return doc;
  }

  if (key == "gulf") {
    // Classic powder-blue & racing-orange center stripe + #08 roundels.
    doc.name = "Gulf Heritage #08";
    doc.base_paint_rgb = {0.42f, 0.75f, 0.92f};
    doc.base_finish = VinylFinish::kGloss;

    const std::array<float, 4> kGulfOrange{0.96f, 0.42f, 0.06f, 1.0f};
    const std::array<float, 4> kNavyPin{0.06f, 0.12f, 0.26f, 1.0f};
    const std::array<float, 4> kWhite{0.97f, 0.97f, 0.96f, 1.0f};

    // Full-length center orange stripe bordered by thin navy pinstripes on Top, Front, Rear.
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kStripe, 0.50f, 0.50f, 0.26f, 0.98f, 0.0f,
                             kNavyPin, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kStripe, 0.50f, 0.50f, 0.22f, 0.98f, 0.0f,
                             kGulfOrange, VinylFinish::kGloss));
    // Hood #08 roundel.
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kCircle, 0.50f, 0.30f, 0.32f, 0.32f, 0.0f,
                             kWhite, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kRing, 0.50f, 0.30f, 0.32f, 0.32f, 0.0f,
                             kNavyPin, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kNumberPlate, 0.50f, 0.30f, 0.22f, 0.20f, 0.0f,
                             kWhite, VinylFinish::kGloss, VinylBlendMode::kAlpha, 8));

    // Side rocker stripes + readable #08 roundels on Left & Right.
    for (VinylSide s : {VinylSide::kLeft, VinylSide::kRight}) {
      doc.add_layer(make_layer(s, VinylShapeKind::kStripe, 0.50f, 0.78f, 0.96f, 0.16f, 0.0f,
                               kNavyPin, VinylFinish::kGloss));
      doc.add_layer(make_layer(s, VinylShapeKind::kStripe, 0.50f, 0.78f, 0.96f, 0.12f, 0.0f,
                               kGulfOrange, VinylFinish::kGloss));
      doc.add_layer(make_layer(s, VinylShapeKind::kCircle, 0.50f, 0.46f, 0.34f, 0.34f, 0.0f,
                               kWhite, VinylFinish::kGloss));
      doc.add_layer(make_layer(s, VinylShapeKind::kRing, 0.50f, 0.46f, 0.34f, 0.34f, 0.0f,
                               kNavyPin, VinylFinish::kGloss));
      doc.add_layer(make_layer(s, VinylShapeKind::kNumberPlate, 0.50f, 0.46f, 0.24f, 0.22f, 0.0f,
                               kWhite, VinylFinish::kGloss, VinylBlendMode::kAlpha, 8));
    }

    // Front, Rear & Wing stripes.
    doc.add_layer(make_layer(VinylSide::kFront, VinylShapeKind::kStripe, 0.50f, 0.50f, 0.34f, 0.96f, 0.0f,
                             kGulfOrange, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kRear, VinylShapeKind::kStripe, 0.50f, 0.50f, 0.34f, 0.96f, 0.0f,
                             kGulfOrange, VinylFinish::kGloss));
    doc.add_layer(make_layer(VinylSide::kWing, VinylShapeKind::kStripe, 0.50f, 0.50f, 0.94f, 0.48f, 0.0f,
                             kGulfOrange, VinylFinish::kGloss));
    return doc;
  }

  // Default / "motorsport": bold twin white/gold racing stripes + #27 side/hood racing
  // number plates + checkerboard tail accent + matte carbon hood stripe.
  doc.name = "Motorsport Works #27";
  doc.base_paint_rgb = {0.76f, 0.09f, 0.11f};
  doc.base_finish = VinylFinish::kMetallic;

  const std::array<float, 4> kWhite{0.97f, 0.97f, 0.98f, 1.0f};
  const std::array<float, 4> kGold{0.92f, 0.74f, 0.18f, 1.0f};
  const std::array<float, 4> kCarbon{0.10f, 0.11f, 0.13f, 1.0f};

  // Matte carbon hood center panel.
  doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kRect, 0.50f, 0.26f, 0.44f, 0.42f, 0.0f,
                           kCarbon, VinylFinish::kMatte));
  // Bold twin white racing stripes with metallic gold outer pinstripes across hood/roof/deck.
  doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kStripe, 0.43f, 0.50f, 0.09f, 0.98f, 0.0f,
                           kWhite, VinylFinish::kGloss));
  doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kStripe, 0.57f, 0.50f, 0.09f, 0.98f, 0.0f,
                           kWhite, VinylFinish::kGloss));
  doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kStripe, 0.37f, 0.50f, 0.025f, 0.98f, 0.0f,
                           kGold, VinylFinish::kMetallic));
  doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kStripe, 0.63f, 0.50f, 0.025f, 0.98f, 0.0f,
                           kGold, VinylFinish::kMetallic));
  // Hood #27 racing number plate.
  doc.add_layer(make_layer(VinylSide::kTop, VinylShapeKind::kNumberPlate, 0.50f, 0.30f, 0.28f, 0.24f, 0.0f,
                           kWhite, VinylFinish::kGloss, VinylBlendMode::kAlpha, 27));

  // Side white/gold speed stripes + #27 door number plates on both Left and Right.
  for (VinylSide s : {VinylSide::kLeft, VinylSide::kRight}) {
    doc.add_layer(make_layer(s, VinylShapeKind::kStripe, 0.50f, 0.70f, 0.96f, 0.10f, 0.0f,
                             kWhite, VinylFinish::kGloss));
    doc.add_layer(make_layer(s, VinylShapeKind::kStripe, 0.50f, 0.62f, 0.96f, 0.03f, 0.0f,
                             kGold, VinylFinish::kMetallic));
    doc.add_layer(make_layer(s, VinylShapeKind::kChecker, 0.84f, 0.52f, 0.24f, 0.36f, 0.0f,
                             kWhite, VinylFinish::kGloss));
    doc.add_layer(make_layer(s, VinylShapeKind::kNumberPlate, 0.46f, 0.44f, 0.28f, 0.26f, 0.0f,
                             kWhite, VinylFinish::kGloss, VinylBlendMode::kAlpha, 27));
  }

  // Front nose twin stripes, checkerboard rear tail accent, matte carbon wing with gold end accents.
  doc.add_layer(make_layer(VinylSide::kFront, VinylShapeKind::kStripe, 0.42f, 0.50f, 0.12f, 0.94f, 0.0f,
                           kWhite, VinylFinish::kGloss));
  doc.add_layer(make_layer(VinylSide::kFront, VinylShapeKind::kStripe, 0.58f, 0.50f, 0.12f, 0.94f, 0.0f,
                           kWhite, VinylFinish::kGloss));
  doc.add_layer(make_layer(VinylSide::kRear, VinylShapeKind::kChecker, 0.50f, 0.50f, 0.90f, 0.42f, 0.0f,
                           kWhite, VinylFinish::kGloss));
  doc.add_layer(make_layer(VinylSide::kWing, VinylShapeKind::kRect, 0.50f, 0.50f, 0.96f, 0.72f, 0.0f,
                           kCarbon, VinylFinish::kMatte));
  doc.add_layer(make_layer(VinylSide::kWing, VinylShapeKind::kStripe, 0.50f, 0.50f, 0.92f, 0.14f, 0.0f,
                           kGold, VinylFinish::kMetallic));
  return doc;
}

std::string LiveryCompositor::serialize_livery(const LiveryDocument& doc) {
  std::string out;
  out.reserve(256 + doc.layers.size() * 96);
  out.append("shift-livery-comp 1\n");
  out.append("name ");
  out.append(quote_string(doc.name));
  out.push_back('\n');
  out.append("base ");
  out.append(fmt_float(doc.base_paint_rgb[0]));
  out.push_back(' ');
  out.append(fmt_float(doc.base_paint_rgb[1]));
  out.push_back(' ');
  out.append(fmt_float(doc.base_paint_rgb[2]));
  out.push_back(' ');
  out.append(std::to_string(static_cast<unsigned>(doc.base_finish)));
  out.push_back('\n');

  for (const VinylLayer& l : doc.layers) {
    write_layer_line(out, "layer", l);
  }
  for (const VinylGroup& g : doc.groups) {
    write_group_recursive(out, g, 0);
  }
  return out;
}

bool LiveryCompositor::parse_livery(std::string_view text, LiveryDocument& out, std::string* error) {
  LiveryDocument parsed;
  bool saw_header = false;
  std::vector<VinylGroup> group_stack;
  size_t line_no = 0;

  while (!text.empty()) {
    ++line_no;
    const size_t nl = text.find('\n');
    std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
    text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    if (line.empty() || line.front() == '#') continue;

    std::string_view cmd;
    if (!next_token(line, cmd)) continue;

    if (!saw_header) {
      unsigned ver = 0;
      if (cmd != "shift-livery-comp" || !parse_int_tok(line, ver) || ver != 1u) {
        if (error) *error = "invalid livery header (expected 'shift-livery-comp 1')";
        return false;
      }
      saw_header = true;
      continue;
    }

    if (cmd == "name") {
      if (!parse_quoted_string(line, parsed.name)) {
        if (error) *error = "malformed name on line " + std::to_string(line_no);
        return false;
      }
    } else if (cmd == "base") {
      unsigned fin = 0;
      if (!parse_float_tok(line, parsed.base_paint_rgb[0]) ||
          !parse_float_tok(line, parsed.base_paint_rgb[1]) ||
          !parse_float_tok(line, parsed.base_paint_rgb[2]) ||
          !parse_int_tok(line, fin) ||
          fin > static_cast<unsigned>(VinylFinish::kChrome)) {
        if (error) *error = "malformed base paint on line " + std::to_string(line_no);
        return false;
      }
      parsed.base_finish = static_cast<VinylFinish>(fin);
    } else if (cmd == "layer") {
      VinylLayer l;
      if (!parse_layer_fields(line, l)) {
        if (error) *error = "malformed layer on line " + std::to_string(line_no);
        return false;
      }
      if (!parsed.add_layer(l)) {
        if (error) *error = "layer exceeds kMaxLayersPerSide on line " + std::to_string(line_no);
        return false;
      }
    } else if (cmd == "group_begin") {
      if (group_stack.size() >= static_cast<size_t>(kMaxGroupRecursionDepth)) {
        if (error) *error = "group nesting too deep on line " + std::to_string(line_no);
        return false;
      }
      VinylGroup g;
      if (!parse_quoted_string(line, g.name) ||
          !parse_float_tok(line, g.offset_x) || !parse_float_tok(line, g.offset_y) ||
          !parse_float_tok(line, g.scale_x) || !parse_float_tok(line, g.scale_y) ||
          !parse_float_tok(line, g.rotation_deg)) {
        if (error) *error = "malformed group_begin on line " + std::to_string(line_no);
        return false;
      }
      group_stack.push_back(std::move(g));
    } else if (cmd == "glayer") {
      if (group_stack.empty()) {
        if (error) *error = "glayer outside group on line " + std::to_string(line_no);
        return false;
      }
      VinylLayer l;
      if (!parse_layer_fields(line, l)) {
        if (error) *error = "malformed glayer on line " + std::to_string(line_no);
        return false;
      }
      group_stack.back().layers.push_back(l);
    } else if (cmd == "group_end") {
      if (group_stack.empty()) {
        if (error) *error = "unmatched group_end on line " + std::to_string(line_no);
        return false;
      }
      VinylGroup finished = std::move(group_stack.back());
      group_stack.pop_back();
      if (group_stack.empty()) {
        parsed.groups.push_back(std::move(finished));
      } else {
        group_stack.back().child_groups.push_back(std::move(finished));
      }
    } else {
      if (error) *error = "unknown token '" + std::string(cmd) + "' on line " + std::to_string(line_no);
      return false;
    }
  }

  if (!saw_header) {
    if (error) *error = "empty livery document";
    return false;
  }
  if (!group_stack.empty()) {
    if (error) *error = "unclosed group_begin block";
    return false;
  }

  out = std::move(parsed);
  return true;
}

}  // namespace cars::livery
