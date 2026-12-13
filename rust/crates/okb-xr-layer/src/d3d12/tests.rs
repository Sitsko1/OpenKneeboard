//! D3D12 boundary tests on a WARP device.
#![allow(unsafe_code)]

use std::mem::{ManuallyDrop, offset_of};
use std::time::Duration;

use okb_shm::wire::{Config, Origin, PixelPoint, PixelRect, PixelSize};
use windows::Win32::Foundation::{HANDLE, WAIT_OBJECT_0};
use windows::Win32::Graphics::Direct3D::D3D_FEATURE_LEVEL_11_0;
use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SAMPLE_DESC};
use windows::Win32::Graphics::Dxgi::{
    CreateDXGIFactory2, DXGI_CREATE_FACTORY_FLAGS, IDXGIAdapter, IDXGIFactory4,
};

use windows::Win32::System::Threading::{CreateEventW, WaitForSingleObject};
use windows::core::{Owned, PCWSTR};

use super::sprite_batch::SpriteBatch;
use super::upload::UploadRing;
use super::{MappedFrame, Renderer, ShmClient, SwapchainImage, SwapchainResources};
use crate::compose::LayerSprite;
use crate::d3d11::tests::{frame as shared_frame, shared, signal, warp as warp11};
use crate::sprite_batch_layout::BatchData;

/// Four bytes per texel, in the texture's (BGRA) memory order.
type Texel = [u8; 4];

const ROW_PITCH: u32 = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
const TARGET: PixelSize = PixelSize {
    width: 8,
    height: 8,
};

pub(crate) fn warp12() -> (ID3D12Device, ID3D12CommandQueue) {
    // SAFETY: plain COM calls; the out-pointer is a valid local.
    unsafe {
        let factory: IDXGIFactory4 =
            CreateDXGIFactory2(DXGI_CREATE_FACTORY_FLAGS(0)).expect("DXGI factory");
        let adapter: IDXGIAdapter = factory.EnumWarpAdapter().expect("WARP adapter");
        let mut device: Option<ID3D12Device> = None;
        D3D12CreateDevice(&adapter, D3D_FEATURE_LEVEL_11_0, &mut device).expect("WARP device");
        let device = device.unwrap();
        let queue = device
            .CreateCommandQueue(&D3D12_COMMAND_QUEUE_DESC {
                Type: D3D12_COMMAND_LIST_TYPE_DIRECT,
                ..Default::default()
            })
            .expect("command queue");
        (device, queue)
    }
}

/// A command list and the resources it must keep alive until it has run.
struct Recording {
    _allocator: ID3D12CommandAllocator,
    list: ID3D12GraphicsCommandList,
    keep: Vec<ID3D12Resource>,
}

fn recording(device: &ID3D12Device) -> Recording {
    // SAFETY: plain COM calls on a live device.
    unsafe {
        let allocator: ID3D12CommandAllocator = device
            .CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT)
            .expect("command allocator");
        let list = device
            .CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, &allocator, None)
            .expect("command list");
        Recording {
            _allocator: allocator,
            list,
            keep: Vec::new(),
        }
    }
}

fn submit(queue: &ID3D12CommandQueue, rec: &Recording) {
    // SAFETY: the list is open and records only live resources.
    unsafe {
        rec.list.Close().expect("Close");
        queue.ExecuteCommandLists(&[Some(rec.list.clone().into())]);
    }
}

fn wait_idle(device: &ID3D12Device, queue: &ID3D12CommandQueue) {
    // SAFETY: a null event makes `SetEventOnCompletion` block until the value is reached.
    unsafe {
        let fence: ID3D12Fence = device.CreateFence(0, D3D12_FENCE_FLAG_NONE).expect("fence");
        queue.Signal(&fence, 1).expect("Signal");
        fence
            .SetEventOnCompletion(1, HANDLE::default())
            .expect("SetEventOnCompletion");
    }
}

