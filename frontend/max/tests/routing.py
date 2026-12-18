"""Exercise the real camera dropdown, confirmation and settings dialog."""
import json
import subprocess
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from runtime import RED, BLUE, GREEN, camera_label, capture, check_color, collect, devices, registered, validate_devices, write_json


def standby(app, ffmpeg, n):
    label=camera_label(n)
    assert n in (2,3)
    raw=subprocess.run([ffmpeg, "-hide_banner", "-nostdin","-loglevel","error","-f","dshow",
                        "-i","video="+label, "-an", "-frames:v","1","-pix_fmt","rgb24","-f","rawvideo","pipe:1"],
                       check=True,timeout=15,capture_output=True).stdout
    assert len(raw)==1280*720*3
    def at(x,y):
        start=3*(y*1280+x)
        return raw[start:start+3]
    gold=sum(r>190 and 90<g<235 and b<130 for r,g,b in
             (at(x,y) for x in range(558,722,2) for y in range(183,350,2)))
    assert gold>1500,("Missing standby logo",gold)
    assert max(at(20,20))<8 and max(at(1250,700))<8
    subprocess.run([ffmpeg, "-hide_banner", "-nostdin","-loglevel","error","-f","rawvideo","-pix_fmt","rgb24",
                    "-s","1280x720","-i","pipe:0","-frames:v","1","-y",str(app.fixture/f"standby-{n}.png")],
                   input=raw,timeout=12,check=True)
    return raw


