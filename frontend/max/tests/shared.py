"""Use a private OBS Studio library with wide video settings and solid colors only."""
import json
import time
from runtime import GREEN, RED, BLUE, camera_label, V, write_json, validate_devices, capture, collect, check_color
from wide import layout, frame, verify


PROFILES = [
    ("Main", "Main", 3440, 2752, 1152),
    ("ALL_SCREEN", "ALL SCREEN", 8304, 2768, 480),
    ("Main__Discord", "Main + Discord", 5744, 1912, 480),
]


def profile(path, folder, name, width, out_w, out_h):
    root = path / folder
    root.mkdir(parents=True, exist_ok=True)
    (root / "basic.ini").write_text(
        f"[General]\nName={name}\n[Video]\nBaseCX={width}\nBaseCY=1440\n"
        f"OutputCX={out_w}\nOutputCY={out_h}\nFPSType=0\nFPSCommon=60\n"
        "ColorFormat=NV12\nColorSpace=709\nColorRange=Partial\n"
        "[Audio]\nSampleRate=48000\nChannelSetup=Stereo\n", encoding="utf8")


def mock_library(root, custom=False):
    local = root / "config/obs-studio"
    local.mkdir(parents=True, exist_ok=True)
    # Start with clean MAX state. No scene, native profile, or layout seeding.
    (local / "obs-max.json").unlink(missing_ok=True)
    (local / "user.ini").write_text("[General]\nFirstRun=true\nConfirmOnExit=false\n"
                                     "[BasicWindow]\nPreviewEnabled=true\nSysTrayEnabled=false\n")
    home = root / "fixture/roaming"
    studio = home / "obs-studio"
    studio.mkdir(parents=True, exist_ok=True)
    (home / "obs-max-test.flag").touch()
    scenes_home = (home / "Separate Scenes") if custom else home
    profiles_home = (home / "Other Settings") if custom else home
    scenes = scenes_home / "obs-studio/basic/scenes"
    profiles = profiles_home / "obs-studio/basic/profiles"
    scenes.mkdir(parents=True, exist_ok=True)
    profiles.mkdir(parents=True, exist_ok=True)
    (studio / "global.ini").write_text(f"[General]\nLastVersion={V}\n[Locations]\n"
                                      f"SceneCollections={scenes_home.as_posix()}\n"
                                      f"Profiles={profiles_home.as_posix()}\n"
                                      f"Configuration={home.as_posix()}\n")
    (studio / "user.ini").write_text("[Basic]\nProfile=Main\nProfileDir=Main\n"
                                    "SceneCollection=Main\nSceneCollectionFile=Main\n")
    for folder, name, width, out_w, out_h in PROFILES:
        profile(profiles, folder, name, width, out_w, out_h)
        write_json(scenes / (folder+".json"), layout(name, width, 1440))
    write_json(scenes / "Unused.json", layout("Spare", 3440, 1440))
    (scenes / "Broken.json").write_text('{"name": "Broken", "sources":[')
    return studio, profiles, scenes, local


def files(*locations):
    return {f:f.read_bytes() for p in locations for f in p.rglob("*") if f.is_file()}


def wait_for(app, predicate, how_long=9):
    until = time.monotonic() + how_long
    while time.monotonic() < until:
        state = app.send()
        if predicate(state):
            return state
        time.sleep(.22)
    raise AssertionError(("saved library change did not propagate", state))