fn buffer(device: &ID3D12Device, heap: D3D12_HEAP_TYPE, bytes: u64) -> ID3D12Resource {
    let desc = D3D12_RESOURCE_DESC {
        Dimension: D3D12_RESOURCE_DIMENSION_BUFFER,
        Width: bytes,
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
    let state = if heap == D3D12_HEAP_TYPE_READBACK {
        D3D12_RESOURCE_STATE_COPY_DEST
    } else {
        D3D12_RESOURCE_STATE_GENERIC_READ
    };
    let mut out = None;
    // SAFETY: valid descriptors and out-pointer.
    unsafe {
        device.CreateCommittedResource(
            &D3D12_HEAP_PROPERTIES {
                Type: heap,
                ..Default::default()
            },
            D3D12_HEAP_FLAG_NONE,
            &desc,
            state,
            None,
            &mut out,
        )
    }
    .expect("buffer");
    out.unwrap()
}

fn texture(
    device: &ID3D12Device,
    size: u32,
    flags: D3D12_RESOURCE_FLAGS,
    state: D3D12_RESOURCE_STATES,
) -> ID3D12Resource {
    let desc = D3D12_RESOURCE_DESC {
        Dimension: D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        Width: size.into(),
        Height: size,
        DepthOrArraySize: 1,
        MipLevels: 1,
        Format: DXGI_FORMAT_B8G8R8A8_UNORM,
        SampleDesc: DXGI_SAMPLE_DESC {
            Count: 1,
            Quality: 0,
        },
        Flags: flags,
        ..Default::default()
    };
    let mut out = None;
    // SAFETY: valid descriptors and out-pointer.
    unsafe {
        device.CreateCommittedResource(
            &D3D12_HEAP_PROPERTIES {
                Type: D3D12_HEAP_TYPE_DEFAULT,
                ..Default::default()
            },
            D3D12_HEAP_FLAG_NONE,
            &desc,
            state,
            None,
            &mut out,
        )
    }
    .expect("texture");
    out.unwrap()
}

fn footprint(resource: &ID3D12Resource, size: u32) -> D3D12_TEXTURE_COPY_LOCATION {
    D3D12_TEXTURE_COPY_LOCATION {
        pResource: ManuallyDrop::new(Some(resource.clone())),
        Type: D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 {
            PlacedFootprint: D3D12_PLACED_SUBRESOURCE_FOOTPRINT {
                Offset: 0,
                Footprint: D3D12_SUBRESOURCE_FOOTPRINT {
                    Format: DXGI_FORMAT_B8G8R8A8_UNORM,
                    Width: size,
                    Height: size,
                    Depth: 1,
                    RowPitch: ROW_PITCH,
                },
            },
        },
    }
}

fn subresource(resource: &ID3D12Resource) -> D3D12_TEXTURE_COPY_LOCATION {
    D3D12_TEXTURE_COPY_LOCATION {
        pResource: ManuallyDrop::new(Some(resource.clone())),
        Type: D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 {
            SubresourceIndex: 0,
        },
    }
}

/// Records `src` -> `dst` and releases both locations' references.
fn copy(
    list: &ID3D12GraphicsCommandList,
    dst: D3D12_TEXTURE_COPY_LOCATION,
    src: D3D12_TEXTURE_COPY_LOCATION,
) {
    let (mut dst, mut src) = (dst, src);
    // SAFETY: both locations describe live resources in copy states; each
    // `ManuallyDrop` reference is dropped exactly once, after the call.
    unsafe {
        list.CopyTextureRegion(&dst, 0, 0, 0, &src, None);
        ManuallyDrop::drop(&mut dst.pResource);
        ManuallyDrop::drop(&mut src.pResource);
    }
}

fn transition(
    list: &ID3D12GraphicsCommandList,
    resource: &ID3D12Resource,
    before: D3D12_RESOURCE_STATES,
    after: D3D12_RESOURCE_STATES,
) {
    let mut barrier = D3D12_RESOURCE_BARRIER {
        Type: D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        Flags: D3D12_RESOURCE_BARRIER_FLAG_NONE,
        Anonymous: D3D12_RESOURCE_BARRIER_0 {
            Transition: ManuallyDrop::new(D3D12_RESOURCE_TRANSITION_BARRIER {
                pResource: ManuallyDrop::new(Some(resource.clone())),
                Subresource: D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                StateBefore: before,
                StateAfter: after,
            }),
        },
    };
    // SAFETY: a live resource in state `before`; the barrier's reference is
    // dropped exactly once, after the call.
    unsafe {
        list.ResourceBarrier(std::slice::from_ref(&barrier));
        ManuallyDrop::drop(&mut (*barrier.Anonymous.Transition).pResource);
        ManuallyDrop::drop(&mut barrier.Anonymous.Transition);
    }
}

/// A 4×4 source texture in `PIXEL_SHADER_RESOURCE` state, uploaded by `rec`.
fn source(device: &ID3D12Device, rec: &mut Recording, texels: &[Texel; 16]) -> ID3D12Resource {
    let upload = buffer(device, D3D12_HEAP_TYPE_UPLOAD, (ROW_PITCH * 4).into());
    let mut data = std::ptr::null_mut();
    // SAFETY: the mapping holds 4 rows of `ROW_PITCH` bytes; each row write is 16 bytes.
    unsafe {
        upload.Map(0, None, Some(&mut data)).expect("Map");
        for (y, row) in texels.chunks(4).enumerate() {
            std::ptr::copy_nonoverlapping(
                row.as_ptr().cast::<u8>(),
                data.cast::<u8>().add(y * ROW_PITCH as usize),
                16,
            );
        }
        upload.Unmap(0, None);
    }
    let tex = texture(
        device,
        4,
        D3D12_RESOURCE_FLAG_NONE,
        D3D12_RESOURCE_STATE_COPY_DEST,
    );
    copy(&rec.list, subresource(&tex), footprint(&upload, 4));
    transition(
        &rec.list,
        &tex,
        D3D12_RESOURCE_STATE_COPY_DEST,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
    );
    rec.keep.push(upload);
    tex
}

/// An 8×8 render target in `RENDER_TARGET` state, and its RTV.
struct Target {
    texture: ID3D12Resource,
    _heap: ID3D12DescriptorHeap,
    rtv: D3D12_CPU_DESCRIPTOR_HANDLE,
}

fn target(device: &ID3D12Device) -> Target {
    let texture = texture(
        device,
        TARGET.width,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
        D3D12_RESOURCE_STATE_RENDER_TARGET,
    );
    // SAFETY: valid descriptor; the RTV is written into the heap's first slot.
    unsafe {
        let heap: ID3D12DescriptorHeap = device
            .CreateDescriptorHeap(&D3D12_DESCRIPTOR_HEAP_DESC {
                Type: D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                NumDescriptors: 1,
                ..Default::default()
            })
            .expect("RTV heap");
        let rtv = heap.GetCPUDescriptorHandleForHeapStart();
        device.CreateRenderTargetView(&texture, None, rtv);
        Target {
            texture,
            _heap: heap,
            rtv,
        }
    }
}

/// Records a copy of an 8×8 `target` texture into a new `READBACK` buffer, which `rec` keeps.
fn copy_to_readback(
    device: &ID3D12Device,
    rec: &mut Recording,
    target: &ID3D12Resource,
) -> ID3D12Resource {
    let readback = buffer(
        device,
        D3D12_HEAP_TYPE_READBACK,
        (ROW_PITCH * TARGET.height).into(),
    );
    transition(
        &rec.list,
        target,
        D3D12_RESOURCE_STATE_RENDER_TARGET,
        D3D12_RESOURCE_STATE_COPY_SOURCE,
    );
    copy(
        &rec.list,
        footprint(&readback, TARGET.width),
        subresource(target),
    );
    rec.keep.push(readback.clone());
    readback
}

/// The texels of a completed readback, without the row padding.
fn read(readback: &ID3D12Resource) -> Vec<Texel> {
    let mut data = std::ptr::null_mut();
    let mut out = Vec::new();
    // SAFETY: the GPU has finished; the mapping holds `TARGET.height` rows of
    // `ROW_PITCH` bytes, each starting with `TARGET.width` texels.
    unsafe {
        readback.Map(0, None, Some(&mut data)).expect("Map");
        for y in 0..TARGET.height as usize {
            out.extend_from_slice(std::slice::from_raw_parts(
                data.cast::<u8>()
                    .add(y * ROW_PITCH as usize)
                    .cast::<Texel>(),
                TARGET.width as usize,
            ));
        }
        readback.Unmap(0, None);
    }
    out
}

fn rect(x: u32, y: u32, width: u32, height: u32) -> PixelRect {
    PixelRect {
        offset: PixelPoint { x, y },
        size: PixelSize { width, height },
        origin: Origin::TOP_LEFT,
    }
}

const SOURCE_SIZE: PixelSize = PixelSize {
    width: 4,
    height: 4,
};

/// Renders `(source_rect, dest_rect, tint)` sprites from a 4×4 `texels`
/// source into a cleared 8×8 target; returns its texels.
fn render(texels: &[Texel; 16], sprites: &[(PixelRect, PixelRect, [f32; 4])]) -> Vec<Texel> {
    let (device, queue) = warp12();
    let mut rec = recording(&device);
    let src = source(&device, &mut rec, texels);
    let dest = target(&device);
    // Pre-fill, so the test proves the batch clears.
    // SAFETY: valid RTV in `RENDER_TARGET` state.
    unsafe { rec.list.ClearRenderTargetView(dest.rtv, &[1.0; 4], None) };

    let mut ring = UploadRing::new(&device);
    let mut batch = SpriteBatch::new(&device, DXGI_FORMAT_B8G8R8A8_UNORM);
    batch.begin(&rec.list, dest.rtv, TARGET);
    batch.clear([0.0; 4]);
    for (source_rect, dest_rect, tint) in sprites {
        batch.draw(&src, SOURCE_SIZE, source_rect, dest_rect, *tint);
    }
    batch.end(&mut ring);

    let readback = copy_to_readback(&device, &mut rec, &dest.texture);
    submit(&queue, &rec);
    ring.commit(&queue);
    wait_idle(&device, &queue);
    read(&readback)
}

fn assert_near(actual: Texel, expected: Texel, at: (usize, usize)) {
    assert!(
        actual
            .iter()
            .zip(expected)
            .all(|(&a, e)| a.abs_diff(e) <= 1),
        "at {at:?}: {actual:?} != {expected:?} (±1)"
    );
}

#[test]
fn sprite_copies_source_rect_to_dest_rect() {
    let source: [Texel; 16] =
        std::array::from_fn(|i| [i as u8 * 16, 255 - i as u8 * 8, 7 * i as u8, 255]);
    let out = render(&source, &[(rect(0, 0, 4, 4), rect(2, 2, 4, 4), [1.0; 4])]);
    for y in 0..8 {
        for x in 0..8 {
            let expected = if (2..6).contains(&x) && (2..6).contains(&y) {
                source[(y - 2) * 4 + (x - 2)]
            } else {
                [0; 4]
            };
            assert_eq!(out[y * 8 + x], expected, "at ({x}, {y})");
        }
    }
}

#[test]
fn opacity_and_tint_scale_premultiplied_color() {
    let out = render(
        &[[200, 100, 50, 255]; 16],
        &[(rect(0, 0, 4, 4), rect(0, 0, 4, 4), [0.5; 4])],
    );
    for y in 0..4 {
        for x in 0..4 {
            assert_near(out[y * 8 + x], [100, 50, 25, 128], (x, y));
        }
    }
}

#[test]
fn blend_is_premultiplied_over() {
    const RED: Texel = [255, 0, 0, 255];
    const HALF_GREEN: Texel = [0, 128, 0, 128];
    // Left half opaque red, right half premultiplied half-alpha green.
    let source: [Texel; 16] = std::array::from_fn(|i| if i % 4 < 2 { RED } else { HALF_GREEN });
    let out = render(
        &source,
        &[
            (rect(0, 0, 2, 4), rect(0, 0, 2, 4), [1.0; 4]),
            (rect(2, 0, 2, 4), rect(1, 0, 2, 4), [1.0; 4]),
        ],
    );
    for y in 0..4 {
        assert_near(out[y * 8], RED, (0, y));
        // green + (1 - 128/255) * red
        assert_near(out[y * 8 + 1], [127, 128, 0, 255], (1, y));
        assert_near(out[y * 8 + 2], HALF_GREEN, (2, y));
        assert_eq!(out[y * 8 + 3], [0; 4]);
    }
}

#[test]
fn batch_data_layout_matches_cpp() {
    assert_eq!(offset_of!(BatchData, source_clamp), 0);
    assert_eq!(offset_of!(BatchData, source_dimensions), 256);
    assert_eq!(offset_of!(BatchData, target_dimensions), 384);
    assert_eq!(size_of::<BatchData>(), 392);
}

#[test]
fn upload_ring_survives_more_frames_than_slots() {
    let (device, queue) = warp12();
    let mut setup = recording(&device);
    let src = source(&device, &mut setup, &[[255; 4]; 16]);
    submit(&queue, &setup);

    let mut ring = UploadRing::new(&device);
    let mut batch = SpriteBatch::new(&device, DXGI_FORMAT_B8G8R8A8_UNORM);
    let tint = |frame: usize| (frame + 1) as f32 / 8.0;
    // Hold the queue until `gate` is signaled, so every frame is queued before
    // the GPU runs any of them; only `commit`'s slot wait stops the CPU from
    // overwriting a slot the GPU hasn't read yet.
    let gate = fence(&device);
    // SAFETY: live queue and fence.
    unsafe { queue.Wait(&gate, 1) }.expect("Wait(gate)");
    // Each frame keeps its target and recording alive until the GPU is idle.
    let frames: Vec<_> = std::thread::scope(|s| {
        let gate = &gate;
        s.spawn(move || {
            std::thread::sleep(Duration::from_millis(200));
            // SAFETY: plain COM call on a live fence.
            unsafe { gate.Signal(1) }.expect("Signal(gate)");
        });
        (0..UploadRing::SLOTS + 2)
            .map(|frame| {
                let mut rec = recording(&device);
                let dest = target(&device);
                batch.begin(&rec.list, dest.rtv, TARGET);
                batch.clear([0.0; 4]);
                batch.draw(
                    &src,
                    SOURCE_SIZE,
                    &rect(0, 0, 4, 4),
                    &rect(0, 0, 8, 8),
                    [tint(frame); 4],
                );
                batch.end(&mut ring);
                let readback = copy_to_readback(&device, &mut rec, &dest.texture);
                submit(&queue, &rec);
                ring.commit(&queue);
                (rec, dest, readback)
            })
            .collect()
    });
    wait_idle(&device, &queue);

    for (frame, (_, _, readback)) in frames.iter().enumerate() {
        let expected = (tint(frame) * 255.0).round() as u8;
        for (i, &texel) in read(readback).iter().enumerate() {
            // `at` is (frame, texel index).
            assert_near(texel, [expected; 4], (frame, i));
        }
    }
}

fn fence(device: &ID3D12Device) -> ID3D12Fence {
    // SAFETY: plain COM call on a live device.
    unsafe { device.CreateFence(0, D3D12_FENCE_FLAG_NONE) }.expect("fence")
}

/// Blocks until `fence` reaches `value`.
fn wait_for(fence: &ID3D12Fence, value: u64) {
    // SAFETY: a null event makes `SetEventOnCompletion` block until the value is reached.
    unsafe { fence.SetEventOnCompletion(value, HANDLE::default()) }.expect("SetEventOnCompletion");
}

fn completed(fence: &ID3D12Fence) -> u64 {
    // SAFETY: plain COM call on a live fence.
    unsafe { fence.GetCompletedValue() }
}

#[test]
fn map_opens_d3d11_shared_texture() {
    let (device11, _ctx) = warp11();
    let feeder = shared(&device11);
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let raw = shared_frame(&feeder);
    let mapped = client.map(&raw);
    assert_eq!(mapped.texture_size, SOURCE_SIZE);
}

#[test]
fn map_reuses_resources_until_handle_changes() {
    let (device11, _ctx) = warp11();
    let (a, b) = (shared(&device11), shared(&device11));
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let first = client.map(&shared_frame(&a)).texture.clone();
    assert_eq!(client.map(&shared_frame(&a)).texture, &first);
    let mut other = shared_frame(&b);
    other.fence = shared_frame(&a).fence;
    assert_ne!(client.map(&other).texture, &first);
}

#[test]
fn session_change_waits_for_queue_then_drops_cache() {
    let (device11, _ctx) = warp11();
    let feeder = shared(&device11);
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let raw = shared_frame(&feeder);
    let texture = client.map(&raw).texture.clone();

    client.session_changed.set(true);
    // GPU work that only finishes once `gate` is signaled from another thread.
    let (gate, probe) = (fence(&device), fence(&device));
    // SAFETY: live queue and fences.
    unsafe {
        queue.Wait(&gate, 1).expect("Wait");
        queue.Signal(&probe, 1).expect("Signal");
    }
    std::thread::scope(|s| {
        let gate = &gate;
        s.spawn(move || {
            std::thread::sleep(Duration::from_millis(200));
            // SAFETY: plain COM call on a live fence.
            unsafe { gate.Signal(1) }.expect("Signal(gate)");
        });
        let mapped = client.map(&raw);
        assert_ne!(mapped.texture, &texture);
        assert_eq!(
            completed(&probe),
            1,
            "map returned before the queue drained"
        );
    });
}

/// C++ runs `OnSessionChanged` (and so `DropResources`) inside `MaybeGet`,
/// before the swapchain image is acquired; `drop_if_session_changed` is that
/// eager drop, so it must wait for the queue and clear the cache itself.
#[test]
fn drop_if_session_changed_waits_for_queue_and_clears_cache() {
    let (device11, _ctx) = warp11();
    let feeder = shared(&device11);
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let raw = shared_frame(&feeder);
    let texture = client.map(&raw).texture.clone();

    // No session change: nothing is dropped.
    client.drop_if_session_changed();
    assert_eq!(client.map(&raw).texture, &texture);

    client.session_changed.set(true);
    let (gate, probe) = (fence(&device), fence(&device));
    // SAFETY: live queue and fences.
    unsafe {
        queue.Wait(&gate, 1).expect("Wait");
        queue.Signal(&probe, 1).expect("Signal");
    }
    std::thread::scope(|s| {
        let gate = &gate;
        s.spawn(move || {
            std::thread::sleep(Duration::from_millis(200));
            // SAFETY: plain COM call on a live fence.
            unsafe { gate.Signal(1) }.expect("Signal(gate)");
        });
        client.drop_if_session_changed();
        assert_eq!(
            completed(&probe),
            1,
            "drop_if_session_changed returned before the queue drained"
        );
    });
    assert!(!client.session_changed.get());
    assert_ne!(client.map(&raw).texture, &texture);
}

/// A feeder texture (the 4×4 `texels`) and fence, as the SHM client would map them.
struct Feeder {
    _setup: Recording,
    texture: ID3D12Resource,
    /// Held by tests that need work in flight: the queue waits on it before rendering.
    gate: ID3D12Fence,
    config: Config,
}

fn feeder(device: &ID3D12Device, queue: &ID3D12CommandQueue, texels: &[Texel; 16]) -> Feeder {
    let mut setup = recording(device);
    let texture = source(device, &mut setup, texels);
    submit(queue, &setup);
    Feeder {
        _setup: setup,
        texture,
        gate: fence(device),
        config: Config {
            tint: [1.0; 4],
            ..Config::default()
        },
    }
}

impl Feeder {
    fn mapped(&self) -> MappedFrame<'_> {
        MappedFrame {
            config: &self.config,
            texture: &self.texture,
            texture_size: SOURCE_SIZE,
        }
    }
}

