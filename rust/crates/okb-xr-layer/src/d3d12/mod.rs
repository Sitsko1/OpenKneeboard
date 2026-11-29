//! The D3D12 boundary: the sprite batch and the upload ring that replaces
//! DirectXTK12 `GraphicsMemory` (C++ `D3D12::*`).
// The D3D12 renderer that uses these lands in the next change.
#![cfg_attr(not(test), expect(dead_code))]

mod sprite_batch;
#[cfg(test)]
pub(crate) mod tests;
mod upload;
