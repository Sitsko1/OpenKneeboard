//! Decides how the layer extends the game's `VkInstanceCreateInfo` and
//! `VkDeviceCreateInfo` (C++ `ExtendedCreateInfo`, applied as
//! `CombinedCreateInfo<SpriteBatch::…CreateInfo, SHM::Vulkan::…CreateInfo>`).
//! Pointer work stays in `lib.rs`; this module only decides.
#![forbid(unsafe_code)]

use std::ffi::{CStr, CString};

use ash::vk;

/// C++ `SpriteBatch::REQUIRED_INSTANCE_EXTENSIONS`.
pub(crate) const SPRITE_BATCH_INSTANCE_EXTENSIONS: &[&CStr] = &[
    vk::KHR_DEVICE_GROUP_CREATION_NAME,
    vk::KHR_GET_PHYSICAL_DEVICE_PROPERTIES2_NAME,
];

/// C++ `SpriteBatch::REQUIRED_DEVICE_EXTENSIONS`.
pub(crate) const SPRITE_BATCH_DEVICE_EXTENSIONS: &[&CStr] = &[
    vk::EXT_DESCRIPTOR_INDEXING_NAME,
    vk::KHR_BUFFER_DEVICE_ADDRESS_NAME,
    vk::KHR_CREATE_RENDERPASS2_NAME,
    vk::KHR_DEPTH_STENCIL_RESOLVE_NAME,
    vk::KHR_DEVICE_GROUP_NAME,
    vk::KHR_DYNAMIC_RENDERING_NAME,
    vk::KHR_MAINTENANCE2_NAME,
    vk::KHR_MAINTENANCE3_NAME,
    vk::KHR_MULTIVIEW_NAME,
    vk::KHR_SYNCHRONIZATION2_NAME,
];

/// C++ `SHM::Vulkan::Reader::REQUIRED_INSTANCE_EXTENSIONS`.
pub(crate) const SHM_INSTANCE_EXTENSIONS: &[&CStr] = &[
    vk::KHR_EXTERNAL_MEMORY_CAPABILITIES_NAME,
    vk::KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_NAME,
    vk::KHR_GET_PHYSICAL_DEVICE_PROPERTIES2_NAME,
];

/// C++ `SHM::Vulkan::Reader::REQUIRED_DEVICE_EXTENSIONS`.
pub(crate) const SHM_DEVICE_EXTENSIONS: &[&CStr] = &[
    vk::KHR_BIND_MEMORY2_NAME,
    vk::KHR_DEDICATED_ALLOCATION_NAME,
    vk::KHR_EXTERNAL_MEMORY_NAME,
    vk::KHR_EXTERNAL_MEMORY_WIN32_NAME,
    vk::KHR_EXTERNAL_SEMAPHORE_NAME,
    vk::KHR_EXTERNAL_SEMAPHORE_WIN32_NAME,
    vk::KHR_GET_MEMORY_REQUIREMENTS2_NAME,
    vk::KHR_TIMELINE_SEMAPHORE_NAME,
];

/// C++ `ExtendedCreateInfo` applied as `CombinedCreateInfo<SpriteBatch, SHM>`:
/// the game's names in order, then each required name not already present,
/// sprite batch first. Owns the strings.
pub(crate) fn merged_extensions(game: &[&CStr], required: &[&[&CStr]]) -> Vec<CString> {
    let mut out: Vec<CString> = game.iter().map(|&s| s.to_owned()).collect();
    for &ext in required.iter().copied().flatten() {
        if !out.iter().any(|s| s.as_c_str() == ext) {
            out.push(ext.to_owned());
        }
    }
    out
}

/// What the device-chain pass must do for one feature (decided from sTypes;
/// no pointers).
#[derive(PartialEq, Debug)]
pub(crate) enum FeaturePatch {
    /// Set the feature in the game's own structs at these chain indices
    /// (C++ mutates every match in place through `const_cast`).
    SetInPlace { indices: Vec<usize> },
    /// No struct in the chain carries the feature: prepend our own struct.
    Prepend,
}

fn patch(chain: &[vk::StructureType], carriers: &[vk::StructureType]) -> FeaturePatch {
    let indices: Vec<usize> = chain
        .iter()
        .enumerate()
        .filter(|(_, ty)| carriers.contains(ty))
        .map(|(i, _)| i)
        .collect();
    if indices.is_empty() {
        FeaturePatch::Prepend
    } else {
        FeaturePatch::SetInPlace { indices }
    }
}

/// `SHM::Vulkan::DeviceCreateInfo`: `timelineSemaphore`, carried by
/// `VkPhysicalDeviceVulkan12Features` or
/// `VkPhysicalDeviceTimelineSemaphoreFeatures`.
pub(crate) fn timeline_semaphore_patch(chain: &[vk::StructureType]) -> FeaturePatch {
    patch(
        chain,
        &[
            vk::StructureType::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
            vk::StructureType::PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
        ],
    )
}

/// `SpriteBatch::DeviceCreateInfo`: descriptor indexing. Quirk kept from C++:
/// only `VkPhysicalDeviceVulkan12Features` counts, so a game's own
/// `VkPhysicalDeviceDescriptorIndexingFeatures` still gets ours prepended.
pub(crate) fn descriptor_indexing_patch(chain: &[vk::StructureType]) -> FeaturePatch {
    patch(
        chain,
        &[vk::StructureType::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES],
    )
}

