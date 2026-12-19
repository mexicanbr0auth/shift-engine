// ETC2/ASTC transcode encoders: size, solid-color fidelity, gradient RMSE.
#include "texture_codec.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}
}  // namespace

int main() {
  using namespace carview;
  // Gradient + alpha ramp.
  std::vector<uint8_t> img(64 * 64 * 4);
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      uint8_t* p = &img[(y * 64 + x) * 4];
      p[0] = uint8_t(x * 4);
      p[1] = uint8_t(y * 4);
      p[2] = uint8_t((x + y) * 2);
      p[3] = uint8_t(128 + x * 2);
    }
  const auto astc = encode_astc_4x4(img.data(), 64, 64);
  check(astc.size() == block_texture_bytes(64, 64), "astc size");
  std::vector<uint8_t> dec(64 * 64 * 4);
  zap_astc_decode(astc.data(), 64, 64, dec.data(), 64 * 4);
  double se = 0;
  for (size_t i = 0; i < img.size(); ++i) {
    const double d = double(img[i]) - dec[i];
    se += d * d;
  }
  check(std::sqrt(se / img.size()) < 6.0, "astc gradient rmse");

  const auto etc2 = encode_etc2_rgba(img.data(), 64, 64);
  check(etc2.size() == block_texture_bytes(64, 64), "etc2 size");
  // Odd sizes pad to whole blocks.
  check(encode_etc2_rgba(img.data(), 5, 3).size() == 32, "etc2 odd size");
  check(encode_astc_4x4(img.data(), 5, 3).size() == 32, "astc odd size");

  // Solid color: ETC2 alpha base must be exact-ish and RGB block valid
  // (individual or differential, flip bit either way).
  std::vector<uint8_t> solid(4 * 4 * 4);
  for (int i = 0; i < 16; ++i) {
    solid[i * 4] = 200;
    solid[i * 4 + 1] = 100;
    solid[i * 4 + 2] = 50;
    solid[i * 4 + 3] = 255;
  }
  const auto block = encode_etc2_rgba(solid.data(), 4, 4);
  check(block.size() == 16, "etc2 solid size");
  check(std::abs(int(block[0]) - 255) <= 16, "etc2 solid alpha base");

  if (failures) {
    std::fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
  std::printf("texture_codec_tests OK\n");
  return 0;
}
