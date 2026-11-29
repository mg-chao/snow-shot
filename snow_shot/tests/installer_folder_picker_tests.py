import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import sys
import time
import uuid


def winapi(dll, name, result, *arguments):
    function = getattr(dll, name)
    function.argtypes = arguments
    function.restype = result
    return function


def checked(value):
    if not value:
        raise ct.WinError(ct.get_last_error())
    return value


class StartupInfo(ct.Structure):
    _fields_ = [
        ("size", wt.DWORD), ("reserved", wt.LPWSTR), ("desktop", wt.LPWSTR),
        ("title", wt.LPWSTR), ("geometry", wt.DWORD * 7), ("flags", wt.DWORD),
        ("show", wt.WORD), ("reserved_size", wt.WORD), ("reserved_data", ct.c_void_p),
        ("standard_handles", wt.HANDLE * 3),
    ]


class ProcessInfo(ct.Structure):
    _fields_ = [("process", wt.HANDLE), ("thread", wt.HANDLE), ("pid", wt.DWORD),
                ("tid", wt.DWORD)]


user = ct.WinDLL("user32", use_last_error=True)
kernel = ct.WinDLL("kernel32", use_last_error=True)
shell = ct.WinDLL("shell32")
ole = ct.WinDLL("ole32")
get_computer = winapi(shell, "SHGetSpecialFolderLocation", wt.LONG, wt.HWND,
                     ct.c_int, ct.POINTER(ct.c_void_p))
get_shell_name = winapi(shell, "SHGetNameFromIDList", wt.LONG, ct.c_void_p,
                       ct.c_int, ct.POINTER(wt.LPWSTR))
free_task_memory = winapi(ole, "CoTaskMemFree", None, ct.c_void_p)
create_desktop = winapi(user, "CreateDesktopW", wt.HANDLE, wt.LPCWSTR, wt.LPCWSTR,
                       ct.c_void_p, wt.DWORD, wt.DWORD, ct.c_void_p)
close_desktop = winapi(user, "CloseDesktop", wt.BOOL, wt.HANDLE)
create_process = winapi(kernel, "CreateProcessW", wt.BOOL, wt.LPCWSTR, wt.LPWSTR,
                        ct.c_void_p, ct.c_void_p, wt.BOOL, wt.DWORD, ct.c_void_p,
                        wt.LPCWSTR, ct.POINTER(StartupInfo), ct.POINTER(ProcessInfo))
terminate = winapi(kernel, "TerminateProcess", wt.BOOL, wt.HANDLE, wt.UINT)
wait = winapi(kernel, "WaitForSingleObject", wt.DWORD, wt.HANDLE, wt.DWORD)
close_handle = winapi(kernel, "CloseHandle", wt.BOOL, wt.HANDLE)
enum_window = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, ct.c_ssize_t)
enum_desktop = winapi(user, "EnumDesktopWindows", wt.BOOL, wt.HANDLE,
                     enum_window, ct.c_ssize_t)
enum_children = winapi(user, "EnumChildWindows", wt.BOOL, wt.HWND,
                      enum_window, ct.c_ssize_t)
get_pid = winapi(user, "GetWindowThreadProcessId", wt.DWORD, wt.HWND, ct.POINTER(wt.DWORD))
get_owner = winapi(user, "GetWindow", wt.HWND, wt.HWND, wt.UINT)
get_parent = winapi(user, "GetParent", wt.HWND, wt.HWND)
get_control = winapi(user, "GetDlgItem", wt.HWND, wt.HWND, ct.c_int)
get_id = winapi(user, "GetDlgCtrlID", ct.c_int, wt.HWND)
get_class = winapi(user, "GetClassNameW", ct.c_int, wt.HWND, wt.LPWSTR, ct.c_int)
is_window = winapi(user, "IsWindow", wt.BOOL, wt.HWND)
is_visible = winapi(user, "IsWindowVisible", wt.BOOL, wt.HWND)
is_enabled = winapi(user, "IsWindowEnabled", wt.BOOL, wt.HWND)
post = winapi(user, "PostMessageW", wt.BOOL, wt.HWND, wt.UINT, ct.c_size_t, ct.c_ssize_t)
send = winapi(user, "SendMessageTimeoutW", ct.c_ssize_t, wt.HWND, wt.UINT, ct.c_size_t,
              ct.c_ssize_t, wt.UINT, wt.UINT, ct.POINTER(ct.c_size_t))


def computer_name():
    item = ct.c_void_p()
    name = wt.LPWSTR()
    if ole.CoInitialize(None) < 0:
        raise RuntimeError("Could not initialize the Windows shell")
    try:
        if (get_computer(None, 17, ct.byref(item)) < 0  # CSIDL_DRIVES
                or get_shell_name(item, 0, ct.byref(name)) < 0):  # SIGDN_NORMALDISPLAY
            raise RuntimeError("Could not get the localized name for This PC")
        return name.value
    finally:
        free_task_memory(name)
        free_task_memory(item)
        ole.CoUninitialize()


