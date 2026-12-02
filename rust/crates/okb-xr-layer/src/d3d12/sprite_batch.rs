//! C++ `D3D12::SpriteBatch` (`src/lib/D3D12/SpriteBatch.cpp`), with the
//! shader layout from `src/shaders/include/OpenKneeboard/Shaders/SpriteBatch.hpp`.
#![allow(unsafe_code)]

use std::mem::{ManuallyDrop, offset_of};

use okb_shm::wire::{PixelRect, PixelSize};
use windows::Win32::Foundation::RECT;
use windows::Win32::Graphics::Direct3D::{D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, ID3DBlob};
use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::{
    DXGI_FORMAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT,
    DXGI_SAMPLE_DESC,
};
use windows::core::{PCSTR, s};

use super::upload::UploadRing;
use crate::compose::{bottom, bottom_f, right};

const VS_DXIL: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/sprite_batch_vs.dxil"));
const PS_DXIL: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/sprite_batch_ps.dxil"));

const MAX_SPRITES_PER_BATCH: usize = 16;
const MAX_INFLIGHT_FRAMES: usize = 2;

/// C++ `Shaders::SpriteBatch::UniformBuffer` (HLSL `BatchData`).
#[repr(C)]
pub(super) struct BatchData {
    pub(super) source_clamp: [[f32; 4]; MAX_SPRITES_PER_BATCH],
    pub(super) source_dimensions: [[f32; 2]; MAX_SPRITES_PER_BATCH],
    pub(super) target_dimensions: [f32; 2],
}
const _: () = assert!(offset_of!(BatchData, source_clamp) == 0);
const _: () = assert!(offset_of!(BatchData, source_dimensions) == 256);
const _: () = assert!(offset_of!(BatchData, target_dimensions) == 384);
const _: () = assert!(size_of::<BatchData>() == 392);

/// C++ `Shaders::SpriteBatch::Vertex`; `position` is `[x, y, 0, 1]`.
#[repr(C)]
#[derive(Clone, Copy)]
struct Vertex {
    position: [f32; 4],
    color: [f32; 4],
    tex_coord: [f32; 2],
    texture_index: u32,
}
const _: () = assert!(size_of::<Vertex>() == 44);

/// The bytes of a value or slice.
///
/// # Safety
/// `T` must have no padding, so every byte is initialized.
unsafe fn as_bytes<T: ?Sized>(value: &T) -> &[u8] {
    // SAFETY: `value` is live for the returned lifetime and, per the caller,
    // fully initialized.
    unsafe { std::slice::from_raw_parts((value as *const T).cast(), size_of_val(value)) }
}

struct Sprite {
    source: ID3D12Resource,
    source_size: PixelSize,
    source_rect: PixelRect,
    dest_rect: PixelRect,
    tint: [f32; 4],
}

/// C++ `SpriteBatch::NextFrame`.
struct NextFrame {
    list: ID3D12GraphicsCommandList,
    rtv: D3D12_CPU_DESCRIPTOR_HANDLE,
    size: PixelSize,
    sprites: Vec<Sprite>,
}

pub(super) struct SpriteBatch {
    device: ID3D12Device,
    root_signature: ID3D12RootSignature,
    pipeline: ID3D12PipelineState,
    srv_heap: ID3D12DescriptorHeap,
    srv_increment: u32,
    draw_count: usize,
    next_frame: Option<NextFrame>,
}