/// `SpriteBatch::DeviceCreateInfo`: `dynamicRendering`, carried by
/// `VkPhysicalDeviceVulkan13Features` or
/// `VkPhysicalDeviceDynamicRenderingFeatures`.
pub(crate) fn dynamic_rendering_patch(chain: &[vk::StructureType]) -> FeaturePatch {
    patch(
        chain,
        &[
            vk::StructureType::PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
            vk::StructureType::PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
        ],
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use vk::StructureType as S;

    fn names(v: &[CString]) -> Vec<&str> {
        v.iter().map(|s| s.to_str().unwrap()).collect()
    }

    fn strs(v: &[&'static CStr]) -> Vec<&'static str> {
        v.iter().map(|s| s.to_str().unwrap()).collect()
    }

    #[test]
    fn extensions_keep_game_order_then_append_missing() {
        let merged = merged_extensions(&[c"Z", c"A"], &[&[c"B", c"C"], &[c"D"]]);
        assert_eq!(names(&merged), ["Z", "A", "B", "C", "D"]);
    }

    #[test]
    fn extensions_are_not_duplicated() {
        let merged = merged_extensions(&[c"A", c"B"], &[&[c"B", c"C"], &[c"C", c"A", c"D"]]);
        assert_eq!(names(&merged), ["A", "B", "C", "D"]);
    }

    #[test]
    fn timeline_feature_set_in_place_in_vulkan12_features() {
        let chain = [
            S::PHYSICAL_DEVICE_FEATURES_2,
            S::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        ];
        assert_eq!(
            timeline_semaphore_patch(&chain),
            FeaturePatch::SetInPlace { indices: vec![1] }
        );
    }

    #[test]
    fn timeline_feature_set_in_place_in_timeline_features() {
        let chain = [S::PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES];
        assert_eq!(
            timeline_semaphore_patch(&chain),
            FeaturePatch::SetInPlace { indices: vec![0] }
        );
    }

    #[test]
    fn timeline_feature_set_in_every_carrier() {
        let chain = [
            S::PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
            S::PHYSICAL_DEVICE_FEATURES_2,
            S::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        ];
        assert_eq!(
            timeline_semaphore_patch(&chain),
            FeaturePatch::SetInPlace {
                indices: vec![0, 2]
            }
        );
    }

    #[test]
    fn timeline_feature_prepended_when_absent() {
        assert_eq!(timeline_semaphore_patch(&[]), FeaturePatch::Prepend);
        let chain = [
            S::PHYSICAL_DEVICE_FEATURES_2,
            S::PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        ];
        assert_eq!(timeline_semaphore_patch(&chain), FeaturePatch::Prepend);
    }

    #[test]
    fn descriptor_indexing_set_in_place_in_vulkan12_features() {
        let chain = [S::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES];
        assert_eq!(
            descriptor_indexing_patch(&chain),
            FeaturePatch::SetInPlace { indices: vec![0] }
        );
    }

    #[test]
    fn descriptor_indexing_prepended_even_with_own_descriptor_indexing_features() {
        assert_eq!(descriptor_indexing_patch(&[]), FeaturePatch::Prepend);
        let chain = [S::PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES];
        assert_eq!(descriptor_indexing_patch(&chain), FeaturePatch::Prepend);
    }

    #[test]
    fn dynamic_rendering_set_in_place_in_vulkan13_features() {
        let chain = [
            S::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
            S::PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        ];
        assert_eq!(
            dynamic_rendering_patch(&chain),
            FeaturePatch::SetInPlace { indices: vec![1] }
        );
    }

    #[test]
    fn dynamic_rendering_set_in_place_in_dynamic_rendering_features() {
        let chain = [S::PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES];
        assert_eq!(
            dynamic_rendering_patch(&chain),
            FeaturePatch::SetInPlace { indices: vec![0] }
        );
    }

    #[test]
    fn dynamic_rendering_prepended_when_absent() {
        assert_eq!(dynamic_rendering_patch(&[]), FeaturePatch::Prepend);
        let chain = [S::PHYSICAL_DEVICE_VULKAN_1_2_FEATURES];
        assert_eq!(dynamic_rendering_patch(&chain), FeaturePatch::Prepend);
    }

    #[test]
    fn required_lists_match_cpp() {
        assert_eq!(
            strs(SPRITE_BATCH_INSTANCE_EXTENSIONS),
            [
                "VK_KHR_device_group_creation",
                "VK_KHR_get_physical_device_properties2",
            ]
        );
        assert_eq!(
            strs(SPRITE_BATCH_DEVICE_EXTENSIONS),
            [
                "VK_EXT_descriptor_indexing",
                "VK_KHR_buffer_device_address",
                "VK_KHR_create_renderpass2",
                "VK_KHR_depth_stencil_resolve",
                "VK_KHR_device_group",
                "VK_KHR_dynamic_rendering",
                "VK_KHR_maintenance2",
                "VK_KHR_maintenance3",
                "VK_KHR_multiview",
                "VK_KHR_synchronization2",
            ]
        );
        assert_eq!(
            strs(SHM_INSTANCE_EXTENSIONS),
            [
                "VK_KHR_external_memory_capabilities",
                "VK_KHR_external_semaphore_capabilities",
                "VK_KHR_get_physical_device_properties2",
            ]
        );
        assert_eq!(
            strs(SHM_DEVICE_EXTENSIONS),
            [
                "VK_KHR_bind_memory2",
                "VK_KHR_dedicated_allocation",
                "VK_KHR_external_memory",
                "VK_KHR_external_memory_win32",
                "VK_KHR_external_semaphore",
                "VK_KHR_external_semaphore_win32",
                "VK_KHR_get_memory_requirements2",
                "VK_KHR_timeline_semaphore",
            ]
        );
    }
}