/// A one-image 8×8 swapchain in `RENDER_TARGET` state.
struct Swapchain {
    resources: SwapchainResources,
    texture: ID3D12Resource,
}

fn swapchain(device: &ID3D12Device) -> Swapchain {
    let texture = texture(
        device,
        TARGET.width,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
        D3D12_RESOURCE_STATE_RENDER_TARGET,
    );
    // SAFETY: valid descriptor on a live device.
    let rtv_heap: ID3D12DescriptorHeap = unsafe {
        device.CreateDescriptorHeap(&D3D12_DESCRIPTOR_HEAP_DESC {
            Type: D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
            NumDescriptors: 1,
            ..Default::default()
        })
    }
    .expect("RTV heap");
    // SAFETY: plain COM call on a live heap.
    let rtv = unsafe { rtv_heap.GetCPUDescriptorHandleForHeapStart() };
    let image = SwapchainImage::new(device, &texture, rtv, DXGI_FORMAT_B8G8R8A8_UNORM);
    Swapchain {
        resources: SwapchainResources {
            size: TARGET,
            images: vec![image],
            rtv_heap,
        },
        texture,
    }
}

const GRADIENT: [Texel; 16] = {
    let mut texels = [[0; 4]; 16];
    let mut i = 0;
    while i < 16 {
        texels[i] = [i as u8 * 16, 255 - i as u8 * 8, 7 * i as u8, 255];
        i += 1;
    }
    texels
};