fn root_signature(device: &ID3D12Device) -> ID3D12RootSignature {
    let srv_ranges = [D3D12_DESCRIPTOR_RANGE1 {
        RangeType: D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
        NumDescriptors: MAX_SPRITES_PER_BATCH as u32,
        Flags: D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE,
        ..Default::default()
    }];
    let root_parameters = [
        D3D12_ROOT_PARAMETER1 {
            ParameterType: D3D12_ROOT_PARAMETER_TYPE_CBV,
            Anonymous: D3D12_ROOT_PARAMETER1_0 {
                Descriptor: D3D12_ROOT_DESCRIPTOR1 {
                    Flags: D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC,
                    ..Default::default()
                },
            },
            ShaderVisibility: D3D12_SHADER_VISIBILITY_ALL,
        },
        D3D12_ROOT_PARAMETER1 {
            ParameterType: D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
            Anonymous: D3D12_ROOT_PARAMETER1_0 {
                DescriptorTable: D3D12_ROOT_DESCRIPTOR_TABLE1 {
                    NumDescriptorRanges: srv_ranges.len() as u32,
                    pDescriptorRanges: srv_ranges.as_ptr(),
                },
            },
            ShaderVisibility: D3D12_SHADER_VISIBILITY_PIXEL,
        },
    ];
    let sampler = D3D12_STATIC_SAMPLER_DESC {
        Filter: D3D12_FILTER_MIN_POINT_MAG_MIP_LINEAR,
        AddressU: D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        AddressV: D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        AddressW: D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        ComparisonFunc: D3D12_COMPARISON_FUNC_NEVER,
        MaxLOD: D3D12_FLOAT32_MAX,
        ShaderVisibility: D3D12_SHADER_VISIBILITY_PIXEL,
        ..Default::default()
    };
    let desc = D3D12_VERSIONED_ROOT_SIGNATURE_DESC {
        Version: D3D_ROOT_SIGNATURE_VERSION_1_1,
        Anonymous: D3D12_VERSIONED_ROOT_SIGNATURE_DESC_0 {
            Desc_1_1: D3D12_ROOT_SIGNATURE_DESC1 {
                NumParameters: root_parameters.len() as u32,
                pParameters: root_parameters.as_ptr(),
                NumStaticSamplers: 1,
                pStaticSamplers: &sampler,
                Flags: D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                    | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                    | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS
                    | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS,
            },
        },
    };
    let (mut signature, mut error): (Option<ID3DBlob>, Option<ID3DBlob>) = (None, None);
    // SAFETY: `desc` and everything it points to (ranges, parameters, sampler)
    // are live locals; the blobs are read within their buffer sizes.
    unsafe {
        if let Err(e) =
            D3D12SerializeVersionedRootSignature(&desc, &mut signature, Some(&mut error))
        {
            let detail = error
                .map(|blob| {
                    String::from_utf8_lossy(std::slice::from_raw_parts(
                        blob.GetBufferPointer().cast::<u8>(),
                        blob.GetBufferSize(),
                    ))
                    .into_owned()
                })
                .unwrap_or_default();
            panic!("Failed to serialize root signature: {e} {detail}");
        }
        let signature = signature.expect("serialized root signature");
        let bytes = std::slice::from_raw_parts(
            signature.GetBufferPointer().cast::<u8>(),
            signature.GetBufferSize(),
        );
        let root: ID3D12RootSignature = device
            .CreateRootSignature(1, bytes)
            .expect("CreateRootSignature");
        root.SetName(windows::core::w!(
            "OpenKneeboard::D3D12::SpriteBatch::RootSignature"
        ))
        .expect("SetName(RootSignature)");
        root
    }
}

