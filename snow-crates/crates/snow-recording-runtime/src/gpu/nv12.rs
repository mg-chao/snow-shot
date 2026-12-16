//! Writes limited-range BT.709 directly into the encoder-owned NV12 planes.
use super::shader::{Graphics, input_view, pixel_shader};
use super::{Result, gpu_error};
use snow_d3d11::Texture;
use snow_media::geometry::PixelRect;
use snow_recording_export::gpu::GpuEncoderFrame;
use windows::Win32::Graphics::Direct3D11::*;
use windows::Win32::Graphics::Dxgi::Common::*;

const COLOR_SHADER: &str = include_str!("../recording_color.hlsl");

pub(crate) struct Nv12Writer {
    graphics: Graphics,
    luma: ID3D11PixelShader,
    chroma: ID3D11PixelShader,
}

impl Nv12Writer {
    pub fn new(graphics: Graphics) -> Result<Self> {
        Ok(Self {
            luma: pixel_shader(&graphics.device, COLOR_SHADER, c"luma")?,
            chroma: pixel_shader(&graphics.device, COLOR_SHADER, c"chroma")?,
            graphics,
        })
    }

    pub fn convert(&self, rgb: &Texture, output: &GpuEncoderFrame) -> Result<()> {
        if !rgb.device().same_device(output.device()) {
            return Err(gpu_error("encoder output belongs to another GPU device"));
        }
        if rgb.dimensions() != output.canvas() {
            return Err(gpu_error("RGB size differs from the recording canvas"));
        }
        self.write(rgb, &output.texture()?, output.slice(), output.dimensions())
    }

    pub(crate) fn write(
        &self,
        rgb: &Texture,
        output: &ID3D11Texture2D,
        slice: u32,
        (width, height): (u32, u32),
    ) -> Result<()> {
        let device = &self.graphics.device;
        let _lock = device.lock();
        let (source_width, source_height) = rgb.dimensions();
        let mut desc = D3D11_TEXTURE2D_DESC::default();
        unsafe { output.GetDesc(&mut desc) };
        if !device.same_device(rgb.device())
            || unsafe { output.GetDevice() }.map_err(gpu_error)? != *device.device()
            || !width.is_multiple_of(2)
            || !height.is_multiple_of(2)
            || source_width > width
            || source_height > height
            || desc.Format != DXGI_FORMAT_NV12
            || desc.Width < width
            || desc.Height < height
            || slice >= desc.ArraySize
        {
            return Err(gpu_error("invalid RGB to NV12 surfaces"));
        }
        let source = input_view(rgb)?;
        // FFmpeg can align the underlying allocation to 16 or 32 rows. Only
        // render the coded picture, with the UV viewport at half resolution.
        for (format, shader, size) in [
            (DXGI_FORMAT_R8_UNORM, &self.luma, (width, height)),
            (
                DXGI_FORMAT_R8G8_UNORM,
                &self.chroma,
                (width / 2, height / 2),
            ),
        ] {
            let view = if desc.ArraySize == 1 {
                D3D11_RENDER_TARGET_VIEW_DESC {
                    Format: format,
                    ViewDimension: D3D11_RTV_DIMENSION_TEXTURE2D,
                    ..Default::default()
                }
            } else {
                D3D11_RENDER_TARGET_VIEW_DESC {
                    Format: format,
                    ViewDimension: D3D11_RTV_DIMENSION_TEXTURE2DARRAY,
                    Anonymous: D3D11_RENDER_TARGET_VIEW_DESC_0 {
                        Texture2DArray: D3D11_TEX2D_ARRAY_RTV {
                            MipSlice: 0,
                            FirstArraySlice: slice,
                            ArraySize: 1,
                        },
                    },
                }
            };
            let mut target = None;
            unsafe {
                device
                    .device()
                    .CreateRenderTargetView(output, Some(&view), Some(&mut target))
            }
            .map_err(|e| gpu_error(format!("NV12 plane {format:?}: {e}")))?;
            self.graphics.draw(
                shader,
                [Some(source.clone())],
                None,
                target.ok_or_else(|| gpu_error("missing NV12 plane view"))?,
                PixelRect::from_size(size),
            );
        }
        device.check().map_err(gpu_error)
    }
}
