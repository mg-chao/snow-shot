//! Resolve immutable capture layers into the clean desktop shared by both recording modes.
use super::resize::{AreaScaler, CropCopy};
use super::shader::render_target;
use super::{Result, gpu_error};
use snow_d3d11::{Rect, SharedDevice, Texture, VideoLayer};
use snow_media::geometry::PixelRect;
use windows::Win32::Graphics::Direct3D11::*;
use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_R8G8B8A8_UNORM;

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) struct DesktopRevision {
    pub content: u64,
    pub configuration: u64,
    pub size: (u32, u32),
}

pub(crate) struct RgbCanvas {
    device: SharedDevice,
    logical: (u32, u32),
    coded: (u32, u32),
    native: Option<Texture>,
    crop: Option<CropCopy>,
    scaler: Option<AreaScaler>,
    placed: Option<(Texture, PixelRect)>,
    cached: Option<(DesktopRevision, PixelRect, Texture)>,
    #[cfg(test)]
    pub render_count: u64,
}

impl RgbCanvas {
    pub fn new(device: SharedDevice, logical: (u32, u32), coded: (u32, u32)) -> Self {
        Self {
            device,
            logical,
            coded,
            native: None,
            crop: None,
            scaler: None,
            placed: None,
            cached: None,
            #[cfg(test)]
            render_count: 0,
        }
    }

    /// The caller holds the immediate-context lock through the last consumer of this frame.
    pub fn resolve(
        &mut self,
        layers: &[VideoLayer],
        source_size: (u32, u32),
        fitted: PixelRect,
        revision: Option<DesktopRevision>,
    ) -> Result<Texture> {
        let size = fitted.dimensions();
        let resize = source_size != size;
        let direct = layers.first().filter(|layer| {
            let oriented = if layer.rotation.is_multiple_of(2) {
                (layer.source.width, layer.source.height)
            } else {
                (layer.source.height, layer.source.width)
            };
            layers.len() == 1
                && !layer.alpha
                && oriented == source_size
                && layer.destination == Rect::full(source_size)
                // The area filter resolves a single crop and rotation during sampling.
                && (resize || (layer.rotation == 0
                    && layer.source == Rect::full(layer.texture.dimensions())))
        });
        if let Some(layer) = direct {
            if !self.device.same_device(layer.texture.device()) {
                return Err(gpu_error("capture belongs to another GPU device"));
            }
            if self.native.take().is_some() {
                if let Some(scaler) = &mut self.scaler {
                    scaler.clear_source_views();
                }
                if let Some(crop) = &mut self.crop {
                    crop.clear_views();
                }
            }
            if !resize && fitted == PixelRect::from_size(self.coded) {
                // A capture lease is valid for this submission. Keeping it in the
                // desktop cache would permanently occupy a slot in the capture pool.
                self.cached = None;
                self.scaler = None;
                self.placed = None;
                return Ok(layer.texture.clone());
            }
        }
        if let Some((last, rect, texture)) = &self.cached
            && Some(*last) == revision
            && *rect == fitted
        {
            return Ok(texture.clone());
        }
        self.cached = None;
        #[cfg(test)]
        {
            self.render_count += 1;
        }

        let merged;
        let layer = if let Some(layer) = direct {
            layer
        } else {
            // Merge in source coordinates before filtering, including at display seams.
            merged = self.merge(layers, source_size)?;
            &merged
        };
        let mut rgb = if resize {
            if self.scaler.is_none() {
                self.scaler = Some(AreaScaler::new(self.device.clone())?);
            }
            self.scaler.as_mut().unwrap().resize(layer, size)?
        } else {
            self.scaler = None;
            layer.texture.clone()
        };
        if fitted == PixelRect::from_size(self.coded) {
            self.placed = None;
        } else {
            rgb = self.place(&rgb, fitted)?;
        }
        self.cached = revision.map(|key| (key, fitted, rgb.clone()));
        Ok(rgb)
    }

    fn merge(&mut self, layers: &[VideoLayer], size: (u32, u32)) -> Result<VideoLayer> {
        if self.native.as_ref().is_none_or(|t| t.dimensions() != size) {
            self.native = Some(
                self.device
                    .texture(
                        size.0,
                        size.1,
                        DXGI_FORMAT_R8G8B8A8_UNORM,
                        (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS).0 as u32,
                    )
                    .map_err(gpu_error)?,
            );
        }
        if self.crop.is_none() {
            self.crop = Some(CropCopy::new(self.device.clone())?);
        }
        let texture = self.native.as_ref().unwrap();
        self.crop.as_mut().unwrap().copy_into(layers, texture)?;
        Ok(VideoLayer {
            texture: texture.clone(),
            source: Rect::full(size),
            destination: Rect::full(size),
            rotation: 0,
            alpha: false,
        })
    }

    /// Match the fitted texture's storage format so placement only needs region copies.
    /// Black bars persist until the layout changes. Extend the final logical row or
    /// column into odd-size NV12 padding only when the image reaches that edge.
    fn place(&mut self, rgb: &Texture, fitted: PixelRect) -> Result<Texture> {
        let format = rgb.desc().Format;
        if self
            .placed
            .as_ref()
            .is_none_or(|(t, _)| t.desc().Format != format)
        {
            let texture = self
                .device
                .texture(
                    self.coded.0,
                    self.coded.1,
                    format,
                    (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
                )
                .map_err(gpu_error)?;
            self.placed = Some((texture, PixelRect::default()));
        }
        let (canvas, previous) = self.placed.as_mut().unwrap();
        let context = self.device.context();
        if *previous != fitted {
            let target = render_target(canvas)?;
            unsafe { context.ClearRenderTargetView(&target, &[0.0, 0.0, 0.0, 1.0]) };
            *previous = fitted;
        }
        let right = self.coded.0 > self.logical.0 && fitted.x + fitted.width == self.logical.0;
        let bottom = self.coded.1 > self.logical.1 && fitted.y + fitted.height == self.logical.1;
        for row in 0..=u32::from(bottom) {
            for col in 0..=u32::from(right) {
                let region = D3D11_BOX {
                    left: col * (fitted.width - 1),
                    top: row * (fitted.height - 1),
                    front: 0,
                    right: fitted.width,
                    bottom: fitted.height,
                    back: 1,
                };
                unsafe {
                    context.CopySubresourceRegion(
                        canvas.raw(),
                        0,
                        fitted.x + col * fitted.width,
                        fitted.y + row * fitted.height,
                        0,
                        rgb.raw(),
                        0,
                        Some(&region),
                    );
                }
            }
        }
        self.device.check().map_err(gpu_error)?;
        Ok(canvas.clone())
    }

    #[cfg(test)]
    pub fn native_size(&self) -> Option<(u32, u32)> {
        self.native.as_ref().map(Texture::dimensions)
    }

    #[cfg(test)]
    pub fn scaler_views(&self) -> Option<usize> {
        self.scaler.as_ref().map(AreaScaler::cached_view_count)
    }

    #[cfg(test)]
    pub fn crop_views(&self) -> (usize, bool) {
        self.crop.as_ref().unwrap().cached_views()
    }
}
