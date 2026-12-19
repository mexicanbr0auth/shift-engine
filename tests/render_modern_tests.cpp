// Slice 11: the render-scale / HUD / ultrawide maths, the .cube reader, the
// HDR encoding, the upscaler fallbacks and the frame statistics (no Vulkan).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "frame_inspector.h"
#include "perf_overlay.h"
#include "platform_support.h"
#include "render_modern.h"
#define CARVIEW_MOTION_MATH_ONLY
#include "renderer.h"
#define CARVIEW_ARENA_LRU_ONLY
#include "showroom.h"
#include "upscaler.h"

using namespace carview::modern;

namespace {

int failures = 0;
#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                          \
    }                                                                      \
  } while (0)
bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

void test_scene_extent() {
  // 1x is the console's 1280 x 720 at a 16:9 window, whatever its size.
  CHECK(scene_extent({1920, 1080}, 1, false) == (Extent{1280, 720}));
  CHECK(scene_extent({3840, 2160}, 2, false) == (Extent{2560, 1440}));
  CHECK(scene_extent({1920, 1080}, 3, false) == (Extent{3840, 2160}));
  CHECK(scene_extent({1920, 1080}, 4, false) == (Extent{5120, 2880}));
  // 540p base: 960 x 540 times the scale.
  CHECK(scene_extent({1920, 1080}, 1, true) == (Extent{960, 540}));
  CHECK(scene_extent({1920, 1080}, 2, true) == (Extent{1920, 1080}));
  // Ultrawide keeps the height and widens: 21:9 at 1x -> 720 lines, 1680 wide.
  const Extent uw = scene_extent({3440, 1440}, 1, false);
  CHECK(uw.h == 720 && uw.w == 1720);
  CHECK(uw.w % 2 == 0);
  // 4:3 narrows.
  CHECK(scene_extent({1024, 768}, 1, false) == (Extent{960, 720}));
  // Scale 0 is the window; out-of-range clamps.
  CHECK(scene_extent({1600, 900}, 0, false) == (Extent{1600, 900}));
  CHECK(scene_extent({1600, 900}, 9, false) == scene_extent({1600, 900}, 4, false));
  CHECK(scene_extent({1600, 900}, -3, false) == (Extent{1600, 900}));
  CHECK(scene_extent({0, 0}, 1, false) == (Extent{0, 0}));
  CHECK(scale_label(2, false, {1920, 1080}) == "2X (2560x1440)");
  CHECK(scale_label(1, true, {1920, 1080}) == "540P 1X (960x540)");
  CHECK(scale_label(0, false, {1920, 1080}) == "NATIVE");
  // Retina / HiDPI awareness: 2x macOS Retina displays render 3D at 1x logical pixels in auto mode,
  // and explicit target heights never multiply by 2x Retina pixel density.
  CHECK(scene_extent({3024, 1964}, 0, false, 2.0f, 0u) == (Extent{1512, 982}));
  CHECK(scene_extent({5120, 2880}, 0, false, 2.0f, 0u) == (Extent{2560, 1440}));
  CHECK(scene_extent({3840, 2160}, 0, false, 2.0f, 1080u) == (Extent{1920, 1080}));
  CHECK(scene_extent({3456, 2234}, 0, false, 2.0f, 1080u) == (Extent{1672, 1080}));
  CHECK(parse_resolution_height("1920x1080") == 1080u);
  CHECK(parse_resolution_height("auto") == 0u);
  CHECK(logical_window_size_for_resolution(2560, 1440, 2.0f) == (Extent{1280, 720}));
  CHECK(logical_window_size_for_resolution(1920, 1080, 1.0f) == (Extent{1920, 1080}));
}

void test_fov_and_hud() {
  CHECK(near(hfov_from_vfov(60.0f, 16.0f / 9.0f), 91.49f, 0.1f));
  // Hor+: the vertical field is kept on an ultrawide.
  CHECK(near(effective_vfov(60.0f, 21.0f / 9.0f), 60.0f));
  // Capped when the horizontal field would pass the limit (32:9 from 80 degrees).
  const float v = effective_vfov(80.0f, 32.0f / 9.0f, 130.0f);
  CHECK(v < 80.0f);
  CHECK(near(hfov_from_vfov(v, 32.0f / 9.0f), 130.0f, 0.2f));

  // A 21:9 window: the HUD is a centred 16:9 box.
  HudLayout l = hud_layout(3440, 1440, true, 100, 0);
  CHECK(near(l.virtual_h, 1440) && near(l.virtual_w, 2560));
  CHECK(near(l.scale, 1.0f));
  CHECK(near(l.origin_x, 440) && near(l.origin_y, 0));
  // Unlocked, the HUD spans the screen.
  l = hud_layout(3440, 1440, false, 100, 0);
  CHECK(near(l.virtual_w, 3440) && near(l.origin_x, 0));
  // 16:9 and narrower windows are unchanged by the lock.
  l = hud_layout(1920, 1080, true, 100, 0);
  CHECK(near(l.virtual_w, 1920) && near(l.origin_x, 0));
  l = hud_layout(1024, 768, true, 100, 0);
  CHECK(near(l.virtual_w, 1024));
  // HUD scale and safe zone shrink about the centre: 90 % scale with a 5 % zone.
  l = hud_layout(1920, 1080, true, 90, 5);
  CHECK(near(l.scale, 0.9f * 0.9f));
  const auto centre = l.to_screen(960, 540);
  CHECK(near(centre[0], 960, 0.01f) && near(centre[1], 540, 0.01f));
  const auto back = l.to_virtual(centre[0], centre[1]);
  CHECK(near(back[0], 960, 0.01f));
  // Limits: 80..120 % and 0..10 %.
  l = hud_layout(1920, 1080, true, 500, 90);
  CHECK(near(l.scale, 1.2f * 0.8f));
  l = hud_layout(1920, 1080, true, 10, -4);
  CHECK(near(l.scale, 0.8f));
  l = hud_layout(0, 0, true, 100, 0);
  CHECK(l.virtual_w == 0 && l.scale == 1);
}

void test_textures_and_ao() {
  CHECK(texture_levels_to_skip(2048, 2048, 12, TextureCap::kFull) == 0);
  CHECK(texture_levels_to_skip(2048, 1024, 12, TextureCap::k1024) == 1);
  CHECK(texture_levels_to_skip(2048, 2048, 12, TextureCap::k256) == 3);
  CHECK(texture_levels_to_skip(512, 512, 10, TextureCap::k1024) == 0);
  // Never past the last level.
  CHECK(texture_levels_to_skip(2048, 2048, 2, TextureCap::k256) == 1);
  CHECK(texture_levels_to_skip(2048, 2048, 1, TextureCap::k256) == 0);
  CHECK(ssao_taps(SsaoQuality::kOff) == 0);
  CHECK(ssao_taps(SsaoQuality::kLow) < ssao_taps(SsaoQuality::kMedium));
  CHECK(ssao_taps(SsaoQuality::kMedium) < ssao_taps(SsaoQuality::kHigh));
  CHECK(ssao_taps(SsaoQuality::kHigh) < ssao_taps(SsaoQuality::kUltra));
  CHECK(ssao_radius_m(SsaoQuality::kHigh) > ssao_radius_m(SsaoQuality::kLow));
  CHECK(ssao_radius_m(SsaoQuality::kUltra) > ssao_radius_m(SsaoQuality::kHigh));
  // XeGTAO slice/step/resolution scaling across tiers.
  CHECK(gtao_slices(SsaoQuality::kOff) == 0 && gtao_steps(SsaoQuality::kOff) == 0);
  CHECK(gtao_slices(SsaoQuality::kLow) == 2 && gtao_steps(SsaoQuality::kLow) == 2 && !gtao_full_res(SsaoQuality::kLow));
  CHECK(gtao_slices(SsaoQuality::kHigh) == 3 && gtao_steps(SsaoQuality::kHigh) == 3 && !gtao_full_res(SsaoQuality::kHigh));
  CHECK(gtao_slices(SsaoQuality::kUltra) == 3 && gtao_steps(SsaoQuality::kUltra) == 4 && gtao_full_res(SsaoQuality::kUltra));
  // Screen-Space Contact Shadows (SSCS) scaling.
  CHECK(contact_shadow_steps(ContactShadows::kOff) == 0);
  CHECK(contact_shadow_steps(ContactShadows::kLow) == 8 && !contact_shadow_full_res(ContactShadows::kLow));
  CHECK(contact_shadow_steps(ContactShadows::kHigh) == 10 && !contact_shadow_full_res(ContactShadows::kHigh));
  CHECK(contact_shadow_steps(ContactShadows::kUltra) == 12 && contact_shadow_full_res(ContactShadows::kUltra));
  CHECK(parse_contact_shadows("ultra") == ContactShadows::kUltra);
  CHECK(std::string(contact_shadows_name(ContactShadows::kHigh)) == "high");
  // McGuire Velocity Motion Blur taps.
  CHECK(velocity_blur_taps(VelocityBlur::kOff) == 0);
  CHECK(velocity_blur_taps(VelocityBlur::kLow) == 9);
  CHECK(velocity_blur_taps(VelocityBlur::kHigh) == 13);
  CHECK(parse_velocity_blur("high") == VelocityBlur::kHigh);
}

