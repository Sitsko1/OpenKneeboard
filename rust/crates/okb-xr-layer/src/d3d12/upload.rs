//! A fenced upload heap for per-frame constants and vertices.
#![allow(unsafe_code)]

use windows::Win32::Foundation::{HANDLE, WAIT_OBJECT_0};
use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::DXGI_SAMPLE_DESC;
use windows::Win32::System::Threading::{CreateEventW, INFINITE, WaitForSingleObject};
use windows::core::{Owned, PCWSTR};

/// Replaces DirectXTK12 `GraphicsMemory`: a persistently mapped upload heap,
/// SLOTS x SLOT_BYTES, one fence value per slot.
// ponytail: fixed 3 x 64 KiB ring; a batch is <= 16 sprites (~5 KiB). Grow slots if batches grow.
pub(crate) struct UploadRing {
    // Keeps `mapped` valid.
    _buffer: ID3D12Resource,
    mapped: *mut u8,
    gpu_base: u64,
    fence: ID3D12Fence,
    event: Owned<HANDLE>,
    /// The fence value each slot's last commit signals; 0 means never used.
    fence_values: [u64; Self::SLOTS],
    last_value: u64,
    slot: usize,
    offset: u64,
}

impl UploadRing {
    pub(crate) const SLOTS: usize = 3;
    pub(crate) const SLOT_BYTES: u64 = 64 * 1024;

    /// # Panics
    /// On HRESULT failure.
    pub(crate) fn new(device: &ID3D12Device) -> Self {
        let desc = D3D12_RESOURCE_DESC {
            Dimension: D3D12_RESOURCE_DIMENSION_BUFFER,
            Width: Self::SLOTS as u64 * Self::SLOT_BYTES,
            Height: 1,
            DepthOrArraySize: 1,
            MipLevels: 1,
            SampleDesc: DXGI_SAMPLE_DESC {
                Count: 1,
                Quality: 0,
            },
            Layout: D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
            ..Default::default()
        };
        let mut buffer: Option<ID3D12Resource> = None;
        let mut mapped = std::ptr::null_mut();
        // SAFETY: valid descriptors and out-pointers; upload heaps may stay
        // mapped for the resource's lifetime, and the CPU never reads them
        // (empty read range).
        unsafe {
            device
                .CreateCommittedResource(
                    &D3D12_HEAP_PROPERTIES {
                        Type: D3D12_HEAP_TYPE_UPLOAD,
                        ..Default::default()
                    },
                    D3D12_HEAP_FLAG_NONE,
                    &desc,
                    D3D12_RESOURCE_STATE_GENERIC_READ,
                    None,
                    &mut buffer,
                )
                .expect("CreateCommittedResource(upload ring)");
            let buffer = buffer.expect("upload ring buffer");
            buffer
                .Map(0, Some(&D3D12_RANGE::default()), Some(&mut mapped))
                .expect("Map(upload ring)");
            Self {
                gpu_base: buffer.GetGPUVirtualAddress(),
                _buffer: buffer,
                mapped: mapped.cast(),
                fence: device
                    .CreateFence(0, D3D12_FENCE_FLAG_NONE)
                    .expect("CreateFence(upload ring)"),
                event: Owned::new(
                    CreateEventW(None, false, false, PCWSTR::null()).expect("CreateEventW"),
                ),
                fence_values: [0; Self::SLOTS],
                last_value: 0,
                slot: 0,
                offset: 0,
            }
        }
    }

    /// Copies `bytes` into the current slot at `align`; returns its GPU virtual address.
    /// Panics if the slot is full.
    pub(crate) fn allocate(&mut self, bytes: &[u8], align: u64) -> u64 {
        let offset = self.offset.next_multiple_of(align);
        let end = offset + bytes.len() as u64;
        assert!(
            end <= Self::SLOT_BYTES,
            "upload ring slot full: {end} > {} bytes",
            Self::SLOT_BYTES
        );
        let at = self.slot as u64 * Self::SLOT_BYTES + offset;
        // SAFETY: `at + bytes.len()` is within the mapped buffer (checked
        // above), and `commit` waited for the GPU to finish with this slot.
        unsafe {
            std::ptr::copy_nonoverlapping(
                bytes.as_ptr(),
                self.mapped.add(at as usize),
                bytes.len(),
            );
        }
        self.offset = end;
        self.gpu_base + at
    }

    /// C++ `GraphicsMemory::Commit`: signals the slot's fence on `queue`, then moves to the
    /// next slot, first waiting (CPU, event) until that slot's last fence value completes.
    ///
    /// # Panics
    /// On HRESULT or wait failure.
    pub(crate) fn commit(&mut self, queue: &ID3D12CommandQueue) {
        self.last_value += 1;
        self.fence_values[self.slot] = self.last_value;
        // SAFETY: live queue and fence.
        unsafe { queue.Signal(&self.fence, self.last_value) }.expect("Signal(upload ring)");

        self.slot = (self.slot + 1) % Self::SLOTS;
        self.offset = 0;
        let pending = self.fence_values[self.slot];
        // SAFETY: live fence; `event` is a valid auto-reset event owned by `self`.
        unsafe {
            if self.fence.GetCompletedValue() < pending {
                self.fence
                    .SetEventOnCompletion(pending, *self.event)
                    .expect("SetEventOnCompletion(upload ring)");
                assert_eq!(
                    WaitForSingleObject(*self.event, INFINITE),
                    WAIT_OBJECT_0,
                    "waiting for upload ring slot"
                );
            }
        }
    }
}
