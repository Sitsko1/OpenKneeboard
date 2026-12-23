find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

# SpirvBlobs_test compares the Rust layer's committed SPIR-V with a fresh
# compile, using the dxc flags from rust/crates/okb-xr-layer/src/vulkan/sprite_batch.rs.
set(SPIRV_BLOB_DIR "${CMAKE_CURRENT_BINARY_DIR}/spirv/$<CONFIG>")
set(SPRITE_BATCH_HLSL "${CMAKE_SOURCE_DIR}/src/shaders/SpriteBatch.hlsl")
add_custom_command(
  OUTPUT "${SPIRV_BLOB_DIR}/sprite_batch_vs.spv" "${SPIRV_BLOB_DIR}/sprite_batch_ps.spv"
  DEPENDS "${SPRITE_BATCH_HLSL}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${SPIRV_BLOB_DIR}"
  COMMAND ThirdParty::dxc -spirv -T vs_6_0 -E SpriteVertexShader -D VK=1
    -Fo "${SPIRV_BLOB_DIR}/sprite_batch_vs.spv" "${SPRITE_BATCH_HLSL}"
  COMMAND ThirdParty::dxc -spirv -T ps_6_0 -E SpritePixelShader -D VK=1
    -Fo "${SPIRV_BLOB_DIR}/sprite_batch_ps.spv" "${SPRITE_BATCH_HLSL}"
)
add_custom_target(
  OpenKneeboard-Tests-SpirvBlobs
  DEPENDS "${SPIRV_BLOB_DIR}/sprite_batch_vs.spv" "${SPIRV_BLOB_DIR}/sprite_batch_ps.spv"
)

add_executable(
  OpenKneeboard-Tests
  TraceProvider.cpp
  semver_test.cpp
  RayIntersectsRect_test.cpp
  VRKneeboard_test.cpp
  VRKneeboardParity_test.cpp
  SpriteAtlasParity_test.cpp
  SHM_test.cpp
  SHMLayout_test.cpp
  OpenXRLayerLoad_test.cpp
  OpenXRLayerHarness.cpp
  OpenXRLayerParity_test.cpp
  OpenXRLayerIsolation_test.cpp
  PluginApproval_test.cpp
  UnitsSettings_test.cpp
  PluginDcsEvents_test.cpp
  PluginInstallText_test.cpp
  PluginManifest_test.cpp
  PluginMission_test.cpp
  PluginRuntime_test.cpp
  PluginSchedule_test.cpp
  PluginSettings_test.cpp
  VRSettings_test.cpp
  ViewsSettings_test.cpp
  SettingsFile_test.cpp
  KneeboardApps_test.cpp
  KneeboardLayout_test.cpp
  KneeboardText_test.cpp
  KneeboardsUndo_test.cpp
  MouseEmulation_test.cpp
  OpenXRLayerRegistry_test.cpp
  SpirvBlobs_test.cpp
  TabBase_test.cpp
  TextSize_test.cpp
  # ponytail: compiled directly rather than linking OpenKneeboard-App-Common,
  # which drags in the Windows App SDK, CEF, and more.
  ../app/app-common/AppSettings.cpp
  ../app/app-common/KneeboardApps.cpp
  ../app/app-common/KneeboardLayout.cpp
  ../app/app-common/KneeboardText.cpp
  ../app/app-common/KneeboardsUndo.cpp
  ../app/app-common/MouseEmulation.cpp
  ../app/app-common/NewInstallation.cpp
  ../app/app-common/Plugin.cpp
  ../app/app-common/PluginApproval.cpp
  ../app/app-common/PluginBackendReply.cpp
  ../app/app-common/PluginDcsEvents.cpp
  ../app/app-common/PluginInstallText.cpp
  ../app/app-common/PluginMission.cpp
  ../app/app-common/PluginSchedule.cpp
  ../app/app-common/PluginSettings.cpp
  ../app/app-common/ProcessShutdownBlock.cpp
  ../app/app-common/SettingsFile.cpp
  ../app/app-common/PageSource/IPageSource.cpp
  ../app/app-common/Tab/TabBase.cpp
  ../app/app-common/UnitsSettings.cpp
  ../app/app-common/VRSettings.cpp
  ../app/app-common/ViewsSettings.cpp
)
target_include_directories(
  OpenKneeboard-Tests
  PRIVATE
  ../app/app-common/include
  ../app/app-common/PageSource/include
  ../app/app-common/Tab/include
  ../../rust/crates/okb-ffi/include
)
target_compile_definitions(
  OpenKneeboard-Tests
  PRIVATE
  "OKB_TEST_DATA_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/data\""
  "OKB_RUST_DIR=\"${CMAKE_SOURCE_DIR}/rust\""
  "OKB_TEST_CPP_LAYER_DLL=\"$<TARGET_FILE:OpenKneeboard-OpenXR>\""
  "OKB_SPIRV_GENERATED_DIR=\"${SPIRV_BLOB_DIR}\""
  "OKB_TEST_RUST_LAYER_DLL=\"$<GENEX_EVAL:$<TARGET_PROPERTY:OpenKneeboard-OpenXR-Rust,OUTPUT_FILE>>\""
)
add_dependencies(
  OpenKneeboard-Tests
  OpenKneeboard-OpenXR
  OpenKneeboard-OpenXR-Rust
  OpenKneeboard-Tests-SpirvBlobs
)
target_link_libraries(
  OpenKneeboard-Tests
  PRIVATE
  GTest::gtest
  GTest::gtest_main
  OpenKneeboard-Events
  OpenKneeboard-Geometry2D
  OpenKneeboard-RayIntersectsRect
  OpenKneeboard-SHM
  OpenKneeboard-SpriteAtlas
  OpenKneeboard-ThreadGuard
  OpenKneeboard-VRKneeboard
  OpenKneeboard-config
  OpenKneeboard-json
  OpenKneeboard-OpenXRLayerRegistry
  OpenKneeboard-semver
  OpenKneeboard-version
  okb_ffi
  ThirdParty::OpenXR
  ThirdParty::CppWinRT
  ThirdParty::JSON
  System::D3d11
  System::D3d12
  System::Dxgi
  ThirdParty::VulkanHeaders
)
# DISCOVERY_MODE PRE_TEST: discovery runs at ctest time, so a build never
# fails because the freshly linked test binary can't start.
# RESOURCE_LOCK: tests sharing the process-global ActiveConsumers SHM must not run in
# parallel under ctest -j.
gtest_discover_tests(
  OpenKneeboard-Tests
  DISCOVERY_MODE PRE_TEST
  PROPERTIES RESOURCE_LOCK ActiveConsumers
)