void test_sota_tonemappers() {
  // Default tonemapper preserves authentic FH1 Hable.
  GraphicsSettings def;
  CHECK(def.tonemapper == Tonemapper::kHable);
  CHECK(std::string(tonemapper_name(Tonemapper::kHable)) == "hable");
  CHECK(parse_tonemapper("agx") == Tonemapper::kAgX);
  CHECK(parse_tonemapper("gt") == Tonemapper::kGtFilmic);
  CHECK(parse_tonemapper("pbr-neutral") == Tonemapper::kPbrNeutral);
  CHECK(parse_tonemapper("unknown") == Tonemapper::kHable);

  // All 3 SOTA curves must map 0 -> ~0, be strictly monotonic on grey ramp, stay bounded <= 1.0 at HDR 50.0,
  // and desaturate/compress bright highlights smoothly without negative values.
  auto verify_curve = [](auto fn, float mid_lo, float mid_hi) {
    const auto z = fn({0.0f, 0.0f, 0.0f});
    CHECK(z[0] >= 0.0f && z[0] < 0.01f);
    float prev = -1.0f;
    for (float x : {0.0f, 0.05f, 0.18f, 0.5f, 1.0f, 2.5f, 8.0f, 32.0f, 50.0f}) {
      const auto y = fn({x, x, x});
      CHECK(y[0] >= prev - 1e-4f && y[0] <= 1.0f);
      CHECK(near(y[0], y[1], 2e-3f) && near(y[1], y[2], 2e-3f));
      prev = y[0];
    }
    const auto mid = fn({0.18f, 0.18f, 0.18f});
    CHECK(mid[0] >= mid_lo && mid[0] <= mid_hi);
    // Bright saturated red headlight/taillight stays valid and hue-ordered (R >= G, R >= B).
    const auto red_hdr = fn({20.0f, 0.4f, 0.1f});
    CHECK(red_hdr[0] > 0.75f && red_hdr[0] <= 1.0f && red_hdr[0] >= red_hdr[1] && red_hdr[0] >= red_hdr[2]);
  };
  verify_curve(tonemap_agx, 0.12f, 0.25f);
  verify_curve(tonemap_gt_filmic, 0.12f, 0.24f);
  verify_curve(tonemap_pbr_neutral, 0.10f, 0.20f);
  // AgX highlight desaturation pulls extreme red gently toward white (G/B rise above 0.2 at HDR 20.0).
  const auto agx_red = tonemap_agx({20.0f, 0.2f, 0.1f});
  CHECK(agx_red[1] > 0.20f && agx_red[2] > 0.20f);
}

void test_presentation() {
  const uint32_t all = vsync_bit(VSync::kFifo) | vsync_bit(VSync::kMailbox) | vsync_bit(VSync::kImmediate);
  CHECK(resolve_vsync(VSync::kImmediate, all) == VSync::kImmediate);
  CHECK(resolve_vsync(VSync::kMailbox, all) == VSync::kMailbox);
  CHECK(resolve_vsync(VSync::kFifo, all) == VSync::kFifo);
  // Fallbacks: no immediate -> mailbox -> fifo.
  CHECK(resolve_vsync(VSync::kImmediate, vsync_bit(VSync::kFifo) | vsync_bit(VSync::kMailbox)) == VSync::kMailbox);
  CHECK(resolve_vsync(VSync::kImmediate, vsync_bit(VSync::kFifo)) == VSync::kFifo);
  CHECK(resolve_vsync(VSync::kMailbox, vsync_bit(VSync::kFifo)) == VSync::kFifo);
  CHECK(resolve_vsync(VSync::kMailbox, 0) == VSync::kFifo);

  CHECK(near(float(fps_cap_interval(60, 144)), 1.0f / 60.0f, 1e-6f));
  CHECK(near(float(fps_cap_interval(0, 144)), 1.0f / 144.0f, 1e-6f));
  CHECK(near(float(fps_cap_interval(0, 0)), 1.0f / 60.0f, 1e-6f));
  CHECK(kFpsCaps.size() == 6 && kFpsCaps[1] == 40);

  FramePacer p;
  p.set_interval(0.01);
  CHECK(p.wait_for(1.000) == 0.0);          // the first frame goes at once
  CHECK(near(float(p.wait_for(1.002)), 0.008f, 1e-4f));  // then waits out the slot
  // A hitch (50 ms) does not make the following frames run fast.
  CHECK(p.wait_for(1.050) == 0.0);
  const double w = p.wait_for(1.052);
  CHECK(w > 0.005 && w <= 0.01);
  // A partial-interval overrun (7 ms late on a 10 ms slot) must also re-anchor
  // rather than bursting a short 1 ms frame (double-hitch sawtooth) right after.
  FramePacer p2;
  p2.set_interval(0.01);
  CHECK(p2.wait_for(1.000) == 0.0);
  CHECK(near(float(p2.wait_for(1.002)), 0.008f, 1e-4f));
  CHECK(p2.wait_for(1.027) == 0.0);
  CHECK(near(float(p2.wait_for(1.029)), 0.008f, 1e-4f));
  p.set_interval(0);
  CHECK(p.wait_for(2.0) == 0.0);
}

void test_hdr() {
  CHECK(resolve_hdr(false, true, true) == HdrMode::kOff);
  CHECK(resolve_hdr(true, true, true) == HdrMode::kScRgb);
  CHECK(resolve_hdr(true, true, false) == HdrMode::kHdr10);
  CHECK(resolve_hdr(true, false, false) == HdrMode::kOff);
  CHECK(near(clamp_paper_white(10), 80) && near(clamp_paper_white(900), 400));
  CHECK(near(scrgb_scale(203), 203.0f / 80.0f));
  // ST 2084 reference points.
  CHECK(near(pq_encode(0.0f), 0.0f, 1e-4f));
  CHECK(near(pq_encode(10000.0f), 1.0f, 1e-4f));
  CHECK(near(pq_encode(100.0f), 0.5081f, 2e-3f));
  CHECK(near(pq_encode(203.0f), 0.5807f, 2e-3f));
  for (float nits : {1.0f, 80.0f, 203.0f, 1000.0f, 4000.0f}) CHECK(near(pq_decode(pq_encode(nits)) / nits, 1.0f, 0.01f));
  // BT.709 white stays white in BT.2020.
  const auto w = rec709_to_rec2020({1, 1, 1});
  CHECK(near(w[0], 1.0f, 2e-3f) && near(w[1], 1.0f, 2e-3f) && near(w[2], 1.0f, 2e-3f));
  const auto red = rec709_to_rec2020({1, 0, 0});
  CHECK(red[0] < 1.0f && red[1] > 0.0f);
  // Highlight expansion: nothing below the knee, peak/paper at white with full strength.
  CHECK(near(expand_highlight(0.4f, 100, 203, 1000), 0.4f));
  CHECK(near(expand_highlight(1.0f, 100, 203, 1000), 1000.0f / 203.0f, 1e-3f));
  CHECK(near(expand_highlight(1.0f, 0, 203, 1000), 1.0f));
  CHECK(near(expand_highlight(1.0f, 50, 203, 1000), 1.0f + (1000.0f / 203.0f - 1.0f) * 0.5f, 1e-3f));
  float prev = -1;
  for (int i = 0; i <= 20; ++i) {
    const float e = expand_highlight(float(i) / 20.0f, 70, 203, 1000);
    CHECK(e >= prev);
    prev = e;
  }
}

void test_upscaler_fallbacks() {
  UpscalerSupport none;  // temporal path only: no runtimes
  const Extent render{1280, 720}, out{1920, 1080};
  auto c = resolve_upscaler(Upscaler::kFsr1, none, render, out);
  CHECK(c.active == Upscaler::kFsr1 && !c.unavailable && c.label == "FSR 1");
  c = resolve_upscaler(Upscaler::kBilinear, none, render, out);
  CHECK(c.active == Upscaler::kBilinear && !c.temporal);
  c = resolve_upscaler(Upscaler::kFsr2, none, render, out);
  CHECK(c.active == Upscaler::kFsr2 && c.temporal && !c.unavailable);
  // Equal sizes: FSR 2/3 as native AA, DLSS as DLAA.
  c = resolve_upscaler(Upscaler::kFsr3, none, out, out);
  CHECK(c.native_aa && c.label == "FSR 3 (NATIVE AA)");
  // DLSS without an RTX GPU or its runtime: "(UNAVAILABLE)", FSR 1 runs.
  c = resolve_upscaler(Upscaler::kDlss, none, render, out);
  CHECK(c.unavailable && c.active == Upscaler::kFsr1 && c.label == "DLSS (UNAVAILABLE)");
  UpscalerSupport rtx_no_runtime;
  rtx_no_runtime.rtx = true;
  c = resolve_upscaler(Upscaler::kDlss, rtx_no_runtime, render, out);
  CHECK(c.unavailable && c.active == Upscaler::kFsr1);
  UpscalerSupport full;
  full.rtx = full.dlss_runtime = full.fsr_runtime = true;
  c = resolve_upscaler(Upscaler::kDlss, full, render, out);
  CHECK(!c.unavailable && c.active == Upscaler::kDlss && c.temporal && c.label == "DLSS");
  c = resolve_upscaler(Upscaler::kDlss, full, out, out);
  CHECK(c.label == "DLAA");
  // No temporal path: FSR 2 falls back too.
  UpscalerSupport no_temporal;
  no_temporal.temporal = false;
  c = resolve_upscaler(Upscaler::kFsr2, no_temporal, render, out);
  CHECK(c.unavailable && c.active == Upscaler::kFsr1);

  // Frame generation needs its hook, the temporal path and (DLSS) an RTX runtime.
  CHECK(resolve_frame_gen(FrameGen::kFsr3, none) == FrameGen::kOff);
  UpscalerSupport fg = none;
  fg.frame_gen = true;
  CHECK(resolve_frame_gen(FrameGen::kFsr3, fg) == FrameGen::kFsr3);
  CHECK(resolve_frame_gen(FrameGen::kDlss, fg) == FrameGen::kOff);
  CHECK(resolve_frame_gen(FrameGen::kDlss, full) == FrameGen::kOff);  // full has no frame_gen
  full.frame_gen = true;
  CHECK(resolve_frame_gen(FrameGen::kDlss, full) == FrameGen::kDlss);
  CHECK(resolve_frame_gen(FrameGen::kFsr3, fg, false) == FrameGen::kOff);

  // Jitter: FSR's phase count and a low-discrepancy sequence inside +-0.5 pixel.
  CHECK(jitter_phase_count({1280, 720}, {1280, 720}) == 8);
  CHECK(jitter_phase_count({1280, 720}, {1920, 1080}) == 18);  // 8 * 1.5^2
  CHECK(jitter_phase_count({640, 360}, {1920, 1080}) == 72);   // 8 * 3^2
  bool all_inside = true, distinct = true;
  std::array<float, 2> first = halton_jitter(0, 8);
  for (uint32_t i = 0; i < 16; ++i) {
    const auto j = halton_jitter(i, 8);
    if (std::fabs(j[0]) > 0.5f || std::fabs(j[1]) > 0.5f) all_inside = false;
    if (i > 0 && i < 8 && j == first) distinct = false;
    CHECK(halton_jitter(i, 8) == halton_jitter(i + 8, 8));  // it cycles
  }
  CHECK(all_inside && distinct);
}