def windows(enumerate_windows, parent):
    handles = []

    @enum_window
    def collect(window, _):
        if is_visible(window):
            handles.append(window)
        return True

    enumerate_windows(parent, collect, 0)
    return handles


def belongs_to(window, expected_pid):
    pid = wt.DWORD()
    get_pid(window, ct.byref(pid))
    return pid.value == expected_pid


def wait_for(condition, description):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        value = condition()
        if value:
            return value
        time.sleep(0.03)
    raise AssertionError(f"Timed out waiting for {description}")


def get_text(window):
    buffer = ct.create_unicode_buffer(1024)
    checked(send(window, 0x000D, len(buffer), ct.addressof(buffer), 2, 2000, None))
    return buffer.value


def set_text(window, value):
    buffer = ct.create_unicode_buffer(value)
    checked(send(window, 0x000C, 0, ct.addressof(buffer), 2, 2000, None))


def click(dialog, button_id):
    button = checked(get_control(dialog, button_id))
    checked(post(dialog, 0x0111, button_id, button))  # WM_COMMAND / BN_CLICKED


def find_edit(wizard):
    return next((window for window in windows(enum_children, wizard)
                 if get_id(window) == 1019), None)


def folder_address(dialog):
    for window in windows(enum_children, dialog):
        if get_id(window) == 1001:
            classname = ct.create_unicode_buffer(64)
            get_class(window, classname, len(classname))
            if classname.value == "ToolbarWindow32":
                return get_text(window)
    return ""


def run(installer, initial_path):
    desktop_name = "SnowShotFolderPickerTest-" + uuid.uuid4().hex
    desktop = checked(create_desktop(desktop_name, None, None, 0, 0x10000000, None))
    startup = StartupInfo(size=ct.sizeof(StartupInfo), desktop="WinSta0\\" + desktop_name)
    child = ProcessInfo()
    try:
        checked(create_process(str(installer), None, None, None, False, 0, None, None,
                               ct.byref(startup), ct.byref(child)))

        def wizard_windows():
            return [window for window in windows(enum_desktop, desktop)
                    if belongs_to(window, child.pid)]

        wizard = wait_for(lambda: next((window for window in wizard_windows()
                                       if get_control(window, 1)), None), "setup wizard")
        click(wizard, 1)
        edit = wait_for(lambda: find_edit(wizard), "directory page")

        def open_picker(location):
            click(get_parent(edit), 1001)
            dialog = wait_for(lambda: next((window for window in wizard_windows()
                                           if get_owner(window, 4) == wizard
                                           and get_control(window, 1152)), None),
                              "modern folder picker owned by the setup wizard")
            wait_for(lambda: folder_address(dialog).casefold().endswith(location.casefold()),
                     f"folder picker address {location}")
            return dialog

        def cancel_picker(dialog, original):
            click(dialog, 2)
            wait_for(lambda: not is_window(dialog), "folder picker to cancel")
            assert get_text(edit) == original

        def select_folder(dialog, folder):
            set_text(checked(get_control(dialog, 1152)), str(folder))
            click(dialog, 1)
            # The first click can navigate to the typed folder before selecting it.
            wait_for(lambda: not is_window(dialog) or folder_address(dialog).endswith(str(folder)),
                     "typed folder to open")
            if is_window(dialog):
                click(dialog, 1)
            wait_for(lambda: not is_window(dialog), "folder picker to return the chosen path")

        computer = computer_name()
        assert get_text(edit) == initial_path
        cancel_picker(open_picker(computer), initial_path)
        set_text(edit, "")
        cancel_picker(open_picker(computer), "")
        assert not is_enabled(get_control(wizard, 1))

        parent = installer.parent / "folder \u5b89 with spaces"
        product = parent / "snowshot"
        product.mkdir(parents=True, exist_ok=True)
        select_folder(open_picker(computer), parent)
        expected = str(parent / "SnowShot")
        wait_for(lambda: get_text(edit) == expected, "product name appended to parent folder")
        assert is_enabled(get_control(wizard, 1))

        set_text(edit, str(parent))
        select_folder(open_picker(parent.name), product)
        wait_for(lambda: get_text(edit) == str(product), "existing product folder without suffix")
        click(wizard, 3)
        wait_for(lambda: not find_edit(wizard), "previous page")
        click(wizard, 1)
        edit = wait_for(lambda: find_edit(wizard), "return to directory page")
        cancel_picker(open_picker(product.name), str(product))
    finally:
        if child.process:
            terminate(child.process, 0)
            wait(child.process, 3000)
            close_handle(child.thread)
            close_handle(child.process)
        close_desktop(desktop)


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve(), sys.argv[2])