def test_routing(app, ffmpeg):
    config = app.root / "config/obs-studio/obs-max.json"
    legacy = config.read_bytes()
    state = app.start()
    assert state["pinned"] and state["ownsCameras"] and state["cameraCount"] == 3
    assert config.with_name("obs-max.json.beta2.bak").read_bytes() == legacy
    original = {c["device"]: c["clsid"] for c in state["devices"]}

    def verify(s, mapped, count=3, live=()):
        assert s["cameraCount"] == count and len(s["devices"]) == count, s
        assert [c["device"] for c in s["devices"]] == [camera_label(i+1) for i in range(count)]
        assert [p["cameraNumber"] for p in s["panels"]] == mapped, s
        assert len(registered()-app.baseline) == 4*count
        assert all(c["listed"] for c in s["devices"])
        assert len({c["clsid"] for c in s["devices"]}) == count
        assert [n+1 for n,c in enumerate(s["devices"]) if c["active"]] == list(live)
        for n,c in enumerate(s["devices"],1):
            if n <= 3:
                assert original[c["device"]] == c["clsid"]
        for n,p in zip(mapped,s["panels"]):
            assert p["cameraEnabled"],p
            assert p["cameraAction"] == (("Stop Camera" if n in live else "Start Camera") if n else
                                           ("Choose Camera" if count else "Add Cameras")),p
            assert p["active"] == (n in live),p
            assert p["cameraText"] == (camera_label(n) if n else "No camera"),p
            assert p["listed"] == bool(n)
            if n:
                assert p["clsid"] == s["devices"][n-1]["clsid"],p
            else:
                assert not p["device"] and not p["clsid"],p
        validate_devices(s)

    verify(state,[1])
    for width in (288,360):
        app.send("resize",width=1470,height=880,dock=width)
        time.sleep(.33)
        shot=app.send("snapshot")
        (app.fixture / ("display-"+str(shot["n"])+".png")).replace(app.fixture/f"width-{width}.png")
    two,three=standby(app,ffmpeg,2),standby(app,ffmpeg,3)
    assert two[:355*3840]==three[:355*3840] and two[445*3840:]==three[445*3840:]
    assert sum(abs(x-y)>50 for x,y in zip(two[355*3840:445*3840],three[355*3840:445*3840]))>220
    print("PASS independent standby frames with the Canary logo and distinct number on each idle device",flush=True)
    listed = devices(ffmpeg)
    assert all(listed.count('"'+camera_label(n)+'"') == 1 for n in (1,2,3))
    verify(app.send("settings",count=6,keep=False,cancel=True),[1])
    assert app.send()["pinned"]
    app.send("resize",width=1700,height=1020,dock=695)
    verify(app.send("duplicate"),[1,2])
    app.send("collection",1,"B")
    verify(app.send("preview.create",title="Green",scene="Break"),[1,2,3])
    verify(app.send("duplicate",1),[1,2,3,0])
    verify(app.send("camera",3),[1,2,3,0])
    verify(app.send("settings",snapshot=True,cancel=True),[1,2,3,0])
    print("PASS Beta 2 migration, three default Windows devices, overflow, Cancel and camera table",flush=True)
    verify(app.send("route",0,slot=2),[2,1,3,0])
    verify(app.send("route",0,slot=1),[1,2,3,0])
    verify(app.send("camera",0),[1,2,3,0],live=(1,))
    verify(app.send("route",0,slot=2,confirm=True),[2,1,3,0],live=(2,))
    time.sleep(.45)
    check_color(collect(capture(ffmpeg,camera_label(2)))[-1],RED)
    verify(app.send("route",1,slot=2,confirm=True),[1,2,3,0],live=(2,))
    time.sleep(.45)
    check_color(collect(capture(ffmpeg,camera_label(2)))[-1],BLUE)
    verify(app.send("camera",1),[1,2,3,0])
    print("PASS moving onto an occupied idle number never starts the displaced preview",flush=True)
    for i in range(3):
        s=app.send("camera",i)
    time.sleep(.9)
    verify(app.send("snapshot"),[1,2,3,0],live=(1,2,3))
    s=app.send("settings",count=2,allow_error=True)
    assert "Stop " + camera_label(3) in s["error"]
    verify(s,[1,2,3,0],live=(1,2,3))
    verify(app.send("route",0,slot=2,confirm=False,snapshot=True),[1,2,3,0],live=(1,2,3))
    print("PASS prevented removal of live camera and canceled live swap without changing feeds",flush=True)
    with ExitStack() as stack:
        readers=[stack.enter_context(capture(ffmpeg,camera_label(n),110)) for n in (1,2,3)]
        # Wait for the first actual frame from every client before swapping.
        # FFmpeg's DirectShow startup can take several seconds under load.
        with ThreadPoolExecutor(max_workers=3) as pool:
            tasks = [pool.submit(reader.stdout.read, 16 * 10 * 3) for reader in readers]
            try:
                initial = [task.result(timeout=20) for task in tasks]
            except Exception:
                for reader in readers:
                    reader.kill()
                raise
        for frame, prior in zip(initial, (RED, BLUE, GREEN)):
            assert len(frame) == 16 * 10 * 3
            index = (16 * 5 + 8) * 3
            check_color(tuple(frame[index:index + 3]), prior)
        verify(app.send("route",0,slot=2,confirm=True),[2,1,3,0],live=(1,2,3))
        for client,after in zip(readers,(BLUE,RED,GREEN)):
            samples=collect(client,109)
            check_color(samples[-1],after)
    print("PASS three simultaneous DirectShow clients kept the same IDs and received correct video through a live swap",flush=True)
    verify(app.send("route",3,slot=2,confirm=True),[0,1,3,2],live=(1,2,3))
    time.sleep(.4)
    check_color(collect(capture(ffmpeg,camera_label(2)))[-1],BLUE)
    verify(app.send("route",3,slot=0,confirm=True),[0,1,3,0],live=(1,3))
    verify(app.send("route",2,slot=2,confirm=True),[0,1,2,0],live=(1,2))
    time.sleep(.4)
    check_color(collect(capture(ffmpeg,camera_label(2)))[-1],GREEN)
    verify(app.send("settings",count=2),[0,1,2,0],2,(1,2))
    verify(app.send("settings",count=5),[0,1,2,0],5,(1,2))
    verify(app.send("route",0,slot=5),[5,1,2,0],5,(1,2))
    verify(app.send("preview.edit",0,title="Named independently"),[5,1,2,0],5,(1,2))
    verify(app.send("preview.create",slot=4),[5,1,2,0,4],5,(1,2))
    print("PASS live takeover, unassign, move to empty, count growth and shrink with other cameras running",flush=True)
    app.exit(pinned=True)
    assert len(registered()-app.baseline)==20
    verify(app.start(),[5,1,2,0,4],5)
    assert app.send()["pinned"]
    verify(app.send("settings",defaults=True),[0,1,2,0,0])
    verify(app.send("settings",count=0),[0,0,0,0,0],0)
    assert not any(camera_label(1) in l for l in devices(ffmpeg).splitlines())
    verify(app.send("settings",count=1,fromEmpty=True),[0,0,0,0,0],1)
    verify(app.send("route",4,slot=1),[0,0,0,0,1],1)
    verify(app.send("close",4),[0,0,0,0],1)
    verify(app.send("settings",defaults=True),[0,0,0,0])
    for i in range(4):
        s=app.send("close",0)
    verify(s,[])
    verify(app.send("repair"),[])
    verify(app.send("settings",count=32),[],32)
    assert all(('"'+camera_label(n)+'"') in devices_list for devices_list in [devices(ffmpeg)] for n in range(1,33))
    verify(app.send("settings",count=4),[],4)
    print("PASS all 32 supported numbers enumerated while idle and the list reduced cleanly",flush=True)
    app.exit()
    verify(app.start(),[],4)
    assert not app.send()["pinned"]
    verify(app.send("preview.create",title="Test",slot=4),[4],4)
    verify(app.send("settings",defaults=True),[0])
    assert app.send()["pinned"]
    app.exit()
    print("PASS saved camera assignments, pinned exit, zero cameras, zero previews, repair, defaults and unpin cleanup",flush=True)
    # Invalid layout input never creates hundreds of devices or assigns two
    # different previews to the same DirectShow producer.
    doc=json.loads(config.read_text(encoding="utf-8"))
    doc["cameraCount"]=9999
    doc["previews"]=[dict(doc["previews"][0],cameraNumber=n) for n in (2,2,77,0,0)]
    write_json(config,doc)
    verify(app.start(),[2,1,3,0,0])
    print("PASS invalid counts, duplicate numbers, duplicate identifiers and intentional unassigned previews",flush=True)
