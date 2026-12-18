"""Exercise real Apply and native scene controls, DirectShow clients and native projectors."""
import ctypes
from ctypes import wintypes
import subprocess
import time
import winreg
from runtime import GREEN, RED, BLUE, TEST_LABEL, validate_devices, check_color, capture, collect
from shared import files, mock_library, profile, wait_for
from wide import frame, verify


def queue_version(panel):
    with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, "CLSID\\"+panel["clsid"], 0,
                        winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as key:
        return winreg.QueryValueEx(key, "OBSMaxGeneration")[0]


def edit(app, index, profile_name, collection, scene, size):
    state = app.send("edit", index)
    assert state["editorProfile"] == profile_name and state["main"]["collection"] == collection, state
    assert state["main"]["scene"] == scene, state
    assert not any(p["oldControls"] for p in state["panels"])
    assert (state["editorW"], state["editorH"]) == size, state
    return state


def test_live(app, ffmpeg):
    studio, profiles, scenes, local = mock_library(app.root)
    before = files(studio)
    app.start(shared=True, concurrent=True)
    app.send("duplicate")
    app.send("preview.create", profile="ALL SCREEN")
    for i in range(3):
        s = app.send("camera", i)
        assert s["panels"][i]["active"], s
    s = wait_for(app, lambda x: all(p["frames"] > 4 for p in x["panels"]))
    assert not s["videoLocked"], s
    panels = s["panels"]
    identifiers = [p["clsid"] for p in panels]
    generations = [queue_version(p) for p in panels]
    validate_devices(s)
    # Simulate a receiver which keeps the original resolution's buffer mapped
    # through Apply. Closing this handle is intentionally delayed.
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenFileMappingW.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR)
    kernel.OpenFileMappingW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    handle = kernel.OpenFileMappingW(4, False, "Local\\OBSMax.Camera."+identifiers[0]+"."+str(generations[0]))
    assert handle, ctypes.get_last_error()
    with capture(ffmpeg, TEST_LABEL, 180) as reader:
        try:
            time.sleep(.55)
            s = app.send("video.settings", arg="3440x1440")
            assert (s["outW"], s["outH"]) == (3440, 1440), s
            assert [p["clsid"] for p in s["panels"]] == identifiers, s
            assert all(p["active"] and p["available"] and not p["issue"] for p in s["panels"]), s
            assert all("3440 × 1440 at 60" in p["video"] for p in s["panels"][:2]), s
            assert "2768 × 480 at 60" in s["panels"][2]["video"], s
            assert all(queue_version(panels[i]) != generations[i] for i in [0, 1])
            assert queue_version(panels[2]) == generations[2]
            app.send("setColor", arg=f"{GREEN:x}")
            samples = collect(reader, 180)
            check_color(samples[0], RED)
            check_color(samples[-1], GREEN)
            print("PASS Settings > Video > Apply refreshed two live Main cameras, IDs stable, old client kept receiving",flush=True)
        finally:
            kernel.CloseHandle(handle)
    for i in [0,1]:
        verify(frame(ffmpeg,panels[i]["device"],3440,1440),3440,1440,(3440,1440),(3440,1440),GREEN)
    verify(frame(ffmpeg,panels[2]["device"],2768,480),2768,480,(8304,1440),(8304,1440))
    assert files(studio) == before
    print("PASS native 3440x1440 after Apply. Unrelated 8304 canvas and original files unchanged",flush=True)
    edit(app,2,"ALL SCREEN","ALL SCREEN","Stage",(8304,1440))
    s = edit(app,0,"Main","Main","Stage",(3440,1440))
    assert s["outW"] == 3440 and all(p["active"] for p in s["panels"]), s
    app.send("video.settings",arg="480x360",canvas="1440x1080")
    time.sleep(.45)
    s = app.send()
    for i in (0,1):
        assert "1440 × 1080 canvas" in s["panels"][i]["video"], s
        # Standard OBS anchors relative items at the horizontal center.
        # The blue/yellow edge markers on the old ultrawide canvas are
        # outside the new 4:3 canvas. The centered green source fills it.
        picture=frame(ffmpeg,panels[i]["device"],480,360)
        for y in (8,180,350):
            for x in (8,240,470):
                offset = (480*y+x)*3
                check_color(picture[offset:offset+3],GREEN)
    print("PASS protected edits followed profile across switches, 1440x1080 canvas at 480x360 now live",flush=True)
    # Ordinary OBS changes the active native profile while MAX owns no write lock.
    profile(profiles,"Main","Main",3440,1720,720)
    saved = files(studio)
    s=wait_for(app, lambda x: all("1720 × 720 at 60" in p["video"] for p in x["panels"][:2]))
    assert all(p["active"] for p in s["panels"]), s
    # MAX no longer has an Edit button. The native editor refreshes the
    # externally saved profile when the user switches away and back.
    edit(app,2,"ALL SCREEN","ALL SCREEN","Stage",(8304,1440))
    s=edit(app,1,"Main","Main","Stage",(3440,1440))
    assert s["outW"] == 1720 and s["outH"] == 720, s
    time.sleep(.35)
    verify(frame(ffmpeg,TEST_LABEL,1720,720),1720,720,(3440,1440),(3440,1440),GREEN)
    profile(profiles,"ALL_SCREEN","ALL SCREEN",8304,2076,360)
    saved=files(studio)
    s=wait_for(app, lambda x:"2076 × 360" in x["panels"][2]["video"])
    time.sleep(.3)
    verify(frame(ffmpeg,panels[2]["device"],2076,360),2076,360,(8304,1440),(8304,1440))
    s = wait_for(app, lambda state: all(p["active"] and p["frames"] > 2 for p in state["panels"]))
    assert [p["clsid"] for p in s["panels"]] == identifiers
    assert all(p["active"] and p["frames"] for p in s["panels"])
    app.exit()
    assert files(studio)==saved
    print("PASS external OBS saves override temporary video for both active and inactive profiles. No disk conflicts",flush=True)
    # Also exercise a normal writable editor, including reopening its native INI.
    studio,profiles,scenes,local=mock_library(app.root,custom=True)
    app.start(shared=True)
    app.send("camera")
    app.send("preview.create",profile="Main",height=720)
    app.send("camera",1)
    s=app.send("video.settings",arg="1920x1080",canvas="1920x1080",fps="30")
    assert all(p["active"] for p in s["panels"]) and s["outW"]==1920 and s["editorW"]==1920,s
    assert "1280 × 720 at 30" in s["panels"][1]["video"],s
    for i,expected in enumerate(((1920,1080),(1280,720))):
        for bit in (winreg.KEY_WOW64_64KEY,winreg.KEY_WOW64_32KEY):
            with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT,"CLSID\\"+s["panels"][i]["clsid"],
                                0,winreg.KEY_READ|bit) as reg:
                assert tuple(winreg.QueryValueEx(reg, "OBSMax"+key)[0] for key in ("Width","Height","Interval"))==(*expected,333333)
    print("PASS fixed HD size and native output update independently at 30fps in both Windows registry views",flush=True)
    app.exit()
    s=app.start(shared=True)
    assert "1920 × 1080 at 30" in s["panels"][0]["video"] and s["editorW"]==1920,s
    print("PASS writable native profile saves and reopens with the applied output",flush=True)


