//! Test-only staging readback. Skip row pitch padding on both NV12 planes.
use super::{Result, gpu_error};
use snow_d3d11::{SharedDevice, Texture};
use windows::Win32::Graphics::Direct3D11::*;
use windows::Win32::Graphics::Dxgi::Common::*;
use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIAdapter, IDXGIFactory4};

pub(crate) fn warp_device() -> Result<SharedDevice> {
    let factory: IDXGIFactory4 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
    let adapter: IDXGIAdapter = unsafe { factory.EnumWarpAdapter() }.map_err(gpu_error)?;
    SharedDevice::create_compute(&adapter).map_err(gpu_error)
}

pub(crate) fn rgba_pixels(device: &SharedDevice, texture: &Texture) -> Result<Vec<u8>> {
    let mut pixels = read_texture(device, texture)?;
    let format = texture.desc().Format;
    if format != DXGI_FORMAT_R8G8B8A8_UNORM {
        for pixel in pixels.chunks_exact_mut(4) {
            pixel.swap(0, 2);
            if format == DXGI_FORMAT_B8G8R8X8_UNORM {
                pixel[3] = 255;
            }
        }
    }
    Ok(pixels)
}

pub(crate) fn read_texture(device: &SharedDevice, texture: &Texture) -> Result<Vec<u8>> {
    let mut desc = texture.desc();
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ.0 as u32;
    let mut staging = None;
    unsafe {
        device
            .device()
            .CreateTexture2D(&desc, None, Some(&mut staging))
    }
    .map_err(gpu_error)?;
    let staging = staging.ok_or_else(|| gpu_error("missing test staging texture"))?;
    unsafe { device.context().CopyResource(&staging, texture.raw()) };
    let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
    unsafe {
        device
            .context()
            .Map(&staging, 0, D3D11_MAP_READ, 0, Some(&mut mapped))
    }
    .map_err(gpu_error)?;
    let (stride, rows) = if desc.Format == DXGI_FORMAT_NV12 {
        (desc.Width as usize, desc.Height as usize * 3 / 2)
    } else {
        (desc.Width as usize * 4, desc.Height as usize)
    };
    let mut pixels = Vec::with_capacity(stride * rows);
    for row in 0..rows {
        pixels.extend_from_slice(unsafe {
            std::slice::from_raw_parts(
                mapped
                    .pData
                    .cast::<u8>()
                    .add(row * mapped.RowPitch as usize),
                stride,
            )
        });
    }
    unsafe { device.context().Unmap(&staging, 0) };
    Ok(pixels)
}