const SPRITE: LayerSprite = LayerSprite {
    source_rect: PixelRect {
        offset: PixelPoint { x: 0, y: 0 },
        size: SOURCE_SIZE,
        origin: Origin::TOP_LEFT,
    },
    dest_rect: PixelRect {
        offset: PixelPoint { x: 2, y: 2 },
        size: SOURCE_SIZE,
        origin: Origin::TOP_LEFT,
    },
    opacity: 1.0,
};

/// A frame whose app fence never signals still renders: the renderer takes no
/// fence, so it cannot queue a GPU wait on it. A queued wait would stall the
/// image fence forever; the bounded wait turns that hang into a failure.
#[test]
fn renderer_queues_no_fence_wait() {
    let (device11, _ctx) = warp11();
    let a = shared(&device11);
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let mut f = shared_frame(&a);
    f.fence_in = 1; // never signaled
    assert!(!client.fence_ready(&f));

    let feeder = feeder(&device, &queue, &GRADIENT);
    let mut sc = swapchain(&device);
    let mut renderer = Renderer::new(&device, &queue, DXGI_FORMAT_B8G8R8A8_UNORM);
    renderer.render_layers(&mut sc.resources, 0, &feeder.mapped(), &[SPRITE]);

    let image_fence = &sc.resources.images[0].fence;
    // SAFETY: valid auto-reset event, closed by `Owned`; live fence.
    let finished = unsafe {
        let event = Owned::new(CreateEventW(None, false, false, PCWSTR::null()).expect("event"));
        image_fence
            .SetEventOnCompletion(1, *event)
            .expect("SetEventOnCompletion");
        WaitForSingleObject(*event, 5000) == WAIT_OBJECT_0
    };
    assert!(
        finished,
        "render never finished: the queue waits on the app fence"
    );
    let mut rec = recording(&device);
    let readback = copy_to_readback(&device, &mut rec, &sc.texture);
    submit(&queue, &rec);
    wait_idle(&device, &queue);
    assert_eq!(read(&readback)[2 * 8 + 2], GRADIENT[0]);
    // SAFETY: plain COM call on a live fence.
    assert_eq!(unsafe { a.fence_object.GetCompletedValue() }, 0);
}