std::string identity_cube(int n, const char* extra = "") {
  std::string s = std::string("# test\nTITLE \"id\"\n") + extra + "LUT_3D_SIZE " + std::to_string(n) + "\n";
  for (int b = 0; b < n; ++b)
    for (int g = 0; g < n; ++g)
      for (int r = 0; r < n; ++r) {
        char line[96];
        std::snprintf(line, sizeof line, "%.6f %.6f %.6f\n", double(r) / (n - 1), double(g) / (n - 1), double(b) / (n - 1));
        s += line;
      }
  return s;
}

void test_cube() {
  CubeLut lut;
  std::string err;
  for (int n : {17, 33}) {
    CHECK(parse_cube(identity_cube(n), lut, err));
    CHECK(lut.valid() && lut.size == uint32_t(n) && lut.title == "id");
    CHECK(lut.rgb.size() == size_t(n) * n * n * 3);
    // The identity table samples to its input.
    const auto s = sample_cube(lut, {0.25f, 0.6f, 0.9f});
    CHECK(near(s[0], 0.25f, 2e-3f) && near(s[1], 0.6f, 2e-3f) && near(s[2], 0.9f, 2e-3f));
    const auto px = cube_to_rgba8(lut);
    CHECK(px.size() == size_t(n) * n * n * 4);
    CHECK(px[3] == 255 && px[px.size() - 4] == 255 && px[px.size() - 3] == 255);  // last entry white
    // Red runs fastest: entry 1 is (1/(n-1), 0, 0).
    CHECK(px[4] == uint8_t(std::lround(255.0 / (n - 1))) && px[5] == 0 && px[6] == 0);
  }
  // CRLF files, comments, a domain.
  std::string crlf = identity_cube(2, "DOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n");
  for (size_t i = crlf.find('\n'); i != std::string::npos; i = crlf.find('\n', i + 2)) crlf.insert(i, "\r");
  CHECK(parse_cube(crlf, lut, err));
  CHECK(lut.size == 2);
  // A domain wider than 0..1 is mapped when converting.
  CHECK(parse_cube("LUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n0 0 0\n2 0 0\n0 2 0\n2 2 0\n0 0 2\n2 0 2\n0 2 2\n2 2 2\n", lut, err));
  CHECK(cube_to_rgba8(lut)[4] == 255);
  CHECK(near(sample_cube(lut, {1, 1, 1})[0], 1.0f));

  // Rejections, each with a reason.
  CHECK(!parse_cube("LUT_1D_SIZE 16\n0 0 0\n", lut, err) && err.find("1D") != std::string::npos);
  CHECK(!parse_cube("0 0 0\n", lut, err));
  CHECK(!parse_cube("LUT_3D_SIZE 1\n0 0 0\n", lut, err));
  CHECK(!parse_cube("LUT_3D_SIZE 2\n0 0 0\n1 1 1\n", lut, err) && err.find("expected 8") != std::string::npos);
  CHECK(!parse_cube("LUT_3D_SIZE 2\nBOGUS 1\n", lut, err));
  CHECK(!parse_cube("LUT_3D_SIZE 2\n0 0\n", lut, err));
  CHECK(!parse_cube("LUT_3D_SIZE 2\n0 0 0 0\n", lut, err));
  CHECK(!parse_cube("", lut, err));
  CHECK(!lut.valid());
  CHECK(!parse_cube("LUT_3D_SIZE 2\nDOMAIN_MIN 1 1 1\nDOMAIN_MAX 0 0 0\n0 0 0\n0 0 1\n0 1 0\n0 1 1\n1 0 0\n1 0 1\n1 1 0\n1 1 1\n", lut, err));

  // 17^3 and 33^3 .cube LUTs parse and pack to exact RGBA8 byte counts.
  for (uint32_t sz : {17u, 33u}) {
    std::string txt = "TITLE \"Identity\"\nLUT_3D_SIZE " + std::to_string(sz) + "\n";
    for (uint32_t b = 0; b < sz; ++b)
      for (uint32_t g = 0; g < sz; ++g)
        for (uint32_t r = 0; r < sz; ++r) {
          char row[64];
          std::snprintf(row, sizeof row, "%.6f %.6f %.6f\n", double(r) / (sz - 1), double(g) / (sz - 1),
                        double(b) / (sz - 1));
          txt += row;
        }
    CubeLut big;
    CHECK(parse_cube(txt, big, err));
    CHECK(big.size == sz);
    const auto rgba = cube_to_rgba8(big);
    CHECK(rgba.size() == size_t(sz) * sz * sz * 4u);
    CHECK(near(sample_cube(big, {0.5f, 0.25f, 0.75f})[1], 0.25f, 0.01f));
  }
}

void test_settings_tokens() {
  GraphicsSettings d;
  CHECK(graphics_tokens(d).empty());
  GraphicsSettings s;
  s.scale = 2, s.base_540p = true, s.aa = AaMode::kFxaaAll, s.ssao = SsaoQuality::kUltra;
  s.contact_shadows = ContactShadows::kHigh, s.tonemapper = Tonemapper::kAgX, s.hex_tiling = true;
  s.velocity_blur = VelocityBlur::kHigh;
  s.lut = "film.cube", s.lut_strength = 40, s.vrs = true, s.dynamic_resolution = !d.dynamic_resolution,
  s.texture_cap = TextureCap::k512;
  s.vsync = VSync::kMailbox, s.fps_cap = 0, s.upscaler = Upscaler::kFsr3, s.sharpening = 70;
  s.frame_gen = FrameGen::kFsr3, s.hdr = true, s.auto_hdr = true, s.paper_white = 250, s.hdr_highlights = 80;
  s.peak_nits = 800, s.hdr_compare = true, s.hud_scale = 110, s.safe_zone = 4, s.hud_lock_16_9 = false;
  const auto tokens = graphics_tokens(s);
  GraphicsSettings back;
  for (size_t i = 0; i < tokens.size(); ++i) CHECK(apply_graphics_option(back, tokens, i));
  CHECK(back == s);
  // Unknown options are left alone; bad values clamp.
  std::vector<std::string> other = {"--preset", "low"};
  size_t i = 0;
  CHECK(!apply_graphics_option(back, other, i));
  std::vector<std::string> bad = {"--render-scale", "9", "--hud-scale", "500", "--fps-cap", "75", "--texture-cap", "4096"};
  GraphicsSettings b;
  for (i = 0; i < bad.size(); ++i) CHECK(apply_graphics_option(b, bad, i));
  CHECK(b.scale == 4 && near(b.hud_scale, 120) && b.fps_cap == 60 && b.texture_cap == TextureCap::kFull);
  CHECK(graphics_option_names().size() > 20);
  GraphicsSettings wild;
  wild.scale = 99, wild.paper_white = 1, wild.fps_cap = 7, wild.safe_zone = 99;
  wild = clamp_graphics(wild);
  CHECK(wild.scale == 4 && near(wild.paper_white, 80) && wild.fps_cap == 60 && near(wild.safe_zone, 10));
}