fn pipeline(
    device: &ID3D12Device,
    root_signature: &ID3D12RootSignature,
    format: DXGI_FORMAT,
) -> ID3D12PipelineState {
    let element = |name: PCSTR, format, offset: usize| D3D12_INPUT_ELEMENT_DESC {
        SemanticName: name,
        SemanticIndex: 0,
        Format: format,
        InputSlot: 0,
        AlignedByteOffset: offset as u32,
        InputSlotClass: D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
        InstanceDataStepRate: 0,
    };
    let elements = [
        element(
            s!("SV_Position"),
            DXGI_FORMAT_R32G32B32A32_FLOAT,
            offset_of!(Vertex, position),
        ),
        element(
            s!("COLOR"),
            DXGI_FORMAT_R32G32B32A32_FLOAT,
            offset_of!(Vertex, color),
        ),
        element(
            s!("TEXCOORD"),
            DXGI_FORMAT_R32G32_FLOAT,
            offset_of!(Vertex, tex_coord),
        ),
        element(
            s!("TEXTURE_INDEX"),
            DXGI_FORMAT_R32_UINT,
            offset_of!(Vertex, texture_index),
        ),
    ];
    let bytecode = |dxil: &[u8]| D3D12_SHADER_BYTECODE {
        pShaderBytecode: dxil.as_ptr().cast(),
        BytecodeLength: dxil.len(),
    };
    let mut desc = D3D12_GRAPHICS_PIPELINE_STATE_DESC {
        pRootSignature: ManuallyDrop::new(Some(root_signature.clone())),
        VS: bytecode(VS_DXIL),
        PS: bytecode(PS_DXIL),
        SampleMask: u32::MAX,
        // C++ `{SOLID, CULL_BACK}`: every other field zero, so no depth clip.
        RasterizerState: D3D12_RASTERIZER_DESC {
            FillMode: D3D12_FILL_MODE_SOLID,
            CullMode: D3D12_CULL_MODE_BACK,
            ..Default::default()
        },
        InputLayout: D3D12_INPUT_LAYOUT_DESC {
            pInputElementDescs: elements.as_ptr(),
            NumElements: elements.len() as u32,
        },
        PrimitiveTopologyType: D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
        NumRenderTargets: 1,
        SampleDesc: DXGI_SAMPLE_DESC {
            Count: 1,
            Quality: 0,
        },
        ..Default::default()
    };
    desc.RTVFormats[0] = format;
    desc.BlendState.RenderTarget = [D3D12_RENDER_TARGET_BLEND_DESC {
        BlendEnable: true.into(),
        LogicOpEnable: false.into(),
        SrcBlend: D3D12_BLEND_ONE,
        DestBlend: D3D12_BLEND_INV_SRC_ALPHA,
        BlendOp: D3D12_BLEND_OP_ADD,
        SrcBlendAlpha: D3D12_BLEND_ONE,
        DestBlendAlpha: D3D12_BLEND_INV_SRC_ALPHA,
        BlendOpAlpha: D3D12_BLEND_OP_ADD,
        LogicOp: D3D12_LOGIC_OP_NOOP,
        RenderTargetWriteMask: D3D12_COLOR_WRITE_ENABLE_ALL.0 as u8,
    }; 8];
    // SAFETY: `desc` points at live locals (elements, bytecode statics); the
    // root signature reference is dropped exactly once, after the call.
    unsafe {
        let pipeline = device.CreateGraphicsPipelineState(&desc);
        ManuallyDrop::drop(&mut desc.pRootSignature);
        pipeline.expect("CreateGraphicsPipelineState")
    }
}