#[test]
fn fence_ready_rejects_negative() {
    let (device11, ctx11) = warp11();
    let a = shared(&device11);
    signal(&device11, &a.fence_object, 5);
    drop(ctx11);
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let mut f = shared_frame(&a);
    for (fence_in, ready) in [(-1, false), (5, true), (6, false), (0, true)] {
        f.fence_in = fence_in;
        assert_eq!(client.fence_ready(&f), ready, "fence_in {fence_in}");
    }
}

#[test]
fn fence_ready_false_when_fence_cannot_open() {
    let (device11, _ctx) = warp11();
    let a = shared(&device11);
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let mut f = shared_frame(&a);
    f.fence = 0;
    assert!(!client.fence_ready(&f));
    assert_eq!(client.fence_log.logged, 1);
    for _ in 0..3 {
        assert!(
            !client.fence_ready(&f),
            "keeps retrying and returning false"
        );
    }
    assert_eq!(client.fence_log.logged, 1, "repeats are silent");
    f.fence = u64::MAX;
    assert!(!client.fence_ready(&f));
    assert_eq!(client.fence_log.logged, 2, "a new handle logs again");
}

#[test]
fn can_redraw_false_after_session_change() {
    let (device11, _ctx) = warp11();
    let a = shared(&device11);
    let (device, queue) = warp12();
    let mut client = ShmClient::new(&device, &queue).expect("SHM reader");
    let f = shared_frame(&a);
    assert!(!client.can_redraw(&f), "nothing cached yet");
    client.fence_ready(&f);
    client.map(&f);
    assert!(client.can_redraw(&f));
    let mut other = shared_frame(&a);
    other.texture += 4;
    assert!(!client.can_redraw(&other), "different texture handle");
    client.session_changed.set(true);
    client.drop_if_session_changed();
    assert!(!client.can_redraw(&f));
}