# PluginHostFFI_test and PluginBackend_test run the plugin host DLL (x64 only)
# on the `minimal` test guest, built as okb-plugin-host's
# tests/common/mod.rs::guest builds it.
if (BUILD_IS_64BIT)
  target_sources(
    OpenKneeboard-Tests
    PRIVATE
    PluginHostFFI_test.cpp
    PluginBackend_test.cpp
    ../app/app-common/PluginBackend.cpp
  )
  set(TEST_GUESTS_DIR "${CMAKE_CURRENT_BINARY_DIR}/test-guests")
  set(TEST_GUEST_MINIMAL "${TEST_GUESTS_DIR}/wasm32-wasip2/release/minimal.wasm")
  # ponytail: always runs; cargo makes the no-change case a fast no-op.
  add_custom_target(
    OpenKneeboard-Tests-Guests
    COMMAND
    "${CMAKE_COMMAND}" -E env
    --unset=RUSTFLAGS
    --unset=CARGO_ENCODED_RUSTFLAGS
    --unset=LLVM_PROFILE_FILE
    --unset=CARGO_BUILD_TARGET
    --unset=RUSTC_WRAPPER
    --unset=RUSTC_WORKSPACE_WRAPPER
    # The pinned toolchain's rustc, which has the wasm32-wasip2 target.
    "RUSTC=${Rust_COMPILER_CACHED}"
    "${Rust_CARGO_CACHED}" build --release --target wasm32-wasip2
    --manifest-path "${CMAKE_SOURCE_DIR}/rust/test-guests/Cargo.toml"
    --target-dir "${TEST_GUESTS_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/rust/test-guests"
    BYPRODUCTS "${TEST_GUEST_MINIMAL}"
    VERBATIM
  )
  add_dependencies(OpenKneeboard-Tests OpenKneeboard-Tests-Guests)
  target_compile_definitions(
    OpenKneeboard-Tests
    PRIVATE
    "OKB_TEST_GUEST_MINIMAL=\"${TEST_GUEST_MINIMAL}\""
  )
  target_link_libraries(OpenKneeboard-Tests PRIVATE OpenKneeboard-PluginHost)
  # The test binary imports the DLL, so it must sit next to it.
  add_custom_command(
    TARGET OpenKneeboard-Tests
    POST_BUILD
    COMMAND
    "${CMAKE_COMMAND}" -E copy_if_different
    "$<GENEX_EVAL:$<TARGET_PROPERTY:OpenKneeboard-PluginHost-Files,OUTPUT_FILE>>"
    "$<TARGET_FILE_DIR:OpenKneeboard-Tests>"
    VERBATIM
  )
endif ()