impl SpriteBatch {
    /// # Panics
    /// On HRESULT failure.
    pub(super) fn new(device: &ID3D12Device, format: DXGI_FORMAT) -> Self {
        let root_signature = root_signature(device);
        let pipeline = pipeline(device, &root_signature, format);
        // SAFETY: valid descriptor on a live device.
        let (srv_heap, srv_increment) = unsafe {
            let heap: ID3D12DescriptorHeap = device
                .CreateDescriptorHeap(&D3D12_DESCRIPTOR_HEAP_DESC {
                    Type: D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                    NumDescriptors: (MAX_SPRITES_PER_BATCH * MAX_INFLIGHT_FRAMES) as u32,
                    Flags: D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                    NodeMask: 0,
                })
                .expect("CreateDescriptorHeap");
            heap.SetName(windows::core::w!(
                "OpenKneeboard::D3D12::SpriteBatch::mShaderResourceViewHeap"
            ))
            .expect("SetName(mShaderResourceViewHeap)");
            (
                heap,
                device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV),
            )
        };
        Self {
            device: device.clone(),
            root_signature,
            pipeline,
            srv_heap,
            srv_increment,
            draw_count: 0,
            next_frame: None,
        }
    }

    /// # Panics
    /// If a frame is already in progress (C++ `fatal()`).
    pub(super) fn begin(
        &mut self,
        list: &ID3D12GraphicsCommandList,
        rtv: D3D12_CPU_DESCRIPTOR_HANDLE,
        size: PixelSize,
    ) {
        assert!(
            self.next_frame.is_none(),
            "frame already in progress; did you call End()?"
        );
        let viewport = D3D12_VIEWPORT {
            TopLeftX: 0.0,
            TopLeftY: 0.0,
            Width: size.width as f32,
            Height: size.height as f32,
            MinDepth: 0.0,
            MaxDepth: 1.0,
        };
        let scissor = RECT {
            left: 0,
            top: 0,
            right: size.width as i32,
            bottom: size.height as i32,
        };
        // SAFETY: live list, root signature and pipeline; the slices and the
        // RTV handle outlive the calls.
        unsafe {
            list.SetGraphicsRootSignature(&self.root_signature);
            list.SetPipelineState(&self.pipeline);
            list.RSSetViewports(&[viewport]);
            list.RSSetScissorRects(&[scissor]);
            list.OMSetRenderTargets(1, Some(&rtv), false, None);
        }
        self.next_frame = Some(NextFrame {
            list: list.clone(),
            rtv,
            size,
            sprites: Vec::new(),
        });
    }

    /// # Panics
    /// Outside `begin`/`end` (C++ `fatal()`).
    pub(super) fn clear(&mut self, color: [f32; 4]) {
        let frame = self
            .next_frame
            .as_ref()
            .expect("target not set, call BeginFrame()");
        // SAFETY: live list and RTV.
        unsafe { frame.list.ClearRenderTargetView(frame.rtv, &color, None) };
    }

    /// # Panics
    /// Outside `begin`/`end` (C++ `fatal()`).
    pub(super) fn draw(
        &mut self,
        source: &ID3D12Resource,
        source_size: PixelSize,
        source_rect: &PixelRect,
        dest_rect: &PixelRect,
        tint: [f32; 4],
    ) {
        self.next_frame
            .as_mut()
            .expect("target not set, call Begin()")
            .sprites
            .push(Sprite {
                source: source.clone(),
                source_size,
                source_rect: *source_rect,
                dest_rect: *dest_rect,
                tint,
            });
    }

    /// # Panics
    /// Without a matching `begin`, with no sprites (C++ `fatal()`), with more
    /// than 16 sprites, or if `upload`'s slot is full.
    pub(super) fn end(&mut self, upload: &mut UploadRing) {
        let frame = self
            .next_frame
            .take()
            .expect("target not set; double-End() or Begin() not called?");
        assert!(!frame.sprites.is_empty(), "no sprites");
        // C++ indexes past its arrays here (UB); Rust panics instead.
        assert!(
            frame.sprites.len() <= MAX_SPRITES_PER_BATCH,
            "{} sprites exceed the {MAX_SPRITES_PER_BATCH}-sprite batch",
            frame.sprites.len()
        );

        let mut data = BatchData {
            source_clamp: [[0.0; 4]; MAX_SPRITES_PER_BATCH],
            source_dimensions: [[0.0; 2]; MAX_SPRITES_PER_BATCH],
            target_dimensions: [frame.size.width as f32, frame.size.height as f32],
        };
        let mut vertices = Vec::with_capacity(frame.sprites.len() * 6);
        let heap_offset = (self.draw_count % MAX_INFLIGHT_FRAMES) * MAX_SPRITES_PER_BATCH;
        self.draw_count += 1;

        // SAFETY: plain COM calls on a live heap.
        let (cpu_start, gpu_start) = unsafe {
            (
                self.srv_heap.GetCPUDescriptorHandleForHeapStart(),
                self.srv_heap.GetGPUDescriptorHandleForHeapStart(),
            )
        };
        let increment = self.srv_increment as usize;

        for (i, sprite) in frame.sprites.iter().enumerate() {
            let handle = D3D12_CPU_DESCRIPTOR_HANDLE {
                ptr: cpu_start.ptr + (heap_offset + i) * increment,
            };
            // SAFETY: live resource; `handle` is inside the heap, as
            // `heap_offset + i < 16 + 16`.
            unsafe {
                self.device
                    .CreateShaderResourceView(&sprite.source, None, handle)
            };

            let (width, height) = (
                sprite.source_size.width as f32,
                sprite.source_size.height as f32,
            );
            data.source_dimensions[i] = [width, height];
            let r = &sprite.source_rect;
            data.source_clamp[i] = [
                (r.offset.x as f32 + 0.5) / width,
                (r.offset.y as f32 + 0.5) / height,
                (r.offset.x as f32 + r.size.width as f32 - 0.5) / width,
                (bottom_f(r) - 0.5) / height,
            ];

            let src_tl = [r.offset.x as f32, r.offset.y as f32];
            let src_br = [right(r) as f32, bottom(r) as f32];
            let src_bl = [src_tl[0], src_br[1]];
            let src_tr = [src_br[0], src_tl[1]];

            let d = &sprite.dest_rect;
            let (left, top) = (d.offset.x as f32, d.offset.y as f32);
            let (right, bottom) = (right(d) as f32, bottom(d) as f32);
            let dst_tl = [left, top, 0.0, 1.0];
            let dst_br = [right, bottom, 0.0, 1.0];
            let dst_tr = [right, top, 0.0, 1.0];
            let dst_bl = [left, bottom, 0.0, 1.0];

            let vertex = |tex_coord, position| Vertex {
                position,
                color: sprite.tint,
                tex_coord,
                texture_index: i as u32,
            };
            vertices.extend([
                // First triangle: excludes top right
                vertex(src_bl, dst_bl),
                vertex(src_tl, dst_tl),
                vertex(src_br, dst_br),
                // Second triangle: excludes bottom left
                vertex(src_tl, dst_tl),
                vertex(src_tr, dst_tr),
                vertex(src_br, dst_br),
            ]);
        }

        // SAFETY: `BatchData` and `Vertex` are all `f32`/`u32`, without padding.
        let (data_bytes, vertex_bytes) =
            unsafe { (as_bytes(&data), as_bytes(vertices.as_slice())) };
        let constant_buffer = upload.allocate(data_bytes, 256);
        let vertex_buffer = D3D12_VERTEX_BUFFER_VIEW {
            BufferLocation: upload.allocate(vertex_bytes, 16),
            SizeInBytes: vertex_bytes.len() as u32,
            StrideInBytes: size_of::<Vertex>() as u32,
        };

        let list = &frame.list;
        // SAFETY: live list and heap; the GPU addresses point into the upload
        // ring, which stays valid until the caller commits and the slot
        // comes round again.
        unsafe {
            list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list.SetGraphicsRootConstantBufferView(0, constant_buffer);
            list.SetDescriptorHeaps(&[Some(self.srv_heap.clone())]);
            list.SetGraphicsRootDescriptorTable(
                1,
                D3D12_GPU_DESCRIPTOR_HANDLE {
                    ptr: gpu_start.ptr + (heap_offset * increment) as u64,
                },
            );
            list.IASetVertexBuffers(0, Some(&[vertex_buffer]));
            list.DrawInstanced(vertices.len() as u32, 1, 0, 0);
        }
    }
}

impl Drop for SpriteBatch {
    fn drop(&mut self) {
        // C++ `fatal()`s here; skip while already unwinding, which would abort.
        if self.next_frame.is_some() && !std::thread::panicking() {
            panic!("Destroying while frame in progress; did you call End()?");
        }
    }
}