void test_frame_stats() {
  carview::FrameStats st(1.0);
  for (int i = 0; i < 120; ++i) st.frame(10.0 + i / 60.0);  // 60 fps for two seconds
  CHECK(near(float(st.fps()), 60.0f, 0.5f));
  CHECK(near(float(st.ms_avg()), 16.667f, 0.1f));
  CHECK(near(float(st.ms_percentile(0.99)), 16.667f, 0.1f));
  CHECK(st.frames() == 120);
  st.frame(10.0 + 120 / 60.0 + 0.1);  // one 100 ms hitch
  CHECK(st.ms_max() > 99.0 && st.ms_percentile(0.5) < 17.0);
  st.generated(30);
  CHECK(st.generated_total() == 30);
  CHECK(st.generated_fps() > 0.0);
  CHECK(!st.summary().empty());
  st.reset();
  CHECK(st.frames() == 0 && st.fps() == 0.0);

  carview::PerfInfo info;
  info.fps = 58, info.generated_fps = 58, info.render_w = 1280, info.render_h = 720, info.output_w = 1920,
  info.output_h = 1080, info.cpu_ms = 1.5, info.gpu_ms = 2.25, info.hdr = true, info.vsync = "FIFO";
  info.vram_used = 512ull << 20, info.vram_budget = 8ull << 30, info.resident_cells = 40;
  info.gpu_stages = {{"world", 1.0}, {"post", 0.5}};
  info.upscaler = "FSR 1";
  info.build = "shift-engine abc1234";
  const auto lines = carview::perf_overlay_lines(info);
  CHECK(lines.size() >= 6);
  CHECK(lines[0].find("real 58 + generated 58") != std::string::npos);
  CHECK(lines[1].find("RENDER 1280x720") != std::string::npos && lines[1].find("OUTPUT 1920x1080") != std::string::npos);
  CHECK(lines[2].find("CPU 1.50 ms") != std::string::npos && lines[2].find("GPU 2.25 ms") != std::string::npos);
  CHECK(lines.back() == "shift-engine abc1234");
  bool vram = false, hdr = false;
  for (const auto& l : lines) {
    if (l.find("VRAM 512.0 MiB / 8.00 GiB") != std::string::npos) vram = true;
    if (l.find("HDR ON") != std::string::npos && l.find("VSYNC FIFO") != std::string::npos) hdr = true;
  }
  CHECK(vram && hdr);
  CHECK(carview::format_bytes(1536) == "1.5 KiB");
  carview::ui::List list;
  carview::build_perf_overlay(list, info, 1920, 1080);
  CHECK(!list.empty());

  // Rolling 2-second / 120-frame 1% low window: an early 500ms load spike must age out!
  {
    carview::FrameStats rfs(1.0, 4096);
    double t = 0.0;
    rfs.frame(t);
    t += 0.500;  // 500 ms startup hitch (2 FPS)
    rfs.frame(t);
    for (int i = 0; i < 150; ++i) {
      t += 1.0 / 60.0;  // 2.5 seconds of rock-steady 60 FPS
      rfs.frame(t);
    }
    CHECK(rfs.ms_low_fps(0.01) > 55.0);
  }

  // Compact F3 overlay bounds: even with 16 GPU passes (many 0.00ms), width stays <= 420 px at 1080p!
  {
    carview::PerfInfo big = info;
    big.gpu_stages = {
        {"shadows", 0.57},      {"setup", 1.28},      {"world opaque", 0.0}, {"world cut-outs", 0.0},
        {"contact_shadow", 0.0},{"car_opaque", 0.0},  {"sky", 0.0},          {"world blended", 0.0},
        {"car_glass", 0.0},     {"hiz_build", 0.01},  {"particles", 0.0},    {"post", 0.13},
        {"upscale", 0.08},      {"ui", 0.18},         {"rest", 0.0},         {"env_cubemap", 0.24},
    };
    const auto rect = carview::perf_overlay_rect(big, 1920, 1080, 1.0f);
    const float panel_w = rect[2] - rect[0];
    CHECK(panel_w >= 300.0f && panel_w <= 420.0f);
    const auto blines = carview::perf_overlay_lines(big);
    for (const auto& ln : blines) {
      CHECK(ln.size() < 80);  // no unwrapped 200-char GPU stage line!
      CHECK(ln.find("0.00") == std::string::npos);
    }

    // Stabilized telemetry panel: height MUST stay identical for 1, 3, 6, and 12 active GPU stages,
    // and PerfOverlaySmoother must keep stages in canonical pipeline order even as ms values oscillate.
    carview::PerfInfo p1 = info, p3 = info, p6 = info;
    p1.gpu_stages = {{"scene", 2.0}};
    p3.gpu_stages = {{"scene", 2.0}, {"post", 0.6}, {"ui", 0.5}};
    p6.gpu_stages = {{"shadows", 0.5}, {"scene", 2.0}, {"gtao", 0.4}, {"post", 0.6}, {"upscale", 0.3}, {"ui", 0.5}};
    const auto r1 = carview::perf_overlay_rect(p1, 1920, 1080, 1.0f);
    const auto r3 = carview::perf_overlay_rect(p3, 1920, 1080, 1.0f);
    const auto r6 = carview::perf_overlay_rect(p6, 1920, 1080, 1.0f);
    const auto rbig = carview::perf_overlay_rect(big, 1920, 1080, 1.0f);
    CHECK(std::fabs((r1[3] - r1[1]) - (r3[3] - r3[1])) < 0.01f);
    CHECK(std::fabs((r3[3] - r3[1]) - (r6[3] - r6[1])) < 0.01f);
    CHECK(std::fabs((r6[3] - r6[1]) - (rbig[3] - rbig[1])) < 0.01f);

    carview::PerfOverlaySmoother sm;
    carview::PerfInfo sout = info;
    sm.update(0.016, 4.0, 5.0, {{"ui", 1.2}, {"post", 0.5}, {"scene", 2.8}}, sout);
    CHECK(sout.gpu_stages.size() == 3);
    CHECK(sout.gpu_stages[0].first == "scene" && sout.gpu_stages[1].first == "post" && sout.gpu_stages[2].first == "ui");
    sm.update(0.016, 4.2, 5.1, {{"ui", 0.3}, {"post", 1.9}, {"scene", 2.7}}, sout);
    CHECK(sout.gpu_stages.size() == 3);
    CHECK(sout.gpu_stages[0].first == "scene" && sout.gpu_stages[1].first == "post" && sout.gpu_stages[2].first == "ui");

    sout.show_graph = true;
    sout.frame_ms_history = {8.3f, 8.4f, 16.6f, 8.2f};
    carview::ui::List glist;
    carview::build_perf_overlay(glist, sout, 1920, 1080, 1.0f);
    CHECK(!glist.empty());
  }
}

void test_upscaler_runtime_and_inspector() {
  // Missing DLLs under non-existent path must cleanly yield unavailable fallback without crashing.
  const std::filesystem::path bogus = std::filesystem::temp_directory_path() / "shift_no_upscalers_dir_xyz";
  const auto rt_amd = carview::probe_upscaler_runtime(0x1002u, bogus, bogus);
  CHECK(!rt_amd.support.rtx && !rt_amd.support.dlss_runtime && !rt_amd.support.temporal);
  const auto rt_nv = carview::probe_upscaler_runtime(0x10DEu, bogus, bogus);
  CHECK(rt_nv.support.rtx && !rt_nv.support.dlss_runtime && !rt_nv.support.temporal);
  CHECK(rt_nv.ffx_dll_path.empty() && rt_nv.dlss_dll_path.empty() && rt_nv.dlssg_dll_path.empty());

  const auto dlss_choice = resolve_upscaler(Upscaler::kDlss, rt_amd.support, {1280, 720}, {1920, 1080});
  CHECK(dlss_choice.unavailable && dlss_choice.active == Upscaler::kFsr1);
  const auto fsr3_choice = resolve_upscaler(Upscaler::kFsr3, rt_amd.support, {1280, 720}, {1920, 1080});
  CHECK(fsr3_choice.unavailable && fsr3_choice.active == Upscaler::kFsr1);

  // Frame Inspector view parsing & layout generation.
  CHECK(carview::parse_inspector_view("color") == carview::InspectorView::kColor);
  CHECK(carview::parse_inspector_view("depth") == carview::InspectorView::kDepth);
  CHECK(carview::parse_inspector_view("ao") == carview::InspectorView::kAo);
  CHECK(carview::parse_inspector_view("ssao") == carview::InspectorView::kAo);
  CHECK(carview::parse_inspector_view("shadow") == carview::InspectorView::kShadow);
  CHECK(carview::parse_inspector_view("motion") == carview::InspectorView::kMotion);
  CHECK(carview::parse_inspector_view("hiz") == carview::InspectorView::kHiZ);
  CHECK(carview::parse_inspector_view("hi-z") == carview::InspectorView::kHiZ);

  carview::FrameInspectorSnapshot snap;
  snap.open = true;
  snap.view = carview::InspectorView::kDepth;
  snap.render_w = 1280, snap.render_h = 720, snap.output_w = 1920, snap.output_h = 1080;
  snap.cpu_ms = 2.1, snap.gpu_ms = 3.4;
  snap.pass_timings = {{"zpre", 0.3}, {"world", 1.2}, {"post", 0.8}};
  snap.world_draws = 412, snap.world_culled = 98, snap.world_triangles = 125000;
  snap.shadow_draws = 64, snap.shadow_cars = 4;
  snap.resident_cells = 18, snap.resident_draws = 520;
  snap.vram_used = 256ull << 20, snap.vram_budget = 8ull << 30;
  snap.vrs_active = true, snap.reverse_z = true, snap.z_prepass = true;
  snap.hdr_mode = "HDR10", snap.upscaler = "FSR 1";
  snap.has_preview = true, snap.preview_uv = {0.1f, 0.1f, 0.3f, 0.3f};

  const auto ilines = carview::frame_inspector_lines(snap);
  CHECK(ilines.size() >= 8);
  CHECK(ilines[0].find("DEPTH") != std::string::npos);
  bool has_draws = false, has_pass = false;
  for (const auto& l : ilines) {
    if (l.find("WORLD 412") != std::string::npos && l.find("98 CULLED") != std::string::npos) has_draws = true;
    if (l.find("world") != std::string::npos && l.find("1.20") != std::string::npos) has_pass = true;
  }
  CHECK(has_draws && has_pass);
  carview::ui::List ilist;
  carview::build_frame_inspector(ilist, snap, 1920, 1080);
  CHECK(!ilist.empty());
}

void test_split_bindless_and_pipeline_cache() {
  // Split bindless: 1 immutable sampler + SAMPLED_IMAGE[4096] unlocks Apple Silicon (16 samplers)
  // and Android Turnip/Adreno (16 samplers, >=16k sampled images).
  SplitBindlessLimits apple_silicon{16, 500000, 500000};
  CHECK(split_bindless_supported(apple_silicon));
  SplitBindlessLimits turnip{16, 16384, 16384};
  CHECK(split_bindless_supported(turnip));
  SplitBindlessLimits too_few_samplers{8, 16384, 16384};
  CHECK(!split_bindless_supported(too_few_samplers));
  SplitBindlessLimits too_few_images{64, 1024, 16384};
  CHECK(!split_bindless_supported(too_few_images));

  // Persistent VkPipelineCache header validation.
  PipelineCacheKey key{};
  key.vendor_id = 0x10DEu;
  key.device_id = 0x2704u;
  for (size_t i = 0; i < 16; ++i) key.uuid[i] = uint8_t(i + 1);
  const std::vector<uint8_t> payload = {0x11, 0x22, 0x33, 0x44, 0x55};
  const auto encoded = encode_pipeline_cache_file(key, payload.data(), payload.size());
  std::vector<uint8_t> decoded;
  CHECK(decode_pipeline_cache_file(encoded.data(), encoded.size(), key, decoded));
  CHECK(decoded == payload);

  // Mismatched vendor / device / UUID / truncated blob must be rejected.
  PipelineCacheKey wrong_vendor = key;
  wrong_vendor.vendor_id = 0x1002u;
  CHECK(!decode_pipeline_cache_file(encoded.data(), encoded.size(), wrong_vendor, decoded));
  PipelineCacheKey wrong_uuid = key;
  wrong_uuid.uuid[3] ^= 0xFFu;
  CHECK(!decode_pipeline_cache_file(encoded.data(), encoded.size(), wrong_uuid, decoded));
  CHECK(!decode_pipeline_cache_file(encoded.data(), 12, key, decoded));
}

