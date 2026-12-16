#include "wgc_interop.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <winrt/base.h>

namespace {
class TestFactory;
using CaptureItem = ABI::Windows::Graphics::Capture::IGraphicsCaptureItem;
using ClosedHandler =
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable;

class TestItem final : public CaptureItem {
  public:
    explicit TestItem(TestFactory* factory);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override;
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++m_references;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG references = --m_references;
        if (!references)
            delete this;
        return references;
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG*, IID**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE get_DisplayName(HSTRING*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE get_Size(ABI::Windows::Graphics::SizeInt32*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE add_Closed(ClosedHandler* handler,
                                         EventRegistrationToken* token) override {
        for (auto& listener : m_closed) {
            if (!listener.handler) {
                listener.handler.copy_from(handler);
                listener.token = ++m_nextToken;
                token->value = listener.token;
                return S_OK;
            }
        }
        return E_UNEXPECTED;
    }
    HRESULT STDMETHODCALLTYPE remove_Closed(EventRegistrationToken token) override {
        for (auto& listener : m_closed) {
            if (listener.handler && listener.token == token.value) {
                listener.handler = nullptr;
                return S_OK;
            }
        }
        return E_INVALIDARG;
    }
    HRESULT close() {
        HRESULT result = S_FALSE;
        for (const auto& listener : m_closed) {
            if (listener.handler) {
                result = listener.handler->Invoke(nullptr, nullptr);
                if (FAILED(result))
                    return result;
            }
        }
        return result;
    }

  private:
    ~TestItem();
    std::atomic<ULONG> m_references{1};
    TestFactory* m_factory;
    struct Listener {
        std::int64_t token = 0;
        winrt::com_ptr<ClosedHandler> handler;
    };
    // One passive listener and one listener for the current worker.
    std::array<Listener, 2> m_closed{};
    std::int64_t m_nextToken = 0;
};

class TestFactory final : public IGraphicsCaptureItemInterop {
  public:
    explicit TestFactory(int behavior) : m_behavior(behavior) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        *result = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IGraphicsCaptureItemInterop))
            return E_NOINTERFACE;
        *result = this;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++m_references;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG references = --m_references;
        if (!references)
            delete this;
        return references;
    }
    HRESULT STDMETHODCALLTYPE CreateForMonitor(HMONITOR monitor, REFIID iid,
                                               void** result) override {
        return create(reinterpret_cast<std::uintptr_t>(monitor), iid, result);
    }
    HRESULT STDMETHODCALLTYPE CreateForWindow(HWND window, REFIID iid, void** result) override {
        return create(reinterpret_cast<std::uintptr_t>(window), iid, result);
    }
    std::atomic<unsigned> liveItems{0};

  private:
    HRESULT create(std::uintptr_t handle, REFIID iid, void** result) {
        *result = nullptr;
        if (handle != 0x10003 ||
            iid != __uuidof(ABI::Windows::Graphics::Capture::IGraphicsCaptureItem))
            return E_INVALIDARG;
        switch (m_behavior) {
        case 0:
            *result = new TestItem(this);
            return S_OK;
        case 1:
            return E_ACCESSDENIED;
        case 2:
            throw winrt::hresult_error(E_FAIL, L"synthetic WGC server failure");
        case 3:
            throw winrt::hresult_error(static_cast<HRESULT>(0x887A0005),
                                       L"synthetic WGC device loss");
        case 4:
            throw std::runtime_error("synthetic native capture failure");
        case 5:
            throw 42;
        case 6:
            throw std::bad_alloc();
        case 7:
            return S_OK;
        case 8:
            *result = new TestItem(this);
            return E_FAIL;
        case 9:
            *result = new TestItem(this);
            throw winrt::hresult_error(E_FAIL, L"synthetic partial initialization failure");
        default:
            return E_INVALIDARG;
        }
    }
    std::atomic<ULONG> m_references{1};
    int m_behavior;
};

TestItem::TestItem(TestFactory* factory) : m_factory(factory) {
    m_factory->AddRef();
    ++m_factory->liveItems;
}
TestItem::~TestItem() {
    --m_factory->liveItems;
    m_factory->Release();
}
HRESULT TestItem::QueryInterface(REFIID iid, void** result) {
    *result = nullptr;
    if (iid != __uuidof(IUnknown) && iid != __uuidof(IInspectable) && iid != __uuidof(CaptureItem))
        return E_NOINTERFACE;
    *result = this;
    AddRef();
    return S_OK;
}
} // namespace

extern "C" HRESULT snow_capture_wgc_test_close_item(CaptureItem* item) noexcept {
    return static_cast<TestItem*>(item)->close();
}

extern "C" IGraphicsCaptureItemInterop* snow_capture_wgc_test_factory(int behavior) noexcept {
    return new (std::nothrow) TestFactory(behavior);
}

extern "C" unsigned
snow_capture_wgc_test_live_items(IGraphicsCaptureItemInterop* factory) noexcept {
    return static_cast<TestFactory*>(factory)->liveItems;
}
