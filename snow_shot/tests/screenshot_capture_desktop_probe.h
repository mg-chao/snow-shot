#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <stdexcept>

namespace capture_startup {

using ProbePoints = std::array<POINT, 4>;
using ProbePixels = std::array<COLORREF, 4>;

struct DesktopFrame {
    std::int64_t presentCounter = 0;
    UINT accumulatedFrames = 0;
    ProbePixels pixels{};
};

inline void requireDesktop(HRESULT result, const char* message) {
    if (FAILED(result))
        throw std::runtime_error(message);
}

inline std::int64_t performanceCounter() {
    LARGE_INTEGER value{};
    if (!QueryPerformanceCounter(&value))
        throw std::runtime_error("QueryPerformanceCounter failed");
    return value.QuadPart;
}

inline double millisecondsBetween(std::int64_t start, std::int64_t end) {
    static const double ticksPerMillisecond = [] {
        LARGE_INTEGER frequency{};
        if (!QueryPerformanceFrequency(&frequency))
            throw std::runtime_error("QueryPerformanceFrequency failed");
        return static_cast<double>(frequency.QuadPart) / 1000.0;
    }();
    return static_cast<double>(end - start) / ticksPerMillisecond;
}

class DesktopProbe final {
  public:
    DesktopProbe(HMONITOR monitor, const ProbePoints& points) : m_points(points) {
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIFactory1> factory;
        requireDesktop(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "could not create DXGI factory");
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT index = 0; factory->EnumAdapters1(index, &adapter) != DXGI_ERROR_NOT_FOUND;
             ++index) {
            if (!adapter)
                break;
            ComPtr<IDXGIOutput> output;
            for (UINT outputIndex = 0;
                 adapter->EnumOutputs(outputIndex, &output) != DXGI_ERROR_NOT_FOUND;
                 ++outputIndex) {
                if (!output)
                    break;
                DXGI_OUTPUT_DESC description{};
                requireDesktop(output->GetDesc(&description), "could not query DXGI output");
                if (description.Monitor == monitor) {
                    initialize(*adapter.Get(), *output.Get(), description);
                    return;
                }
            }
        }
        throw std::runtime_error("selected monitor has no DXGI output");
    }

    DesktopFrame nextFrame(UINT timeoutMilliseconds) {
        using Microsoft::WRL::ComPtr;
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        const HRESULT acquireResult =
            m_duplication->AcquireNextFrame(timeoutMilliseconds, &info, &resource);
        if (acquireResult == DXGI_ERROR_WAIT_TIMEOUT)
            return {};
        requireDesktop(acquireResult, "could not acquire the composed desktop frame");
        // Release the frame even if the readback fails.
        const FrameLease lease{*m_duplication.Get()};
        if (info.LastPresentTime.QuadPart == 0)
            return {};

        ComPtr<ID3D11Texture2D> desktop;
        requireDesktop(resource.As(&desktop), "could not read the desktop frame texture");
        for (UINT index = 0; index < m_points.size(); ++index) {
            const auto x = static_cast<UINT>(m_points[index].x);
            const auto y = static_cast<UINT>(m_points[index].y);
            const D3D11_BOX pixel{x, y, 0, x + 1, y + 1, 1};
            m_context->CopySubresourceRegion(m_staging.Get(), 0, index, 0, 0, desktop.Get(), 0,
                                             &pixel);
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        requireDesktop(m_context->Map(m_staging.Get(), 0, D3D11_MAP_READ, 0, &mapped),
                       "could not map composed desktop pixels");
        DesktopFrame frame{info.LastPresentTime.QuadPart, info.AccumulatedFrames, {}};
        const auto* bgra = static_cast<const std::uint8_t*>(mapped.pData);
        for (std::size_t index = 0; index < frame.pixels.size(); ++index) {
            const auto* pixel = bgra + index * 4;
            frame.pixels[index] = RGB(pixel[2], pixel[1], pixel[0]);
        }
        m_context->Unmap(m_staging.Get(), 0);
        return frame;
    }

  private:
    struct FrameLease {
        IDXGIOutputDuplication& duplication;
        ~FrameLease() {
            duplication.ReleaseFrame();
        }
    };

    void initialize(IDXGIAdapter1& adapter, IDXGIOutput& output,
                    const DXGI_OUTPUT_DESC& description) {
        using Microsoft::WRL::ComPtr;
        ComPtr<ID3D11Device> device;
        requireDesktop(D3D11CreateDevice(&adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                         D3D11_SDK_VERSION, &device, nullptr, &m_context),
                       "could not create a device for the capture display");
        ComPtr<IDXGIOutput1> output1;
        requireDesktop(output.QueryInterface(IID_PPV_ARGS(&output1)),
                       "desktop output does not support duplication");
        requireDesktop(output1->DuplicateOutput(device.Get(), &m_duplication),
                       "could not duplicate the selected desktop output");
        DXGI_OUTDUPL_DESC duplicationDescription{};
        m_duplication->GetDesc(&duplicationDescription);

        const RECT bounds = description.DesktopCoordinates;
        for (POINT& point : m_points) {
            const LONG x = point.x - bounds.left;
            const LONG y = point.y - bounds.top;
            const LONG width = bounds.right - bounds.left;
            const LONG height = bounds.bottom - bounds.top;
            if (x < 0 || y < 0 || x >= width || y >= height)
                throw std::runtime_error("a desktop probe pixel is outside the selected display");
            switch (duplicationDescription.Rotation) {
            case DXGI_MODE_ROTATION_ROTATE90:
                point = {y, width - 1 - x};
                break;
            case DXGI_MODE_ROTATION_ROTATE180:
                point = {width - 1 - x, height - 1 - y};
                break;
            case DXGI_MODE_ROTATION_ROTATE270:
                point = {height - 1 - y, x};
                break;
            default:
                point = {x, y};
                break;
            }
        }
        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = static_cast<UINT>(m_points.size());
        texture.Height = 1;
        texture.MipLevels = 1;
        texture.ArraySize = 1;
        texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        texture.SampleDesc.Count = 1;
        texture.Usage = D3D11_USAGE_STAGING;
        texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        requireDesktop(device->CreateTexture2D(&texture, nullptr, &m_staging),
                       "could not allocate the desktop probe readback");
    }

    ProbePoints m_points;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_duplication;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_staging;
};

} // namespace capture_startup