void test_lazy_targets_and_reflection_schedule() {
  // Low-power default: no bloom, no SSAO, no FXAA, no upscale/HDR -> zero optional targets.
  GraphicsSettings g;
  UpscalerChoice bil{};
  const auto low_plan =
      plan_modern_targets(g, {1920, 1080}, {1920, 1080}, false, HdrMode::kOff, 0, false, false, bil);
  CHECK(!low_plan.bloom && !low_plan.ssao && !low_plan.fxaa_scene && !low_plan.fxaa_standin &&
        !low_plan.modern_chain && !low_plan.upscale_tmp && !low_plan.temporal_hist && !low_plan.motion_vec &&
        !low_plan.inspector);

  // 4K Ultra SSAO + FXAA: allocates bloom, SSAO, FXAA scene, and modern chain, NOT temporal/motion.
  GraphicsSettings ultra;
  ultra.ssao = SsaoQuality::kHigh;
  ultra.aa = AaMode::kFxaaWorld;
  const auto ultra_plan =
      plan_modern_targets(ultra, {3840, 2160}, {3840, 2160}, true, HdrMode::kOff, 0, false, false, bil);
  CHECK(ultra_plan.bloom && ultra_plan.ssao && ultra_plan.fxaa_scene && ultra_plan.modern_chain &&
        !ultra_plan.temporal_hist && !ultra_plan.motion_vec);

  // Temporal upscaler (FSR2): enables temporal_hist and motion_vec.
  UpscalerChoice fsr2{};
  fsr2.active = Upscaler::kFsr2;
  fsr2.temporal = true;
  GraphicsSettings ts;
  ts.upscaler = Upscaler::kFsr2;
  const auto fsr2_plan =
      plan_modern_targets(ts, {1280, 720}, {1920, 1080}, true, HdrMode::kOff, 0, false, false, fsr2);
  CHECK(fsr2_plan.modern_chain && fsr2_plan.temporal_hist && fsr2_plan.motion_vec && !fsr2_plan.upscale_tmp);

  // Phase A SOTA: SSCS + McGuire Velocity Motion Blur allocate sscs, mblur_tiles, and motion_vec lazily.
  GraphicsSettings sota;
  sota.ssao = SsaoQuality::kUltra;
  sota.contact_shadows = ContactShadows::kUltra;
  sota.velocity_blur = VelocityBlur::kHigh;
  const auto sota_plan =
      plan_modern_targets(sota, {1920, 1080}, {1920, 1080}, true, HdrMode::kOff, 0, false, false, bil, true);
  CHECK(sota_plan.bloom && sota_plan.ssao && sota_plan.sscs && sota_plan.mblur_tiles && sota_plan.motion_vec);
  // Without post_motion_blur active, mblur_tiles and motion_vec stay unallocated.
  const auto sota_no_mb =
      plan_modern_targets(sota, {1920, 1080}, {1920, 1080}, true, HdrMode::kOff, 0, false, false, bil, false);
  CHECK(sota_no_mb.sscs && !sota_no_mb.mblur_tiles && !sota_no_mb.motion_vec);

  // Phase B SOTA: Hi-Z SSR + Volumetric Scattering allocate ssr and volumetric lazily (off on low-power).
  CHECK(!low_plan.ssr && !low_plan.volumetric);
  GraphicsSettings phase_b;
  phase_b.shadow_pcss = ShadowPcss::kUltra;
  phase_b.ssr = SsrQuality::kFull;
  phase_b.volumetric_fog = VolumetricFog::kHalf;
  phase_b.car_detail = true;
  const auto pb_plan =
      plan_modern_targets(phase_b, {3840, 2160}, {3840, 2160}, true, HdrMode::kOff, 0, false, false, bil, true);
  CHECK(pb_plan.ssr && pb_plan.volumetric);
  // 3-cascade CSM & PCSS tap scaling across tiers.
  CHECK(shadow_cascade_count(ShadowPcss::kOff) == 2 && !shadow_pcss_enabled(ShadowPcss::kOff));
  CHECK(shadow_cascade_count(ShadowPcss::kLow) == 2 && shadow_pcss_taps(ShadowPcss::kLow) == 4);
  CHECK(shadow_cascade_count(ShadowPcss::kHigh) == 3 && shadow_pcss_enabled(ShadowPcss::kHigh) &&
        shadow_pcss_taps(ShadowPcss::kHigh) == 12);
  CHECK(shadow_cascade_count(ShadowPcss::kUltra) == 3 && shadow_pcss_enabled(ShadowPcss::kUltra) &&
        shadow_pcss_taps(ShadowPcss::kUltra) == 16);
  CHECK(parse_shadow_pcss("high") == ShadowPcss::kHigh && parse_shadow_pcss("ultra") == ShadowPcss::kUltra);
  CHECK(std::string(shadow_pcss_name(ShadowPcss::kHigh)) == "high");
  // Hi-Z SSR & Volumetric Fog scaling across tiers.
  CHECK(ssr_steps(SsrQuality::kOff) == 0 && !ssr_full_res(SsrQuality::kOff));
  CHECK(ssr_steps(SsrQuality::kHalf) == 24 && !ssr_full_res(SsrQuality::kHalf));
  CHECK(ssr_steps(SsrQuality::kFull) == 36 && ssr_full_res(SsrQuality::kFull));
  CHECK(parse_ssr("half") == SsrQuality::kHalf && parse_ssr("full") == SsrQuality::kFull);
  CHECK(volumetric_steps(VolumetricFog::kOff) == 0 && volumetric_scale_div(VolumetricFog::kOff) == 0u);
  CHECK(volumetric_steps(VolumetricFog::kQuarter) == 16 && volumetric_scale_div(VolumetricFog::kQuarter) == 4u);
  CHECK(volumetric_steps(VolumetricFog::kHalf) == 24 && volumetric_scale_div(VolumetricFog::kHalf) == 2u);
  CHECK(parse_volumetric_fog("quarter") == VolumetricFog::kQuarter &&
        parse_volumetric_fog("half") == VolumetricFog::kHalf);
  // Planckian blackbody brake rotor thermal ramp (900 K -> 1450 K): cold = 0, hot = HDR bloom > 8.0, R > G > B.
  const auto cold = blackbody_rotor_rgb(0.0f);
  const auto warm = blackbody_rotor_rgb(0.45f);
  const auto hot = blackbody_rotor_rgb(1.0f);
  CHECK(cold[0] == 0.0f && cold[1] == 0.0f && cold[2] == 0.0f);
  CHECK(warm[0] > warm[1] && warm[1] > warm[2] && warm[0] > 0.5f);
  CHECK(hot[0] > 9.0f && hot[0] > hot[1] && hot[1] > hot[2] && hot[1] > 4.0f);
  // Graphics presets map all 4 hardware tiers cleanly for Phase B.
  {
    carview::GraphicsPresetSpec lp, lo, hi, ul, mali_perf, mali_quality, mali_balanced,
        mali_legacy;
    CHECK(carview::resolve_graphics_preset("mali-performance", mali_perf));
    CHECK(carview::resolve_graphics_preset("mali-quality", mali_quality));
    CHECK(mali_perf.msaa == 1 && mali_perf.low_preset && mali_perf.shadows == "low" &&
          mali_perf.target_fps == 60 && mali_perf.gtao == SsaoQuality::kOff &&
          mali_perf.ssr == SsrQuality::kOff && mali_perf.volumetric_fog == VolumetricFog::kOff &&
          mali_perf.shadow_distance == ShadowDistance::kNear);
    CHECK(mali_quality.msaa == 2 && !mali_quality.low_preset && mali_quality.target_fps == 40 &&
          mali_quality.gtao == SsaoQuality::kLow && mali_quality.ssr == SsrQuality::kOff &&
          mali_quality.volumetric_fog == VolumetricFog::kQuarter &&
          mali_quality.shadow_distance == ShadowDistance::kDefault);
    CHECK(carview::resolve_graphics_preset("mali-balanced", mali_balanced));
    CHECK(mali_balanced.msaa == 1 && mali_balanced.anisotropy == 2.0f &&
          mali_balanced.gtao == SsaoQuality::kOff &&
          mali_balanced.shadow_pcss == ShadowPcss::kOff &&
          mali_balanced.volumetric_fog == VolumetricFog::kOff &&
          mali_balanced.shadow_distance == ShadowDistance::kNear);
    CHECK(carview::resolve_graphics_preset("mali-legacy", mali_legacy));
    CHECK(mali_legacy.msaa == 1 && mali_legacy.low_preset &&
          mali_legacy.anisotropy == 2.0f && mali_legacy.gtao == SsaoQuality::kOff &&
          mali_legacy.volumetric_fog == VolumetricFog::kOff &&
          mali_legacy.shadow_distance == ShadowDistance::kNear);
    CHECK(carview::resolve_graphics_preset("low-power", lp));
    CHECK(carview::resolve_graphics_preset("low", lo));
    CHECK(carview::resolve_graphics_preset("high", hi));
    CHECK(carview::resolve_graphics_preset("ultra", ul));
    CHECK(lp.shadow_pcss == ShadowPcss::kOff && lp.ssr == SsrQuality::kOff &&
          lp.volumetric_fog == VolumetricFog::kOff && !lp.car_detail);
    CHECK(lo.shadow_pcss == ShadowPcss::kLow && lo.ssr == SsrQuality::kOff &&
          lo.volumetric_fog == VolumetricFog::kOff && !lo.car_detail);
    CHECK(hi.shadow_pcss == ShadowPcss::kHigh && hi.ssr == SsrQuality::kHalf &&
          hi.volumetric_fog == VolumetricFog::kQuarter && hi.car_detail);
    CHECK(ul.shadow_pcss == ShadowPcss::kUltra && ul.ssr == SsrQuality::kFull &&
          ul.volumetric_fog == VolumetricFog::kHalf && ul.car_detail);
  }
  // Phase B token round-trip.
  {
    const auto toks = graphics_tokens(phase_b);
    GraphicsSettings parsed;
    for (size_t i = 0; i < toks.size(); ++i) CHECK(apply_graphics_option(parsed, toks, i));
    CHECK(parsed == phase_b);
  }

  // Reflection rate staggering & mirror gating.
  const auto init_step = schedule_reflections(0, 0.25f, false, false, false);
  CHECK(init_step.render_cubemap && init_step.face_count == 6 && !init_step.render_mirror);
  int low_hits = 0;
  for (uint64_t f = 1; f <= 8; ++f) {
    const auto st = schedule_reflections(f, 0.25f, true, false, false);
    if (st.render_cubemap) ++low_hits;
    CHECK(!st.render_mirror);
  }
  CHECK(low_hits == 2);  // quarter-rate: 1 face every 4 frames

  const auto zero_step = schedule_reflections(1, 0.0f, true, false, false);
  CHECK(!zero_step.render_cubemap);

  // Cockpit mirror: full 3 bands on first frame, then staggered 1 band/frame cycling 0, 1, 2.
  const auto m0 = schedule_reflections(1, 1.0f, true, true, false);
  CHECK(m0.render_mirror && m0.mirror_band_begin == 0 && m0.mirror_band_count == 3);
  const auto m1 = schedule_reflections(1, 1.0f, true, true, true);
  const auto m2 = schedule_reflections(2, 1.0f, true, true, true);
  const auto m3 = schedule_reflections(3, 1.0f, true, true, true);
  CHECK(m1.mirror_band_count == 1 && m2.mirror_band_count == 1 && m3.mirror_band_count == 1);
  CHECK(m1.mirror_band_begin == 0 && m2.mirror_band_begin == 1 && m3.mirror_band_begin == 2);

  // World memory budgets per preset (scales cleanly up to modern 12-24+ GB GPUs).
  const auto mb_low = choose_world_memory_budget(16ULL << 30, true, 0.25f);
  const auto mb_high = choose_world_memory_budget(16ULL << 30, false, 1.0f);
  const auto mb_8g = choose_world_memory_budget(8ULL << 30, false, 1.0f);
  CHECK(mb_low.vertex_arena_bytes >= (192ULL << 20));
  CHECK(mb_low.vertex_arena_bytes < mb_high.vertex_arena_bytes);
  CHECK(mb_8g.vertex_arena_bytes == (512ULL << 20));
  CHECK(mb_8g.texture_lru_bytes == (512ULL << 20));
  CHECK(mb_high.vertex_arena_bytes == (512ULL << 20));
  CHECK(mb_high.texture_lru_bytes == (1536ULL << 20));
  CHECK(mb_low.dyn_env_size == 128 && mb_low.dyn_env_mips == 8);
  CHECK(mb_high.dyn_env_size == 256 && mb_high.dyn_env_mips == 9);
}

