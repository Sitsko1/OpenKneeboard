//! D3D12 boundary tests on a WARP device.
#![allow(unsafe_code)]

use std::mem::{ManuallyDrop, offset_of};

use okb_shm::wire::{Origin, PixelPoint, PixelRect, PixelSize};
use windows::Win32::Foundation::HANDLE;
use windows::Win32::Graphics::Direct3D::D3D_FEATURE_LEVEL_11_0;
use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SAMPLE_DESC};
use windows::Win32::Graphics::Dxgi::{
    CreateDXGIFactory2, DXGI_CREATE_FACTORY_FLAGS, IDXGIAdapter, IDXGIFactory4,
};

use super::sprite_batch::{BatchData, SpriteBatch};
use super::upload::UploadRing;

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

/// Records a copy of `target` into a new `READBACK` buffer, which `rec` keeps.
fn copy_to_readback(device: &ID3D12Device, rec: &mut Recording, target: &Target) -> ID3D12Resource {
    let readback = buffer(
        device,
        D3D12_HEAP_TYPE_READBACK,
        (ROW_PITCH * TARGET.height).into(),
    );
    transition(
        &rec.list,
        &target.texture,
        D3D12_RESOURCE_STATE_RENDER_TARGET,
        D3D12_RESOURCE_STATE_COPY_SOURCE,
    );
    copy(
        &rec.list,
        footprint(&readback, TARGET.width),
        subresource(&target.texture),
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

    let readback = copy_to_readback(&device, &mut rec, &dest);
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
    // Each frame keeps its target and recording alive until the GPU is idle.
    let frames: Vec<_> = (0..UploadRing::SLOTS + 2)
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
            let readback = copy_to_readback(&device, &mut rec, &dest);
            submit(&queue, &rec);
            ring.commit(&queue);
            (rec, dest, readback)
        })
        .collect();
    wait_idle(&device, &queue);

    for (frame, (_, _, readback)) in frames.iter().enumerate() {
        let expected = (tint(frame) * 255.0).round() as u8;
        for (i, &texel) in read(readback).iter().enumerate() {
            // `at` is (frame, texel index).
            assert_near(texel, [expected; 4], (frame, i));
        }
    }
}