def test_projectors(app, ffmpeg):
    app.start()
    app.send("duplicate")
    app.send("collection",1,"B")
    app.send("projector.window",1)
    app.send("projector.double",0)
    def snapshots(expected):
        s=wait_for(app,lambda x:all(p["projectors"] and p["projectors"][0]["display"] for p in x["panels"]))
        time.sleep(.38)
        for i,color in enumerate(expected):
            result=app.send("projector.snap",i)
            snap=app.fixture / ("display-"+str(result["n"])+".png")
            assert snap.is_file()
            read=subprocess.run([ffmpeg,"-nostdin","-v","error","-i",str(snap),"-vf","crop=8:8:(iw-8)/2:(ih-8)/2,scale=1:1",
                                "-frames:v","1","-pix_fmt","rgb24","-f","rawvideo","pipe:1"],
                                capture_output=True,timeout=10,check=True)
            rgb=tuple(read.stdout)
            assert len(rgb)==3
            print("Windowed projector",i,rgb,flush=True)
            check_color(rgb,color)
    snapshots([RED,BLUE])
    app.send("camera",1)
    app.send("scene",1,"Break")
    snapshots([RED,GREEN])
    assert "Break" in app.send()["panels"][1]["projectors"][0]["title"]
    app.send("editor.hide")
    s=edit(app,1,"Fixture","B","Break",(640,360))
    assert s["previewEnabled"] and s["panels"][1]["active"],s
    snapshots([RED,GREEN])
    app.send("scene",1,"Stage")
    s=edit(app,1,"Fixture","B","Stage",(640,360))
    app.send("setColor",arg=f"{RED:x}")
    snapshots([RED,RED])
    app.send("video.settings",arg="640x480",canvas="640x480")
    s=app.send("projector.fit",1)
    view=s["panels"][1]["projectors"][0]
    assert abs(view["w"]/view["h"] - 4/3)<.015, view
    snapshots([RED,RED])
    print("PASS projector pixels follow preview, main scene, local source and canvas changes. Double click and fit verified",flush=True)
    app.send("editor.studio",value=True)
    time.sleep(.4)
    app.send("scene",1,"Break")
    s=edit(app,1,"Fixture","B","Break",(640,480))
    assert s["studio"] and s["panels"][1]["active"],s
    app.send("editor.studio",value=False)
    time.sleep(.5)
    print("PASS Native scene change in Studio Mode selects the requested preview",flush=True)
    app.send("projector.full",1)
    s=app.send()
    views=s["panels"][1]["projectors"]
    assert len(views)==2 and views[1]["full"] and views[1]["monitor"]==0,views
    app.send("projector.escape",1,index=1)
    s=app.send()
    assert len(s["panels"][1]["projectors"])==1,s
    app.send("projector.close",0)
    s=app.send()
    assert not s["panels"][0]["projectors"],s
    app.send("camera",1)
    app.send("close",1)
    s=app.send()
    assert len(s["panels"])==1
    app.send("projector.window")
    print("PASS fullscreen monitor menu and state offscreen, Escape, close, preview removal and shutdown with projector", flush=True)
