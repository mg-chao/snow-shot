//! Fullscreen passes use typed SDR views and release all resource bindings after drawing.
use super::{Result, gpu_error};
use snow_d3d11::{SharedDevice, Texture};
use snow_media::geometry::PixelRect;
use windows::Win32::Graphics::Direct3D::{D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, ID3DBlob};
use windows::Win32::Graphics::Direct3D11::*;
use windows::Win32::Graphics::Dxgi::Common::*;
use windows::core::PCSTR;

#[derive(Clone)]
pub(crate) struct Graphics {
    pub device: SharedDevice,
    vertex: ID3D11VertexShader,
}

impl Graphics {
    pub fn new(device: &SharedDevice) -> Result<Self> {
        let code = compile(include_str!("fullscreen.hlsl"), c"vertex", c"vs_5_0")?;
        let mut vertex = None;
        unsafe {
            device
                .device()
                .CreateVertexShader(bytecode(&code), None, Some(&mut vertex))
        }
        .map_err(gpu_error)?;
        Ok(Self {
            device: device.clone(),
            vertex: vertex.ok_or_else(|| gpu_error("missing recording vertex shader"))?,
        })
    }

    // Callers hold the shared immediate-context lock across all passes.
    pub fn draw<const N: usize>(
        &self,
        pixel: &ID3D11PixelShader,
        sources: [Option<ID3D11ShaderResourceView>; N],
        constants: Option<ID3D11Buffer>,
        target: ID3D11RenderTargetView,
        viewport: PixelRect,
    ) {
        let context = self.device.context();
        unsafe {
            context.IASetInputLayout(None);
            context.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context.VSSetShader(&self.vertex, None);
            context.HSSetShader(None, None);
            context.DSSetShader(None, None);
            context.GSSetShader(None, None);
            context.PSSetShader(pixel, None);
            context.PSSetConstantBuffers(0, Some(&[constants]));
            context.PSSetShaderResources(0, Some(&sources));
            context.RSSetState(None);
            context.RSSetViewports(Some(&[D3D11_VIEWPORT {
                TopLeftX: viewport.x as f32,
                TopLeftY: viewport.y as f32,
                Width: viewport.width as f32,
                Height: viewport.height as f32,
                MaxDepth: 1.0,
                ..Default::default()
            }]));
            context.OMSetBlendState(None, None, u32::MAX);
            context.OMSetDepthStencilState(None, 0);
            context.OMSetRenderTargets(Some(&[Some(target)]), None);
            context.Draw(3, 0);
            context.PSSetShaderResources(0, Some(&[const { None }; N]));
            context.OMSetRenderTargets(None, None);
            context.PSSetConstantBuffers(0, Some(&[None]));
            context.PSSetShader(None, None);
            context.VSSetShader(None, None);
        }
    }
}

pub(crate) fn input_view(texture: &Texture) -> Result<ID3D11ShaderResourceView> {
    if !matches!(
        texture.desc().Format,
        DXGI_FORMAT_R8G8B8A8_UNORM | DXGI_FORMAT_B8G8R8A8_UNORM | DXGI_FORMAT_B8G8R8X8_UNORM
    ) {
        return Err(gpu_error("expected an 8-bit SDR recording texture"));
    }
    let mut view = None;
    unsafe {
        texture
            .device()
            .device()
            .CreateShaderResourceView(texture.raw(), None, Some(&mut view))
    }
    .map_err(gpu_error)?;
    view.ok_or_else(|| gpu_error("missing RGB input view"))
}

pub(crate) fn pixel_shader(
    device: &SharedDevice,
    source: &str,
    entry: &std::ffi::CStr,
) -> Result<ID3D11PixelShader> {
    let code = compile(source, entry, c"ps_5_0")?;
    let mut shader = None;
    unsafe {
        device
            .device()
            .CreatePixelShader(bytecode(&code), None, Some(&mut shader))
    }
    .map_err(gpu_error)?;
    shader.ok_or_else(|| gpu_error("missing recording pixel shader"))
}

pub(super) fn bytecode(blob: &ID3DBlob) -> &[u8] {
    unsafe { std::slice::from_raw_parts(blob.GetBufferPointer().cast(), blob.GetBufferSize()) }
}

pub(super) fn compile(
    source: &str,
    entry: &std::ffi::CStr,
    profile: &std::ffi::CStr,
) -> Result<ID3DBlob> {
    let mut code = None;
    let mut errors = None;
    unsafe {
        windows::Win32::Graphics::Direct3D::Fxc::D3DCompile(
            source.as_ptr().cast(),
            source.len(),
            None,
            None,
            None,
            PCSTR(entry.as_ptr().cast()),
            PCSTR(profile.as_ptr().cast()),
            windows::Win32::Graphics::Direct3D::Fxc::D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &mut code,
            Some(&mut errors),
        )
    }
    .map_err(|error| {
        let message = errors
            .as_ref()
            .map(|blob| String::from_utf8_lossy(bytecode(blob)));
        gpu_error(format!(
            "compile recording shader {entry:?}: {error:#}, {message:?}"
        ))
    })?;
    code.ok_or_else(|| gpu_error("missing recording shader bytecode"))
}

pub(crate) fn render_target(texture: &Texture) -> Result<ID3D11RenderTargetView> {
    let mut view = None;
    unsafe {
        texture
            .device()
            .device()
            .CreateRenderTargetView(texture.raw(), None, Some(&mut view))
    }
    .map_err(gpu_error)?;
    view.ok_or_else(|| gpu_error("missing recording render target"))
}
