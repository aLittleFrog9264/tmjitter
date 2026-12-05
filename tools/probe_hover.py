import ctypes, ctypes.wintypes as wt, time
u=ctypes.windll.user32
try: u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
except Exception: pass
from PIL import ImageGrab

def scan():
    d={}; w=u.GetTopWindow(None); n=0
    while w and n<400:
        b=ctypes.create_unicode_buffer(96); u.GetClassNameW(w,b,96)
        t=ctypes.create_unicode_buffer(96); u.GetWindowTextW(w,t,96)
        r=wt.RECT(); u.GetWindowRect(w,ctypes.byref(r))
        pid=wt.DWORD(); u.GetWindowThreadProcessId(w,ctypes.byref(pid))
        d.setdefault('all',[]).append((n,w,b.value,t.value[:20],(r.left,r.top,r.right,r.bottom),bool(u.IsWindowVisible(w)),pid.value))
        w=u.GetWindow(w,2); n+=1
    return d['all']

def dump(label):
    print("=== "+label+" ===")
    for n,w,cls,title,rect,vis,pid in scan():
        if cls.startswith("TrafficMonitor") or cls in ("TMGraphOverlay","tooltips_class32") or pid==pid_ov:
            print(f"  idx={n:3d} {hex(w)} {cls!r:24s} {title!r:20s} vis={vis} rect={rect}")

# 找皮肤
skin=None
for n,w,cls,title,rect,vis,pid in scan():
    if cls.startswith("TrafficMonitor") and vis and rect[2]-rect[0]>40:
        skin=(w,rect,pid); break
print("skin",hex(skin[0]),skin[1])
pid_ov=None
for n,w,cls,title,rect,vis,pid in scan():
    if cls=="TMGraphOverlay": pid_ov=pid; break

u.SetCursorPos(200,600); time.sleep(1.0)
dump("idle")
L,T,R,B=skin[1]
ImageGrab.grab(bbox=(L-5,T-8,R+5,B+5), all_screens=True).save("docs/p_idle.png")

u.SetCursorPos(L+60, T+15); time.sleep(1.3)
dump("hover")
ImageGrab.grab(bbox=(L-60,T-120,R+10,B+5), all_screens=True).save("docs/p_hover.png")
u.SetCursorPos(200,600)
