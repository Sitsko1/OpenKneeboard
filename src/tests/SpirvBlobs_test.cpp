// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.

// The Rust OpenXR layer embeds committed SPIR-V; check it still matches
// `src/shaders/SpriteBatch.hlsl`, which CMake recompiles into
// `OKB_SPIRV_GENERATED_DIR` with the same dxc flags.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::vector<char> ReadAll(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  EXPECT_TRUE(f) << "can't open " << path;
  return {std::istreambuf_iterator<char>(f), {}};
}

void ExpectSame(const std::string& name) {
  const auto committed = ReadAll(
    std::filesystem::path(OKB_RUST_DIR) / "crates/okb-xr-layer/shaders" / name);
  const auto generated
    = ReadAll(std::filesystem::path(OKB_SPIRV_GENERATED_DIR) / name);
  ASSERT_FALSE(generated.empty()) << name;
  EXPECT_TRUE(committed == generated)
    << name
    << " is stale: regenerate it with dxc (see "
       "rust/crates/okb-xr-layer/src/vulkan/sprite_batch.rs)";
}

}// namespace

TEST(SpirvBlobs, MatchSource) {
  ExpectSame("sprite_batch_vs.spv");
  ExpectSame("sprite_batch_ps.spv");
}
