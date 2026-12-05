import ctypes, ctypes.wintypes as wt
u=ctypes.windll.user32
try: u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
except Exception: pass

rows=[]
PROC=ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
def cb(h,l):
    b=ctypes.create_unicode_buffer(256); u.GetClassNameW(h,b,256)
    t=ctypes.create_unicode_buffer(256); u.GetWindowTextW(h,t,256)
    if b.value.startswith("TrafficMonitor") or b.value=="TMGraphOverlay" or t.value.startswith("TMGraph"):
        r=wt.RECT(); u.GetWindowRect(h,ctypes.byref(r))
        pid=wt.DWORD(); u.GetWindowThreadProcessId(h,ctypes.byref(pid))
        rows.append((h,b.value,t.value,r.left,r.top,r.right,r.bottom,bool(u.IsWindowVisible(h)),pid.value,hex(u.GetWindowLongW(h,-20))))
    return True
u.EnumWindows(PROC(cb),0)
for r in rows: print(r)