def test_shared(app, ffmpeg):
    studio, profiles, scenes, local = mock_library(app.root)
    before = files(studio)
    s = app.start(shared=True, concurrent=True)
    print("Initial state", s, flush=True)
    assert s["shared"] and s["companion"] and s["writable"]
    assert s["editorProfile"] == "Main" and s["main"]["collection"] == "Main"
    assert s["profileNames"] == ["ALL SCREEN", "Main", "Main + Discord"], s
    assert s["collections"] == ["ALL SCREEN","Main","Main + Discord","Spare"]
    assert s["panels"][0]["profileName"] == "Main"
    app.send("settings", count=4)
    s = app.send("preview.create", profile="ALL SCREEN")
    p = s["panels"][1]
    assert (p["profileName"],p["collection"],p["scene"]) == ("ALL SCREEN","ALL SCREEN","Stage"), s
    s = app.send("preview.create", profile="Main + Discord")
    assert s["panels"][2]["collection"] == "Main + Discord" and s["main"]["collection"] == "Main"
    s = app.send("duplicate", 1)
    assert s["panels"][3]["profileName"] == "ALL SCREEN"
    assert len({p["device"] for p in s["panels"]}) == 4
    assert all(p["available"] and p["listed"] and not p["active"] for p in s["panels"])
    validate_devices(s)
    print("PASS shared library, native selection, New Preview defaults, duplicates, editor still on Main", flush=True)
    app.send("resize", width=1730, height=992, dock=750)
    for i in range(3):
        s = app.send("camera",i)
        assert s["panels"][i]["active"], s
    time.sleep(1.1)
    s = app.send("snapshot")
    print("Concurrent views",[(p["video"], p["frames"], p["issue"]) for p in s["panels"]], flush=True)
    for p, (_, name, width, out_w, out_h) in zip(s["panels"], PROFILES):
        verify(frame(ffmpeg, p["device"], out_w, out_h),out_w,out_h,(width,1440),(width,1440))
        print("PASS",name,width,"canvas with left and right edges visible at",out_w,out_h,"60fps", flush=True)
    s = app.send("scene",1,"Nested")
    assert s["panels"][3]["scene"] == "Stage" and s["panels"][1]["scene"] == "Nested"
    time.sleep(.35)
    verify(frame(ffmpeg, camera_label(2),2768,480),2768,480,(8304,1440),(8304,1440))
    app.send("collection",3,"Spare")
    s = app.send("profile",3,"Main")
    assert s["panels"][3]["collection"] == "Spare" and s["panels"][3]["profileName"] == "Main"
    assert s["panels"][1]["collection"] == "ALL SCREEN" and s["editorProfile"] == "Main"
    profile(profiles,"NewProfile","Hot addition",3440,2752,1152)
    added = scenes/"NewScene.json"
    write_json(added,layout("External test",3440,1440))
    s = wait_for(app, lambda x: "Hot addition" in x["profileNames"] and "External test" in x["collections"])
    assert s["editorProfile"] == "Main" and all(p["active"] for p in s["panels"][:3])
    s = app.send("collection",3,"External test")
    assert s["panels"][3]["available"]
    app.send("camera",3)
    saved = layout("External test",3440,1440)
    saved["sources"][0]["settings"]["color"] = GREEN
    write_json(added, saved)
    wait_for(app,lambda x:x["panels"][3]["source"]!=s["panels"][3]["source"])
    time.sleep(.4)
    check_color(collect(capture(ffmpeg, s["panels"][3]["device"]))[-1], GREEN)
    app.send("camera",3)
    app.send("collection",3,"Spare")
    # Only remove the synthetic additions from this private test library.
    added.unlink()
    (profiles/"NewProfile/basic.ini").unlink()
    (profiles/"NewProfile").rmdir()
    wait_for(app, lambda x:x["profiles"]==3 and len(x["collections"])==4)
    print("PASS automatic refresh after profile and collection addition, saved scene update, and removal",flush=True)
    app.send("scene",1,"Stage")
    app.send("edit",1)
    time.sleep(.5)
    app.send("setColor",arg=f"{GREEN:x}")
    time.sleep(.4)
    verify(frame(ffmpeg, camera_label(2),2768,480),2768,480,(8304,1440),(8304,1440),GREEN)
    s = app.send("save")
    assert s["recovery"],s
    app.send("edit",0)
    time.sleep(.4)
    verify(frame(ffmpeg, camera_label(2),2768,480),2768,480,(8304,1440),(8304,1440),GREEN)
    print("PASS live wide edits while the editor switches, independent scene selection and nested scene", flush=True)
    app.exit()
    after = files(studio)
    assert all(after.get(p) == data for p,data in before.items()), [p for p in before if after.get(p) != before[p]]
    assert after.keys()==before.keys(), after.keys()-before.keys()
    assert list((local/"scene-recovery").rglob("ALL_SCREEN.json"))
    print("PASS concurrent editor left every native profile and scene byte intact and retained recovery copies")
    # Check direct writes, external revision handling, custom locations and backups.
    studio, profiles, scenes, local = mock_library(app.root, custom=True)
    original = files(profiles,scenes,studio)
    state = app.start(shared=True)
    assert state["shared"] and not state["companion"]
    assert state["profiles"] == 3 and len(state["collections"]) == 4
    app.send("setColor",arg=f"{GREEN:x}")
    s = app.send("save")
    assert not s["recovery"],s
    target = scenes / "Main.json"
    doc = json.loads(target.read_text(encoding="utf-8-sig"))
    assert next(item["settings"]["color"] for item in doc["sources"] if item["name"] == "Background") == GREEN
    assert (scenes/"Main.json.obsmax-original").read_bytes() == original[target]
    assert (profiles/"Main/basic.ini.obsmax-original").read_bytes()==original[profiles/"Main/basic.ini"]
    print("PASS direct edits reached the custom standard scene directory, both original backups verified")
    doc["otherEditorRevision"] = 12345
    write_json(target, doc)
    external = target.read_bytes()
    app.send("setColor",arg=f"{BLUE:x}")
    s = app.send("save")
    assert s["recovery"]
    app.exit()
    assert target.read_bytes() == external
    assert all((studio/f).read_bytes()==original[studio/f] for f in ["user.ini", "global.ini"])
    assert (scenes/"Broken.json").read_bytes() == original[scenes/"Broken.json"]
    print("PASS conflict after opening preserves the other edit, malformed scenes and Studio preferences")