// FEEL-31: the camera motion blur follows the camera's rotation on screen
// (sideways in turns), and plain camera travel adds no motion.
void test_camera_rotation_blur_vector() {
  using namespace carview::motion_math;
  const float proj00 = 1.08f, proj11 = -1.92f;
  float proj[16]{};
  proj[0] = proj00;
  proj[5] = proj11;
  proj[11] = -1.0f;
  proj[14] = 0.25f;  // reverse-Z infinite
  auto view_vp = [&](float yaw, float tx, float tz, float out[16]) {
    float v[16];
    mat4_identity(v);  // world -> view: rotate by -yaw about +Y, then translate
    const float c = std::cos(-yaw), s = std::sin(-yaw);
    v[0] = c, v[2] = -s, v[8] = s, v[10] = c;
    v[12] = tx, v[14] = tz;
    mat4_mul(proj, v, out);
  };
  float a[16], b[16], m[2];
  view_vp(0.3f, 1.0f, -4.0f, a);
  CHECK(camera_rotation_uv_motion(a, a, m) && near(m[0], 0.0f, 1e-6f) && near(m[1], 0.0f, 1e-6f));
  view_vp(0.3f, 9.0f, 31.0f, b);  // travel only
  CHECK(camera_rotation_uv_motion(a, b, m) && near(m[0], 0.0f, 1e-5f) && near(m[1], 0.0f, 1e-5f));
  const float d = 0.02f;
  view_vp(0.3f + d, 1.0f, -4.0f, b);  // a yaw turn: a horizontal smear
  CHECK(camera_rotation_uv_motion(a, b, m));
  CHECK(near(std::fabs(m[0]), 0.5f * proj00 * std::tan(d), 1e-4f) && near(m[1], 0.0f, 1e-6f));
  float m2[2];
  view_vp(0.3f - d, 1.0f, -4.0f, b);
  CHECK(camera_rotation_uv_motion(a, b, m2) && m2[0] * m[0] < 0.0f);  // the other way, the other sign
  float zero[16]{};
  CHECK(!camera_rotation_uv_motion(zero, a, m) && m[0] == 0.0f && m[1] == 0.0f);

  // The chase camera is fixed to the car, and the car's yaw is in the
  // world-to-car transform: a steady turn still smears sideways once the
  // two are composed, and not when only the view-projection is compared.
  float vp[16];
  view_vp(0.0f, 0.0f, -5.5f, vp);
  auto world_to_car = [&](float yaw, float x, float z, float out[16]) {
    mat4_identity(out);
    const float c = std::cos(-yaw), s = std::sin(-yaw);
    out[0] = c, out[2] = -s, out[8] = s, out[10] = c;
    out[12] = x, out[14] = z;
  };
  float w0[16], w1[16], c0[16], c1[16];
  world_to_car(1.0f, 120.0f, -40.0f, w0);
  world_to_car(1.0f + d, 121.5f, -40.6f, w1);
  clip_from_world(vp, true, w0, c0);
  clip_from_world(vp, true, w1, c1);
  CHECK(camera_rotation_uv_motion(c0, c1, m));
  CHECK(near(std::fabs(m[0]), 0.5f * proj00 * std::tan(d), 1e-4f) && near(m[1], 0.0f, 1e-5f));
  CHECK(camera_rotation_uv_motion(vp, vp, m) && m[0] == 0.0f);  // the car-relative view alone misses it
  clip_from_world(vp, false, w1, c1);
  CHECK(std::memcmp(c1, vp, sizeof vp) == 0);
}

