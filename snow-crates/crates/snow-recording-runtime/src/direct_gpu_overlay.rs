//! Live effects in CPU draw order, with at most one full-size draw per frame.
use super::*;
use crate::gpu::shader::{Graphics, input_view, pixel_shader, render_target};

pub(super) struct Highlight {
    pub center: (i32, i32),
    pub color: [u8; 4],
    pub radius: u32,
}

#[derive(Default)]
pub(super) struct Overlays {
    pub desktop: Option<DesktopRevision>,
    pub webcam: Option<(ID3D11ShaderResourceView, (u32, u32, u32))>,
    pub highlight: Option<Highlight>,
    pub mouse: Option<ID3D11ShaderResourceView>,
    pub cursor: Option<(AttachedCursorSample, CursorShape)>,
    pub keyboard: Option<ID3D11ShaderResourceView>,
}

impl Overlays {
    fn is_empty(&self) -> bool {
        self.webcam.is_none()
            && self.highlight.is_none()
            && self.mouse.is_none()
            && self.cursor.is_none()
            && self.keyboard.is_none()
    }
}

// Match the six 16-byte registers in recording_cursor.hlsl.
#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq)]
struct Parameters {
    content_start: [i32; 2],
    content_end: [i32; 2],
    cursor_origin: [i32; 2],
    cursor_size: [i32; 2],
    shape_size: [i32; 2],
    masked: u32,
    highlight_radius: u32,
    highlight_center: [i32; 2],
    webcam_origin: [i32; 2],
    highlight_color: [u32; 4],
    webcam_side: u32,
    has_mouse: u32,
    has_keyboard: u32,
    reserved: u32,
}

const _: () = assert!(size_of::<Parameters>() == 96);

pub(super) struct OverlayRenderer {
    graphics: Graphics,
    shader: ID3D11PixelShader,
    constants: ID3D11Buffer,
    cursor: Option<(u64, ID3D11ShaderResourceView)>,
    target: Option<(Texture, ID3D11RenderTargetView)>,
    // Never retain a capture texture. Only the private output texture is reused.
    previous: Option<(DesktopRevision, Parameters, Option<u64>)>,
    #[cfg(test)]
    pub(super) last_viewport: PixelRect,
}

impl OverlayRenderer {
    pub(super) fn new(graphics: Graphics) -> Result<Self> {
        let device = &graphics.device;
        let shader = pixel_shader(device, include_str!("recording_cursor.hlsl"), c"pixel")?;
        let mut constants = None;
        unsafe {
            device.device().CreateBuffer(
                &D3D11_BUFFER_DESC {
                    ByteWidth: size_of::<Parameters>() as u32,
                    Usage: D3D11_USAGE_DEFAULT,
                    BindFlags: D3D11_BIND_CONSTANT_BUFFER.0 as u32,
                    ..Default::default()
                },
                None,
                Some(&mut constants),
            )
        }
        .map_err(gpu_error)?;
        Ok(Self {
            graphics,
            shader,
            constants: constants.ok_or_else(|| gpu_error("missing overlay constants"))?,
            cursor: None,
            target: None,
            previous: None,
            #[cfg(test)]
            last_viewport: PixelRect::default(),
        })
    }

    fn upload_cursor(&mut self, shape: &CursorShape) -> Result<u64> {
        let id = shape.shape_id.get();
        if self.cursor.as_ref().is_some_and(|(last, _)| *last == id) {
            return Ok(0);
        }
        if shape.shape_rgba.len() != shape.width as usize * shape.height as usize * 4 {
            return Err(gpu_error("invalid cursor shape"));
        }
        let device = &self.graphics.device;
        let texture = device
            .texture(
                shape.width,
                shape.height,
                DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D11_BIND_SHADER_RESOURCE.0 as u32,
            )
            .map_err(gpu_error)?;
        unsafe {
            device.context().UpdateSubresource(
                texture.raw(),
                0,
                None,
                shape.shape_rgba.as_ptr().cast(),
                shape.width * 4,
                0,
            );
        }
        self.cursor = Some((id, input_view(&texture)?));
        Ok(shape.shape_rgba.len() as u64)
    }