#[test]
fn image_fence_advances_per_render() {
    let (device, queue) = warp12();
    let feeder = feeder(&device, &queue, &GRADIENT);
    let mut sc = swapchain(&device);
    let mut renderer = Renderer::new(&device, &queue, DXGI_FORMAT_B8G8R8A8_UNORM);

    renderer.render_layers(&mut sc.resources, 0, &feeder.mapped(), &[SPRITE]);
    assert_eq!(sc.resources.images[0].fence_value, 1);
    // The caller (xrWaitSwapchainImage) waits before reusing an image.
    wait_for(&sc.resources.images[0].fence, 1);
    renderer.render_layers(&mut sc.resources, 0, &feeder.mapped(), &[SPRITE]);
    assert_eq!(sc.resources.images[0].fence_value, 2);
    wait_for(&sc.resources.images[0].fence, 2);
}

#[test]
fn renderer_drop_idles_queue() {
    let (device, queue) = warp12();
    let feeder = feeder(&device, &queue, &GRADIENT);
    let mut sc = swapchain(&device);
    let mut renderer = Renderer::new(&device, &queue, DXGI_FORMAT_B8G8R8A8_UNORM);
    // SAFETY: live queue and fence.
    unsafe { queue.Wait(&feeder.gate, 1) }.expect("Wait(gate)");
    renderer.render_layers(&mut sc.resources, 0, &feeder.mapped(), &[SPRITE]);

    std::thread::scope(|s| {
        let fence = &feeder.gate;
        s.spawn(move || {
            std::thread::sleep(Duration::from_millis(200));
            // SAFETY: plain COM call on a live fence.
            unsafe { fence.Signal(1) }.expect("Signal(feeder)");
        });
        drop(renderer);
        assert_eq!(
            completed(&sc.resources.images[0].fence),
            1,
            "dropped with frames in flight"
        );
    });
    // SAFETY: plain COM call on a live device.
    unsafe { device.GetDeviceRemovedReason() }.expect("device removed");
}

