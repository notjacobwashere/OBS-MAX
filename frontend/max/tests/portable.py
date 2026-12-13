"""Test the shipping launcher and native window from a fresh copy."""
import argparse, ctypes as c, ctypes.wintypes as w, hashlib, os, subprocess, shutil, time, json
from pathlib import Path
from runtime import registered, prepare, capture, collect, check_color, RED, BLUE, validate_devices
from shared import mock_library
import winreg
u = c.WinDLL("user32",use_last_error=True)
g = c.WinDLL("gdi32",use_last_error=True)
k = c.WinDLL("kernel32",use_last_error=True)
u.SetProcessDpiAwarenessContext(c.c_void_p(-4))
for lib, name in [(k,"OpenProcess"),(u,"GetDC"),(g,"CreateCompatibleDC"),(g,"CreateCompatibleBitmap"),
                  (g,"SelectObject"),(u,"ChildWindowFromPointEx")]:
    getattr(lib,name).restype=c.c_void_p
def target_window(exe):
    found=[]
    @c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
    def visit(hwnd,_):
        hwnd=w.HWND(hwnd)
        if not u.IsWindowVisible(hwnd):
            return True
        title=c.create_unicode_buffer(512)
        u.GetWindowTextW(hwnd,title,512)
        if not title.value.startswith("OBS MAX "):
            return True
        pid=w.DWORD()
        u.GetWindowThreadProcessId(hwnd,c.byref(pid))
        process=w.HANDLE(k.OpenProcess(0x1000,False,pid.value))
        if not process: return True
        name=c.create_unicode_buffer(32768)
        count=w.DWORD(len(name))
        if k.QueryFullProcessImageNameW(process,0,name,c.byref(count)) and Path(name.value)==exe:
            found.append((hwnd,pid.value,title.value))
        k.CloseHandle(process)
        return True
    u.EnumWindows(visit,0)
    return found

def snap(hwnd,path,ffmpeg):
    rect=w.RECT()
    assert u.GetClientRect(hwnd,c.byref(rect))
    x,y = rect.right,rect.bottom
    print("Size",x,y,flush=True)
    dc=w.HDC(u.GetDC(hwnd))
    buf=w.HDC(g.CreateCompatibleDC(dc))
    bm=w.HANDLE(g.CreateCompatibleBitmap(dc,x,y))
    old=w.HANDLE(g.SelectObject(buf,bm))
    assert u.PrintWindow(hwnd,buf,3)
    g.SelectObject(buf,old)
    info=(c.c_long * 12)(40,x,-y,0x200001,0,x*y*4,0,0,0,0)
    raw=c.create_string_buffer(x*y*4)
    assert g.GetDIBits(buf,bm,0,y,raw,c.byref(info),0)==y
    g.DeleteObject(bm)
    g.DeleteDC(buf)
    u.ReleaseDC(hwnd,dc)
    subprocess.run([ffmpeg,"-nostdin","-hide_banner","-loglevel","error","-f","rawvideo","-pix_fmt","bgr0",
                    "-s",f"{x}x{y}","-i","pipe:0","-frames:v","1","-y",str(path)],input=raw.raw,timeout=10,check=True)

def click(hwnd,x,y):
    # Target only child windows inside our exact disposable process.
    pt=w.POINT(x,y)
    for _ in range(20):
        child=u.ChildWindowFromPointEx(hwnd,pt,7)
        if not child or child==hwnd.value: break
        child=w.HWND(child)
        u.MapWindowPoints(hwnd,child,c.byref(pt),1)
        hwnd=child
    pos=pt.x + (pt.y<<16)
    for msg,key in [(0x200,0),(0x201,1),(0x202,0)]:
        u.PostMessageW(hwnd,msg,key,pos)
        time.sleep(.08)