    /// Called under the same context lock as uploads and NV12 output.
    pub(super) fn compose(
        &mut self,
        background: Texture,
        content: PixelRect,
        source_size: (u32, u32),
        overlays: Overlays,
    ) -> Result<(Texture, u64)> {
        let previous = self.previous.take();
        if overlays.is_empty() {
            return Ok((background, 0));
        }
        let mut params = Parameters {
            content_start: [content.x as i32, content.y as i32],
            content_end: [
                (content.x + content.width) as i32,
                (content.y + content.height) as i32,
            ],
            has_mouse: u32::from(overlays.mouse.is_some()),
            has_keyboard: u32::from(overlays.keyboard.is_some()),
            ..Default::default()
        };
        let webcam = overlays.webcam.map(|(view, (x, y, side))| {
            params.webcam_origin = [x as i32, y as i32];
            params.webcam_side = side;
            view
        });
        if let Some(highlight) = overlays.highlight {
            params.highlight_radius = highlight.radius;
            params.highlight_center = [
                (content.x as i32).saturating_add(highlight.center.0),
                (content.y as i32).saturating_add(highlight.center.1),
            ];
            params.highlight_color = highlight.color.map(u32::from);
        }

        let mut uploaded = 0;
        let mut cursor_view = None;
        let mut cursor_id = None;
        if let Some((cursor, shape)) = overlays.cursor {
            cursor_id = Some(shape.shape_id.get());
            uploaded = self.upload_cursor(&shape)?;
            cursor_view = Some(self.cursor.as_ref().unwrap().1.clone());
            let (x, width) = scaled_cursor_axis(
                cursor.x,
                shape.hotspot_x,
                shape.width,
                source_size.0,
                content.width,
            );
            let (y, height) = scaled_cursor_axis(
                cursor.y,
                shape.hotspot_y,
                shape.height,
                source_size.1,
                content.height,
            );
            params.cursor_origin = [
                x.saturating_add(content.x as i32),
                y.saturating_add(content.y as i32),
            ];
            params.cursor_size = [width as i32, height as i32];
            params.shape_size = [shape.width as i32, shape.height as i32];
            params.masked = u32::from(shape.composition_mode == CursorCompositionMode::MaskedColor);
        }

        let device = &self.graphics.device;
        let size = background.dimensions();
        let allocate = self
            .target
            .as_ref()
            .is_none_or(|(t, _)| t.dimensions() != size);
        if allocate {
            let texture = device
                .texture(
                    size.0,
                    size.1,
                    DXGI_FORMAT_R8G8B8A8_UNORM,
                    (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
                )
                .map_err(gpu_error)?;
            let target = render_target(&texture)?;
            self.target = Some((texture, target));
        }
        let (output, target) = self.target.as_ref().unwrap();
        unsafe {
            device.context().UpdateSubresource(
                &self.constants,
                0,
                None,
                std::ptr::from_ref(&params).cast(),
                0,
                0,
            );
        }
        // Only the pixels inside the fixed camera bounds can differ when the
        // desktop and all pointer parameters match. The shader still samples
        // the clean desktop and applies the cursor and highlight in order.
        let current = overlays
            .desktop
            .filter(|_| webcam.is_some() && overlays.mouse.is_none() && overlays.keyboard.is_none())
            .map(|desktop| (desktop, params, cursor_id));
        let viewport = if !allocate && current.is_some() && previous == current {
            PixelRect {
                x: params.webcam_origin[0] as u32,
                y: params.webcam_origin[1] as u32,
                width: params.webcam_side,
                height: params.webcam_side,
            }
        } else {
            PixelRect::from_size(size)
        };
        #[cfg(test)]
        {
            self.last_viewport = viewport;
        }
        self.graphics.draw(
            &self.shader,
            [
                Some(input_view(&background)?),
                webcam,
                overlays.mouse,
                cursor_view,
                overlays.keyboard,
            ],
            Some(self.constants.clone()),
            target.clone(),
            viewport,
        );
        device.check().map_err(gpu_error)?;
        self.previous = current;
        Ok((output.clone(), uploaded))
    }

    #[cfg(test)]
    pub(super) fn has_target(&self) -> bool {
        self.target.is_some()
    }
}