#[test]
fn image_drop_waits_for_gpu() {
    let (device, queue) = warp12();
    let feeder = feeder(&device, &queue, &GRADIENT);
    // `_texture` keeps the swapchain texture alive after the images go.
    let Swapchain {
        mut resources,
        texture: _texture,
    } = swapchain(&device);
    let mut renderer = Renderer::new(&device, &queue, DXGI_FORMAT_B8G8R8A8_UNORM);
    // SAFETY: live queue and fence.
    unsafe { queue.Wait(&feeder.gate, 1) }.expect("Wait(gate)");
    renderer.render_layers(&mut resources, 0, &feeder.mapped(), &[SPRITE]);
    let image_fence = resources.images[0].fence.clone();

    std::thread::scope(|s| {
        let fence = &feeder.gate;
        s.spawn(move || {
            std::thread::sleep(Duration::from_millis(200));
            // SAFETY: plain COM call on a live fence.
            unsafe { fence.Signal(1) }.expect("Signal(feeder)");
        });
        // An atlas resize: the swapchain images go while the renderer lives on.
        drop(resources);
        assert_eq!(
            completed(&image_fence),
            1,
            "dropped images with frames in flight"
        );
    });
    // SAFETY: plain COM call on a live device.
    unsafe { device.GetDeviceRemovedReason() }.expect("device removed");
}

/// A second panic while unwinding aborts the process, so a timed-out image
/// dropped during a panic must not panic again.
#[test]
fn image_drop_while_unwinding_does_not_abort() {
    let (device, _queue) = warp12();
    let Swapchain {
        mut resources,
        texture: _texture,
    } = swapchain(&device);
    // A render that never finishes: nothing signals the fence.
    resources.images[0].fence_value = 1;
    let unwound = std::panic::catch_unwind(std::panic::AssertUnwindSafe(move || {
        let _resources = resources;
        panic!("the first panic");
    }));
    assert!(unwound.is_err());
}
