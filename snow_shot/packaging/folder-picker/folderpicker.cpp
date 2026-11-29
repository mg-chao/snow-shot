#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace {

using Microsoft::WRL::ComPtr;

// Control IDs on the built-in NSIS directory page.
constexpr int browseId = 1001;
constexpr int directoryEditId = 1019;
constexpr UINT_PTR pickerSubclassId = 1;

struct PickerOptions {
    std::wstring directoryName;
    std::wstring title;
    int stringCapacity;
};

// Unicode NSIS plug-in stack entries are allocated with GlobalAlloc.
struct NsisStackEntry {
    NsisStackEntry* next;
    wchar_t text[1];
};

std::wstring popString(NsisStackEntry*& top) {
    auto* entry = top;
    top = entry->next;
    std::wstring value(entry->text);
    GlobalFree(entry);
    return value;
}

void setInitialFolder(IFileDialog& dialog, const wchar_t* currentPath) {
    ComPtr<IShellItem> folder;
    const DWORD attributes = GetFileAttributesW(currentPath);
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
        SUCCEEDED(SHCreateItemFromParsingName(currentPath, nullptr, IID_PPV_ARGS(&folder))) &&
        SUCCEEDED(dialog.SetFolder(folder.Get()))) {
        return;
    }

    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_ComputerFolder, KF_FLAG_DEFAULT, nullptr,
                                       IID_PPV_ARGS(folder.ReleaseAndGetAddressOf())))) {
        dialog.SetFolder(folder.Get());
    }
}

HRESULT browseForDirectory(HWND page, HWND edit, PickerOptions options) {
    ComPtr<IFileDialog> dialog;
    HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        return result;
    }

    FILEOPENDIALOGOPTIONS flags{};
    result = dialog->GetOptions(&flags);
    if (SUCCEEDED(result)) {
        result = dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                                    FOS_NOCHANGEDIR | FOS_DONTADDTORECENT);
    }
    if (FAILED(result)) {
        return result;
    }

    dialog->SetTitle(options.title.c_str());
    std::wstring currentPath(static_cast<size_t>(options.stringCapacity), L'\0');
    GetWindowTextW(edit, currentPath.data(), options.stringCapacity);
    setInitialFolder(*dialog.Get(), currentPath.c_str());

    result = dialog->Show(GetParent(page));
    if (FAILED(result)) {
        return result;
    }

    ComPtr<IShellItem> folder;
    PWSTR path = nullptr;
    if (SUCCEEDED(dialog->GetResult(&folder)) &&
        SUCCEEDED(folder->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selectedPath(path, CoTaskMemFree);
        std::filesystem::path destination(selectedPath.get());
        // Match NSIS: choosing a parent appends the product directory, while
        // choosing the product directory itself uses it directly.
        if (CompareStringOrdinal(destination.filename().c_str(), -1, options.directoryName.c_str(),
                                 -1, TRUE) != CSTR_EQUAL) {
            destination /= options.directoryName;
        }
        if (destination.native().size() < static_cast<size_t>(options.stringCapacity)) {
            SetWindowTextW(edit, destination.c_str());
        }
    }
    return S_OK;
}

LRESULT CALLBACK directoryPageProc(HWND page, UINT message, WPARAM wParam, LPARAM lParam,
                                   UINT_PTR subclassId, DWORD_PTR data) {
    auto* options = reinterpret_cast<PickerOptions*>(data);
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(page, directoryPageProc, subclassId);
        delete options;
    } else if (message == WM_COMMAND && LOWORD(wParam) == browseId &&
               HIWORD(wParam) == BN_CLICKED) {
        if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            const HRESULT result =
                browseForDirectory(page, GetDlgItem(page, directoryEditId), *options);
            CoUninitialize();
            if (SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
                return TRUE;
            }
        }
        // Let NSIS handle Browse if Windows could not show the common item dialog.
    }
    return DefSubclassProc(page, message, wParam, lParam);
}

} // namespace

extern "C" __declspec(dllexport) void __cdecl Attach(HWND wizard, int stringCapacity, wchar_t*,
                                                     NsisStackEntry** stack, void*) {
    auto directoryName = popString(*stack);
    auto title = popString(*stack);
    const HWND page = FindWindowExW(wizard, nullptr, L"#32770", nullptr);
    if (!GetDlgItem(page, browseId) || !GetDlgItem(page, directoryEditId)) {
        return;
    }

    auto options =
        std::make_unique<PickerOptions>(std::move(directoryName), std::move(title), stringCapacity);
    if (SetWindowSubclass(page, directoryPageProc, pickerSubclassId,
                          reinterpret_cast<DWORD_PTR>(options.get()))) {
        options.release();
    }
}
