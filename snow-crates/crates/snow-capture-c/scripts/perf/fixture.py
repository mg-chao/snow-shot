"""Keep a stationary, non-activating raster visible for native screenshot trials."""

import ctypes
import itertools
import json
import pathlib
import sys
import tempfile
from ctypes import wintypes


def publish_ready_file(ready_file, details):
    output = tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=ready_file.parent,
                                         prefix=f".{ready_file.name}.", delete=False)
    temporary = pathlib.Path(output.name)
    try:
        with output:
            json.dump(details, output)
        temporary.replace(ready_file)
    finally:
        temporary.unlink(missing_ok=True)


def main():
    import tkinter as tk

    user = ctypes.WinDLL("user32", use_last_error=True)
    user.SetProcessDpiAwarenessContext.argtypes = [wintypes.HANDLE]
    user.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    user.GetAncestor.argtypes = [wintypes.HWND, wintypes.UINT]
    user.GetAncestor.restype = wintypes.HWND
    user.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    user.ClientToScreen.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.POINT)]
    user.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
    user.SetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int, ctypes.c_long]
    user.SetWindowPos.argtypes = [
        wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.c_int, wintypes.UINT,
    ]

    ready_file = pathlib.Path(sys.argv[1])
    stop_file = pathlib.Path(sys.argv[2])
    width, height = 1188, 672
    x, y = 84, 98
    colors = ["#d32540", "#269b57", "#285bd4", "#d7ad38"]
    root = tk.Tk()
    root.withdraw()
    root.overrideredirect(True)
    root.attributes("-toolwindow", True)
    root.geometry(f"{width}x{height}+{x}+{y}")
    root.title("Capture performance pixel fixture")
    canvas = tk.Canvas(root, width=width, height=height, highlightthickness=0, bd=0)
    canvas.pack()
    for i, color in enumerate(colors):
        left, top = (i % 2) * width // 2, (i // 2) * height // 2
        canvas.create_rectangle(left, top, left + width // 2, top + height // 2,
                                fill=color, width=0)
    root.update_idletasks()
    hwnd = user.GetAncestor(root.winfo_id(), 2)
    user.SetWindowLongW(hwnd, -20, user.GetWindowLongW(hwnd, -20) | 0x08000000)
    root.deiconify()
    user.SetWindowPos(hwnd, ctypes.c_void_p(-1), 0, 0, 0, 0, 0x0013)
    root.update()
    origin = wintypes.POINT()
    bounds = wintypes.RECT()
    if not (user.ClientToScreen(hwnd, ctypes.byref(origin))
            and user.GetClientRect(hwnd, ctypes.byref(bounds))):
        raise ctypes.WinError(ctypes.get_last_error())
    publish_ready_file(ready_file, {
        "handle": hwnd, "x": origin.x, "y": origin.y, "width": bounds.right,
        "height": bounds.bottom, "colors": colors, "primary_width": user.GetSystemMetrics(0),
        "primary_height": user.GetSystemMetrics(1),
    })

    def check_stop():
        if stop_file.exists():
            root.destroy()
        else:
            root.after(200, check_stop)

    root.after(200, check_stop)
    if "--motion" in sys.argv[3:]:
        pulse_colors = itertools.cycle(("#202020", "#dedede"))
        pulse = canvas.create_rectangle(542, 288, 646, 384, fill=next(pulse_colors), width=0)

        def animate():
            canvas.itemconfigure(pulse, fill=next(pulse_colors))
            root.after(24, animate)

        root.after(24, animate)
    root.mainloop()


if __name__ == "__main__":
    main()