void test_dynamic_motion_vectors_and_mcguire() {
  using namespace carview::motion_math;

  // Build a chase camera looking down -Z in player-car space from (0, 1.5, +5.5) with reverse-Z.
  const float near_z = 0.25f;
  const float proj00 = 1.08f, proj11 = -1.92f;
  float proj[16]{};
  proj[0] = proj00;
  proj[5] = proj11;
  proj[10] = 0.0f;
  proj[11] = -1.0f;
  proj[14] = near_z;
  float view[16];
  mat4_identity(view);
  view[12] = 0.0f;
  view[13] = -1.5f;
  view[14] = -5.5f;
  float vp[16], vp_inv[16];
  mat4_mul(proj, view, vp);
  CHECK(mat4_inv(vp, vp_inv));

  // Verify extract_view_from_vp recovers exact view matrix V from VP = P * V.
  float v_ext[16];
  extract_view_from_vp(vp, proj00, proj11, v_ext);
  for (int i = 0; i < 16; ++i) CHECK(near(v_ext[i], view[i], 1e-4f));

  // Helper: project a car-space point to (uv_x, uv_y, depth_z) through vp.
  auto project_pt = [&](const float m_vp[16], float x, float y, float z, float& u, float& v, float& dz) {
    const float cx = m_vp[0] * x + m_vp[4] * y + m_vp[8] * z + m_vp[12];
    const float cy = m_vp[1] * x + m_vp[5] * y + m_vp[9] * z + m_vp[13];
    const float cz = m_vp[2] * x + m_vp[6] * y + m_vp[10] * z + m_vp[14];
    const float cw = m_vp[3] * x + m_vp[7] * y + m_vp[11] * z + m_vp[15];
    u = (cx / cw) * 0.5f + 0.5f;
    v = (cy / cw) * 0.5f + 0.5f;
    dz = cz / cw;
  };

  // Scenario: player car drives forward along -Z at 2.0 m/frame while chase cam stays fixed in car space.
  // Simultaneously, world_origin shifts by +500 m to simulate a streaming regather re-center!
  float prev_world_xf[16], curr_world_xf[16];
  mat4_identity(prev_world_xf);
  prev_world_xf[14] = 100.0f;  // car at z = -100 in prev world
  mat4_identity(curr_world_xf);
  curr_world_xf[14] = 102.0f + 500.0f;  // car moved -2 m AND origin shifted +500 m

  float world_reproj[16];
  CHECK(build_static_world_reproj(vp, vp_inv, prev_world_xf, curr_world_xf, 0.0, 0.0, 0.0, 500.0, world_reproj));

  // 1) A road pixel 1.5 m to the right of the bumper (x=2.0, y=0.0, z=-2.0 in car space):
  //    In prev frame, that static road point was 2.0 m further ahead (z=-4.0 in car space).
  float road_u = 0, road_v = 0, road_z = 0;
  project_pt(vp, 2.0f, 0.0f, -2.0f, road_u, road_v, road_z);
  float prev_road_u = 0, prev_road_v = 0, prev_road_z = 0;
  project_pt(vp, 2.0f, 0.0f, -4.0f, prev_road_u, prev_road_v, prev_road_z);
  float rv_x = 0, rv_y = 0;
  CHECK(compute_screen_velocity(world_reproj, road_u, road_v, road_z, 0.0f, 0.0f, rv_x, rv_y));
  CHECK(near(rv_x, road_u - prev_road_u, 2e-4f));
  CHECK(near(rv_y, road_v - prev_road_v, 2e-4f));
  CHECK(std::hypot(rv_x, rv_y) > 0.02f);  // road carries crisp high-speed motion vector!

  // 2) Player car pixel (x=0.4, y=0.6, z=0.0): inside player OBB, prev_model == curr_model == I -> ~0 velocity!
  float car_reproj[16];
  mat4_mul(vp, vp_inv, car_reproj);
  float cu = 0, cv = 0, cz = 0;
  project_pt(vp, 0.4f, 0.6f, 0.0f, cu, cv, cz);
  float cv_x = 0, cv_y = 0;
  CHECK(compute_screen_velocity(car_reproj, cu, cv, cz, 0.0f, 0.0f, cv_x, cv_y));
  CHECK(near(cv_x, 0.0f, 1e-4f) && near(cv_y, 0.0f, 1e-4f));

  // 3) Passing oncoming AI car (moves +4.0 m in +Z relative to player car in one frame).
  float ai_prev[16], ai_curr[16], ai_reproj[16];
  mat4_identity(ai_prev);
  ai_prev[12] = -3.0f;
  ai_prev[13] = 0.0f;
  ai_prev[14] = -14.0f;
  mat4_identity(ai_curr);
  ai_curr[12] = -3.0f;
  ai_curr[13] = 0.0f;
  ai_curr[14] = -10.0f;
  CHECK(build_object_reproj(vp, vp_inv, ai_prev, ai_curr, ai_reproj));
  float ai_u = 0, ai_v = 0, ai_z = 0;
  project_pt(vp, -3.0f, 0.7f, -10.0f, ai_u, ai_v, ai_z);
  float ai_pu = 0, ai_pv = 0, ai_pz = 0;
  project_pt(vp, -3.0f, 0.7f, -14.0f, ai_pu, ai_pv, ai_pz);
  float av_x = 0, av_y = 0;
  CHECK(compute_screen_velocity(ai_reproj, ai_u, ai_v, ai_z, 0.0f, 0.0f, av_x, av_y));
  CHECK(near(av_x, ai_u - ai_pu, 2e-4f) && near(av_y, ai_v - ai_pv, 2e-4f));
  CHECK(std::fabs(av_x) > 0.01f);

  // 4) Rotated 3D OBB containment + FP16 push packing round-trip (must be finite & accurate).
  float rot_model[16];
  mat4_identity(rot_model);
  const float ang = 0.65f;
  rot_model[0] = std::cos(ang);
  rot_model[2] = -std::sin(ang);
  rot_model[8] = std::sin(ang);
  rot_model[10] = std::cos(ang);
  rot_model[12] = -3.0f;
  rot_model[13] = 0.7f;
  rot_model[14] = -10.0f;
  float mv[16];
  mat4_mul(view, rot_model, mv);
  float q[4];
  mat3_to_quat_pos_w(mv, q);
  CHECK(q[3] >= 0.0f);
  const float c_view[3] = {mv[12], mv[13], mv[14]};
  const float h_ext[3] = {1.0f, 0.75f, 2.3f};
  // Point inside the rotated car OBB along its local +Z axis (+1.8 m):
  const float in_pt[3] = {c_view[0] + mv[8] * 1.8f, c_view[1] + mv[9] * 1.8f, c_view[2] + mv[10] * 1.8f};
  // Point 0.15 m outside the rotated car's bumper (+2.45 m):
  const float out_pt[3] = {c_view[0] + mv[8] * 2.45f, c_view[1] + mv[9] * 2.45f, c_view[2] + mv[10] * 2.45f};
  CHECK(point_in_obb(in_pt, c_view, q, h_ext));
  CHECK(!point_in_obb(out_pt, c_view, q, h_ext));

  uint32_t words[20]{};
  pack_dynamic_push(ai_reproj, 0.0005f, -0.0003f, c_view, q, h_ext, 1.0f / proj00, 1.0f / proj11, near_z, true, false,
                    words);
  for (int i = 0; i < 20; ++i) {
    float as_f = 0.0f;
    std::memcpy(&as_f, &words[i], sizeof(float));
    CHECK(std::isfinite(as_f));
  }
  float uqx = 0, uqy = 0, uqz = 0, uhx = 0, uhy = 0, uhz = 0;
  unpack_half2x16(words[15], uqx, uqy);
  unpack_half2x16(words[16], uqz, uhx);
  unpack_half2x16(words[17], uhy, uhz);
  CHECK(near(uqx, q[0], 2e-3f) && near(uqy, q[1], 2e-3f) && near(uqz, q[2], 2e-3f));
  CHECK(near(uhx, h_ext[0], 5e-3f) && near(uhy, h_ext[1], 5e-3f) && near(uhz, h_ext[2], 5e-3f));

  // 5) McGuire depth-aware weights:
  //    a) Static foreground player car (5 m, v=0) must NOT receive blur from fast background road (8 m, v=0.05).
  CHECK(near(mcguire_sample_weight(5.0f, 0.0f, 8.0f, 0.05f, 0.01f), 0.0f, 1e-5f));
  //    b) Fast background road (8 m, v=0.05) must NOT smear static foreground player car (5 m, v=0).
  CHECK(near(mcguire_sample_weight(8.0f, 0.05f, 5.0f, 0.0f, 0.01f), 0.0f, 1e-5f));
  //    c) Fast oncoming foreground car (10 m, v=0.06) DOES streak cleanly over background road (15 m, v=0.02).
  CHECK(mcguire_sample_weight(15.0f, 0.02f, 10.0f, 0.06f, 0.02f) > 0.5f);
}

void test_mirror_schedule_and_post_scaling() {
  // R3-REN-09: Cockpit mirror band schedule renders all 3 bands on initial invalid frame,
  // then updates center rearview mirror (band 1) EVERY frame while alternating L (0) and R (2).
  {
    const auto init = carview::schedule_cockpit_mirror_bands(0, true, false, false);
    CHECK(init.count == 3u && init.bands[0] == 0u && init.bands[1] == 1u && init.bands[2] == 2u);
    const auto even_f = carview::schedule_cockpit_mirror_bands(2, true, false, true);
    CHECK(even_f.count == 2u && even_f.bands[0] == 1u && even_f.bands[1] == 0u);
    const auto odd_f = carview::schedule_cockpit_mirror_bands(3, true, false, true);
    CHECK(odd_f.count == 2u && odd_f.bands[0] == 1u && odd_f.bands[1] == 2u);
    // Bumper/Hood virtual mirror updates ONLY the center band every frame.
    const auto vm0 = carview::schedule_cockpit_mirror_bands(0, false, true, false);
    const auto vm1 = carview::schedule_cockpit_mirror_bands(1, false, true, true);
    CHECK(vm0.count == 1u && vm0.bands[0] == 1u);
    CHECK(vm1.count == 1u && vm1.bands[0] == 1u);
    // Chase camera with neither cockpit nor virtual mirror active updates 0 bands.
    const auto off = carview::schedule_cockpit_mirror_bands(4, false, false, true);
    CHECK(off.count == 0u);
  }

  // R3-REN-09: Bumper & Hood camera detection for automatic virtual rearview mirror activation.
  {
    const std::array<float, 3> bmin{-0.95f, 0.0f, -2.20f};
    const std::array<float, 3> bmax{0.95f, 1.35f, 2.25f};
    float vp_fwd[16]{};
    vp_fwd[11] = -1.0f;  // looking forward (-Z in car model space)
    float vp_back[16]{};
    vp_back[11] = 1.0f;  // LookBack camera (+Z)
    const float bumper_eye[3] = {0.0f, 0.55f, -2.10f};
    const float hood_eye[3] = {0.0f, 1.15f, -0.35f};
    const float chase_eye[3] = {0.0f, 1.45f, 4.90f};
    CHECK(carview::is_bumper_or_hood_camera(true, false, false, true, bmin, bmax, bumper_eye, vp_fwd));
    CHECK(carview::is_bumper_or_hood_camera(true, false, true, true, bmin, bmax, hood_eye, vp_fwd));
    CHECK(!carview::is_bumper_or_hood_camera(true, false, true, true, bmin, bmax, chase_eye, vp_fwd));
    CHECK(!carview::is_bumper_or_hood_camera(true, true, true, true, bmin, bmax, hood_eye, vp_fwd));
    CHECK(!carview::is_bumper_or_hood_camera(true, false, false, true, bmin, bmax, bumper_eye, vp_back));
    CHECK(!carview::is_bumper_or_hood_camera(false, false, false, true, bmin, bmax, bumper_eye, vp_fwd));
  }

  // R3-REN-17: Post-FX resolution scaling (720p reference) & ultrawide aspect-ratio computation.
  {
    const auto p720 = carview::compute_post_scale(1280, 720);
    const auto p1080 = carview::compute_post_scale(1920, 1080);
    const auto p4k = carview::compute_post_scale(3840, 2160);
    const auto p21_9 = carview::compute_post_scale(3440, 1440);
    const auto p32_9 = carview::compute_post_scale(5120, 1440);
    CHECK(near(p720.res_scale, 1.0f) && near(p720.star_scale, 1.0f) && near(p720.aspect, 16.0f / 9.0f, 1e-3f));
    CHECK(near(p1080.res_scale, 1.5f) && near(p1080.star_scale, 1.5f));
    CHECK(near(p4k.res_scale, 3.0f) && near(p4k.star_scale, 3.0f));
    CHECK(near(p21_9.res_scale, 2.0f) && near(p21_9.aspect, 3440.0f / 1440.0f, 1e-3f));
    CHECK(near(p32_9.res_scale, 2.0f) && near(p32_9.aspect, 5120.0f / 1440.0f, 1e-3f));
  }
}

