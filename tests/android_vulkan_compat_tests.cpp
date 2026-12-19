#include <cstdint>
#include <cstdio>
#include <vector>

#include "android_vulkan_compat.h"

namespace {
int failures = 0;
#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                          \
    }                                                                      \
  } while (0)
}  // namespace

int main() {
  using namespace carview::android_vk_compat;

  CHECK(evaluate(VK_API_VERSION_1_1, false, false).legacy);
  CHECK(evaluate(VK_API_VERSION_1_2, true, false).legacy);
  CHECK(!evaluate(VK_API_VERSION_1_2, true, true).legacy);
  CHECK(!evaluate(VK_API_VERSION_1_3, true, true).legacy);
  CHECK(!evaluate(VK_API_VERSION_1_0, false, false).legacy);

  CHECK(legacy_stage_flags(VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT) ==
        VK_PIPELINE_STAGE_TRANSFER_BIT);
  CHECK(legacy_stage_flags(VK_PIPELINE_STAGE_2_COPY_BIT |
                           VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) ==
        (VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT));
  CHECK(legacy_access_flags(VK_ACCESS_2_SHADER_SAMPLED_READ_BIT) ==
        VK_ACCESS_SHADER_READ_BIT);
  CHECK(legacy_access_flags(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT) ==
        VK_ACCESS_SHADER_WRITE_BIT);

  // Minimal SPIR-V-shaped stream: header + OpTerminateInvocation +
  // OpCopyLogical.  Downgrade must rewrite version and both opcodes.
  const uint32_t code[] = {0x07230203u, 0x00010600u, 0u, 1u, 0u,
                           (1u << 16) | 4416u, (3u << 16) | 400u, 1u, 2u};
  std::vector<uint32_t> out;
  CHECK(downgrade_spirv_for_vulkan11(code, sizeof(code), out));
  CHECK(out.size() == 9);
  CHECK(out[1] == 0x00010300u);
  CHECK((out[5] & 0xffffu) == 252u);
  CHECK((out[6] & 0xffffu) == 83u);

  const uint32_t bad[] = {0x07230203u, 0x00010600u, 0u, 1u, 0u, (4u << 16) | 4416u};
  CHECK(!downgrade_spirv_for_vulkan11(bad, sizeof(bad), out));
  CHECK(!downgrade_spirv_for_vulkan11(code, sizeof(code) - 1, out));

  if (failures) std::printf("%d failures\n", failures);
  return failures ? 1 : 0;
}
