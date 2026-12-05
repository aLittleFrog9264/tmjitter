import ctypes, ctypes.wintypes as wt, time
u=ctypes.windll.user32
try: u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
except Exception: pass
tm=854248; pid=22180
r=wt.RECT(); u.GetWindowRect(tm,ctypes.byref(r))
W,H=r.right-r.left, r.bottom-r.top

def tips():
    out=[]
    PROC=ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def cb(h,l):
        b=ctypes.create_unicode_buffer(64); u.GetClassNameW(h,b,64)
        if b.value=="tooltips_class32" and u.IsWindowVisible(h):
            p=wt.DWORD(); u.GetWindowThreadProcessId(h,ctypes.byref(p))
            if p.value==pid: out.append(h)
        return True
    u.EnumWindows(PROC(cb),0)
    return out

def probe(label, px, py):
    u.SetCursorPos(200,800); time.sleep(0.8)
    u.SetCursorPos(px,py)
    t0=time.time(); got=None
    while time.time()-t0 < 3.0:
        if tips(): got=time.time()-t0; break
        time.sleep(0.1)
    print(f"{label:22s} ({px},{py}) -> {'出现 '+format(got,'.1f')+'s' if got else '无'}")
    if got: 
        u.SetCursorPos(200,800); time.sleep(1.2)

probe("皮肤左边缘无文字处", r.left+3, r.top+30)
probe("CPU/内存 间隙", r.left+int(W*0.55), r.top+H//2)
probe("上传下载数字上", r.left+40, r.top+H//2)
probe("延迟块(我们覆盖)", r.left+int(W*0.86), r.top+H//2)
probe("最右下角", r.right-4, r.bottom-4)