def run(args):
    package = args.package.resolve()
    dest = args.destination.resolve()
    if args.fixture:
        prepare(dest,package)
        shutil.copy2(package/"OBS MAX.exe",dest)
    else:
        assert not (package/"config").exists()
        shutil.copytree(package,dest)
    exe=dest/"bin/64bit/obs-max.exe"
    assert exe.read_bytes()==(package/"bin/64bit/obs-max.exe").read_bytes()
    pre=registered()
    assert not pre, "Run the production launcher test on an account without existing MAX devices"
    roaming=dest/"fixture/roaming"
    roaming.mkdir(parents=True,exist_ok=True)
    (dest/"fixture/obs-max-test.flag").touch()
    flags=["--multi","--only-bundled-plugins","--disable-missing-files-check"]
    if args.library:
        assert not args.fixture
        studio, profiles, scenes, local = mock_library(dest)
        (local/"user.ini").unlink()
        assert (roaming/"obs-max-test.flag").exists() and (roaming/"obs-studio/user.ini").exists()
    else:
        flags.append("--max-isolated")
    launcher=subprocess.run([str(dest/"OBS MAX.exe"),*flags],env={**os.environ, "APPDATA":str(roaming)},
                            cwd=dest.parent,timeout=10)
    assert not launcher.returncode
    cfg=dest/"config/obs-studio"
    for _ in range(400):
        windows=target_window(exe)
        if windows and (cfg/"obs-max.json").exists(): break
        time.sleep(.2)
    assert windows, "No OBS MAX main window"
    hwnd,pid,title=windows[0]
    # A closed main window can precede OBS cleanup and the final log write.
    # Retain a handle to the exact disposable process through its exit.
    process=w.HANDLE(k.OpenProcess(0x100000|0x1000,False,pid))
    print("Launched",pid,title,flush=True)
    try:
        time.sleep(1.5)
        assert (cfg/"obs-max.json").exists()
        assert len(registered()-pre)==12
        assert "OBS MAX Beta 1" in title,title
        doc = json.loads((cfg/"obs-max.json").read_text(encoding="utf8"))
        assert doc["version"] == 3 and len(doc["previews"]) == 1 and "profiles" not in doc
        assert doc["cameraCount"]==3 and doc["keepListed"] is True
        assert doc["previews"][0]["cameraNumber"]==1
        added=registered()-pre
        identities={entry[2] for entry in added}
        assert len(identities)==3
        cameras={}
        for identity in identities:
            with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT,"CLSID\\"+identity,0,winreg.KEY_READ|winreg.KEY_WOW64_64KEY) as key:
                number=winreg.QueryValueEx(key,"OBSMaxCameraNumber")[0]
                assert dest in Path(winreg.QueryValueEx(key,"OBSMaxModule")[0]).parents
                cameras[number]={"clsid":identity,"device":f"OBS MAX Camera {number}"}
        assert set(cameras)=={1,2,3}
        validate_devices({"panels":[cameras[n] for n in (1,2,3)]})
        print("PASS all three numbered Windows cameras in both registry views",flush=True)
        if args.library:
            p=doc["previews"][0]
            assert "OBS Studio library" in title and p["profile"]=="Main" and p["collection"]=="Main",doc
            assert p["scene"]=="Stage" and p["cameraNumber"]==1,p
            clsid=cameras[1]["clsid"]
            for bit in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
                with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, "CLSID\\"+clsid,0,winreg.KEY_READ|bit) as key:
                    assert winreg.QueryValueEx(key,"OBSMaxWidth")[0]==2752
                    assert winreg.QueryValueEx(key,"OBSMaxHeight")[0]==1152
                    assert dest in Path(winreg.QueryValueEx(key,"OBSMaxModule")[0]).parents
            print("PASS shipping launcher read the marked Studio library, matched Main and registered both device views",flush=True)
        else:
            assert "OBS Studio library" not in title
            print("PASS launcher and clean isolated startup",flush=True)
        if args.capture or args.control:
            snap(hwnd,dest/"opened.png",args.ffmpeg)
        for i,cmd in enumerate(args.click):
            click(hwnd,*map(int,cmd.split(",")))
            time.sleep(1)
            snap(hwnd,dest/f"step{i}.png",args.ffmpeg)
        if args.control:
            for n in range(175):
                control=dest/"control.txt"
                if control.is_file():
                    command=control.read_text().strip()
                    control.unlink()
                    if command=="exit": break
                    for item in command.split():
                        if item=="test":
                            for dev,col in [("OBS MAX Camera 1",RED),("OBS MAX Camera 2",RED)]:
                                check_color(collect(capture(args.ffmpeg,dev))[-1],col)
                            print("PASS production dual camera capture",flush=True)
                        else:
                            click(hwnd,*map(int,item.split(",")))
                            time.sleep(.8)
                    snap(hwnd,dest/"current.png",args.ffmpeg)
                    print("Processed",command,flush=True)
                time.sleep(.5)
    finally:
        u.PostMessageW(hwnd,0x10,0,0)
        for _ in range(90):
            if not target_window(exe): break
            time.sleep(.15)
        if process:
            try:
                assert k.WaitForSingleObject(process,30000)==0, "Packaged OBS did not finish shutdown"
                code=w.DWORD()
                assert k.GetExitCodeProcess(process,c.byref(code)) and code.value==0,code.value
            finally:
                k.CloseHandle(process)
        else:
            raise OSError("Could not track the exact test process")
    assert not target_window(exe)
    assert registered()==added
    print("PASS camera numbers persisted with the test application closed",flush=True)
    # Use only the generated layout in the marked disposable test folder.
    # Launch it again with persistence disabled, then check normal removal.
    layout=cfg/"obs-max.json"
    assert (dest/"fixture/obs-max-test.flag").exists() and layout.resolve().is_relative_to(dest)
    doc=json.loads(layout.read_text(encoding="utf8"))
    doc["keepListed"]=False
    layout.write_text(json.dumps(doc),encoding="utf8")
    subprocess.run([str(dest/"OBS MAX.exe"),*flags],env={**os.environ, "APPDATA":str(roaming)},
                   cwd=dest.parent,timeout=10,check=True)
    for _ in range(400):
        windows=target_window(exe)
        if windows: break
        time.sleep(.2)
    assert windows
    hwnd,pid,title=windows[0]
    process=w.HANDLE(k.OpenProcess(0x100000|0x1000,False,pid))
    try:
        time.sleep(2)
        assert registered()==added
        assert json.loads(layout.read_text(encoding="utf8"))["keepListed"] is False
    finally:
        u.PostMessageW(hwnd,0x10,0,0)
        assert process
        try:
            assert k.WaitForSingleObject(process,45000)==0
            code=w.DWORD()
            assert k.GetExitCodeProcess(process,c.byref(code)) and code.value==0
        finally:
            k.CloseHandle(process)
    assert not target_window(exe) and registered()==pre
    print("PASS identical IDs after launch and unpinned exit restored the registry baseline",flush=True)
    logs=list((cfg/"logs").glob("*.txt"))
    log=max(logs,key=lambda p:p.stat().st_mtime_ns).read_text(encoding="utf8",errors="replace")
    assert "Number of memory leaks: 0" in log,log[-350:]
    assert not (package/"config").exists()
    print("PASS close and release check, zero reported OBS memory leaks, app folder untouched")

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("--package",type=Path,required=True)
    p.add_argument("--destination",type=Path,required=True)
    p.add_argument("--ffmpeg",required=True)
    p.add_argument("--fixture",action="store_true")
    p.add_argument("--library",action="store_true")
    p.add_argument("--capture",action="store_true")
    p.add_argument("--click",action="append",default=[])
    p.add_argument("--control",action="store_true")
    run(p.parse_args())
