import ctypes, ctypes.wintypes as wt
try:
    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
except Exception as e:
    print("dpi ctx fail", e)
from PIL import ImageGrab, Image

u = ctypes.windll.user32
found = []
PROC = ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
def cb(h, l):
    buf = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(h, buf, 256)
    if buf.value.startswith("TrafficMonitor") and u.IsWindowVisible(h):
        r = wt.RECT()
        u.GetWindowRect(h, ctypes.byref(r))
        if r.right - r.left > 40:
            found.append((h, buf.value, r.left, r.top, r.right, r.bottom))
    return True
u.EnumWindows(PROC(cb), 0)
print(found)
for h, cls, l, t, r, b in found:
    w, hh = r - l, b - t
    box = (l, t - hh, r, b)
    im = ImageGrab.grab(bbox=box, all_screens=True)
    im.save("docs/now_full.png")
    im.resize((im.width*3, im.height*3), Image.NEAREST).save("docs/now_zoom3.png")
    print("saved", box, im.size)