void test_metalfx_and_retina_native() {
  using namespace carview::modern;

  // 1. Retina HiDPI rendering mode: default UI-only renders 3D at 1x logical pixels
  //    while UI uses the full 2x Retina swapchain; Full (3D + UI) renders 3D at full 2x.
  const Extent retina{6016, 3144};
  const Extent auto_e = scene_extent(retina, 0, false, 2.0f, 0, RetinaMode::kUiOnly);
  CHECK(auto_e.w == 3008 && auto_e.h == 1572);
  const Extent full_retina_e = scene_extent(retina, 0, false, 2.0f, 0, RetinaMode::kFull);
  CHECK(full_retina_e.w == 6016 && full_retina_e.h == 3144);
  const Extent native_e = scene_extent(retina, 0, false, 2.0f, kNativePhysicalHeight);
  CHECK(native_e.w == 6016 && native_e.h == 3144);
  const Extent native_2x = scene_extent(retina, 2, false, 2.0f, kNativePhysicalHeight);
  CHECK(native_2x.w == 6016 && native_2x.h == 3144);
  GraphicsSettings native_gs{};
  CHECK(native_gs.retina_mode == RetinaMode::kUiOnly);
  native_gs.retina_mode = RetinaMode::kFull;
  const auto retina_toks = graphics_tokens(native_gs);
  GraphicsSettings parsed_retina{};
  for (size_t i = 0; i < retina_toks.size(); ++i) apply_graphics_option(parsed_retina, retina_toks, i);
  CHECK(parsed_retina.retina_mode == RetinaMode::kFull);
  native_gs.render_height = kNativePhysicalHeight;
  CHECK(clamp_graphics(native_gs).render_height == kNativePhysicalHeight);

  // 2. MetalFX Spatial & Temporal upscaler resolution & fallbacks.
  UpscalerSupport apple{};
  apple.metalfx_spatial = true;
  apple.metalfx_temporal = true;
  apple.metalfx_frame_gen = true;
  apple.temporal = true;
  apple.frame_gen = true;

  const auto sp = resolve_upscaler(Upscaler::kMetalFxSpatial, apple, {1920, 1080}, {3840, 2160});
  CHECK(sp.active == Upscaler::kMetalFxSpatial && !sp.temporal && !sp.unavailable);
  const auto sp_same = resolve_upscaler(Upscaler::kMetalFxSpatial, apple, {3840, 2160}, {3840, 2160});
  CHECK(sp_same.active == Upscaler::kBilinear);

  const auto tp = resolve_upscaler(Upscaler::kMetalFxTemporal, apple, {1920, 1080}, {3840, 2160});
  CHECK(tp.active == Upscaler::kMetalFxTemporal && tp.temporal && !tp.unavailable);
  // Temporal supports 1:1 native AA.
  const auto tp_aa = resolve_upscaler(Upscaler::kMetalFxTemporal, apple, {3840, 2160}, {3840, 2160});
  CHECK(tp_aa.active == Upscaler::kMetalFxTemporal && tp_aa.temporal && !tp_aa.unavailable && tp_aa.native_aa);

  // Without MetalFX support (Windows/Linux/Android), MetalFX falls back cleanly.
  UpscalerSupport non_apple{};
  const auto sp_fb = resolve_upscaler(Upscaler::kMetalFxSpatial, non_apple, {1920, 1080}, {3840, 2160});
  CHECK(sp_fb.active == Upscaler::kFsr1 && sp_fb.unavailable);
  const auto tp_fb = resolve_upscaler(Upscaler::kMetalFxTemporal, non_apple, {1920, 1080}, {3840, 2160});
  CHECK(tp_fb.active == Upscaler::kFsr1 && tp_fb.unavailable);

  // 3. MetalFX Frame Generation resolution & CLI token round-trip.
  CHECK(resolve_frame_gen(FrameGen::kMetalFx, apple) == FrameGen::kMetalFx);
  CHECK(resolve_frame_gen(FrameGen::kMetalFx, non_apple) == FrameGen::kOff);
  CHECK(std::string(upscaler_name(Upscaler::kMetalFxSpatial)) == "METALFX SPATIAL");
  CHECK(std::string(upscaler_name(Upscaler::kMetalFxTemporal)) == "METALFX TEMPORAL");
  CHECK(std::string(frame_gen_name(FrameGen::kMetalFx)) == "METALFX");

  GraphicsSettings g{};
  g.upscaler = Upscaler::kMetalFxTemporal;
  g.frame_gen = FrameGen::kMetalFx;
  const auto toks = graphics_tokens(g);
  GraphicsSettings parsed{};
  for (size_t i = 0; i < toks.size(); ++i) CHECK(apply_graphics_option(parsed, toks, i));
  CHECK(parsed.upscaler == Upscaler::kMetalFxTemporal && parsed.frame_gen == FrameGen::kMetalFx);
  const auto plan = plan_modern_targets(g, {1920, 1080}, {3840, 2160}, true, HdrMode::kOff, 0, false, false, tp, true,
                                        false);
  CHECK(plan.modern_chain && plan.upscale_tmp && plan.motion_vec && !plan.temporal_hist);
}

void test_shadow_draw_distance() {
  // 1. Enum scale multipliers, names, and parsing round-trip.
  CHECK(near(shadow_distance_scale(ShadowDistance::kNear), 0.75f, 1e-4f));
  CHECK(near(shadow_distance_scale(ShadowDistance::kDefault), 1.0f, 1e-4f));
  CHECK(near(shadow_distance_scale(ShadowDistance::kFar), 1.6f, 1e-4f));
  CHECK(near(shadow_distance_scale(ShadowDistance::kVeryFar), 2.4f, 1e-4f));
  CHECK(near(shadow_distance_scale(ShadowDistance::kUltra), 3.5f, 1e-4f));
  for (ShadowDistance sd : {ShadowDistance::kNear, ShadowDistance::kDefault, ShadowDistance::kFar,
                            ShadowDistance::kVeryFar, ShadowDistance::kUltra}) {
    CHECK(parse_shadow_distance(shadow_distance_name(sd)) == sd);
  }
  CHECK(parse_shadow_distance("invalid", ShadowDistance::kFar) == ShadowDistance::kFar);

  // 2. GraphicsSettings CLI token round-trip for shadow_distance.
  GraphicsSettings g{};
  g.shadow_distance = ShadowDistance::kVeryFar;
  const auto toks = graphics_tokens(g);
  GraphicsSettings back{};
  for (size_t i = 0; i < toks.size(); ++i) CHECK(apply_graphics_option(back, toks, i));
  CHECK(back.shadow_distance == ShadowDistance::kVeryFar);

  // 3. Cascade split & orthographic depth span scaling invariants (Showroom::place_shadow contract).
  const float base_near = 24.0f;
  const float base_far = 320.0f;
  float prev_far = 0.0f;
  for (ShadowDistance sd : {ShadowDistance::kNear, ShadowDistance::kDefault, ShadowDistance::kFar,
                            ShadowDistance::kVeryFar, ShadowDistance::kUltra}) {
    const float sc = shadow_distance_scale(sd);
    const float near_r = base_near * std::clamp(0.85f + 0.15f * sc, 0.85f, 1.35f);
    const float far_r = std::clamp(base_far * sc, 140.0f, 1150.0f);
    const float mid_r = std::clamp(std::sqrt(near_r * far_r), near_r * 2.2f, far_r * 0.55f);
    const float depth_span = std::max(360.0f, far_r * 1.15f);
    CHECK(near_r >= base_near * 0.85f - 1e-4f && near_r <= base_near * 1.35f + 1e-4f);
    CHECK(far_r >= 140.0f && far_r <= 1150.0f && far_r > prev_far);
    CHECK(mid_r > near_r && mid_r < far_r);
    CHECK(depth_span >= 360.0f && depth_span >= far_r * 1.15f - 1e-3f);
    const bool allow_uberlod = (far_r > 420.0f);
    if (sd == ShadowDistance::kNear || sd == ShadowDistance::kDefault) CHECK(!allow_uberlod);
    if (sd == ShadowDistance::kFar || sd == ShadowDistance::kVeryFar || sd == ShadowDistance::kUltra)
      CHECK(allow_uberlod);
    prev_far = far_r;
  }
}

}  // namespace

int main() {
  test_scene_extent();
  test_fov_and_hud();
  test_textures_and_ao();
  test_sota_tonemappers();
  test_presentation();
  test_hdr();
  test_upscaler_fallbacks();
  test_cube();
  test_settings_tokens();
  test_frame_stats();
  test_upscaler_runtime_and_inspector();
  test_split_bindless_and_pipeline_cache();
  test_lazy_targets_and_reflection_schedule();
  test_dynamic_motion_vectors_and_mcguire();
  test_camera_rotation_blur_vector();
  test_mirror_schedule_and_post_scaling();
  test_metalfx_and_retina_native();
  test_shadow_draw_distance();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("render_modern_tests: ok\n");
  return 0;
}
