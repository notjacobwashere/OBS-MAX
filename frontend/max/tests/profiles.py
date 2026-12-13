"""Drive the real New Preview, Duplicate, Edit, profile picker and recovery paths."""
import json
import time
from runtime import BLUE, GREEN, RED, camera_label, capture, check_color, collect, registered, write_json, validate_devices


def test_profiles(app, ffmpeg):
    state = app.start()
    assert state["profiles"] == 1 and state["writable"] and not state["shared"]
    assert state["pinned"] and state["cameraCount"] == 3
    for title, text in (("   ", "Enter"), ("camera 1", "Another")):
        state = app.send("preview.create", title=title, allow_error=True)
        assert text in state["error"] and state["profiles"] == 1 and len(state["panels"]) == 1, state
    state = app.send("preview.create", slot=1, allow_error=True)
    assert "unavailable" in state["error"] and len(state["panels"]) == 1
    app.send("settings", count=4)
    state = app.send("preview.create", title="Canceled", cancel=True)
    assert len(state["panels"]) == 1
    print("PASS invalid previews, duplicate names, occupied number protection and cancel",flush=True)
    cfg = app.root / "config/obs-studio"
    export = app.fixture / "export"
    export.mkdir()
    assert app.send("profile.import", allow_error=True)["error"]
    template = (cfg / "basic/profiles/Fixture/basic.ini").read_text(encoding="utf-8-sig")
    (export / "basic.ini").write_text(template.replace("Name=Fixture","Name=Invalid").replace("BaseCX=640","BaseCX=0"))
    assert "Invalid profile size" in app.send("profile.import", allow_error=True)["error"]
    assert not (cfg/"basic/profiles/export").exists()
    (export / "basic.ini").write_text(template.replace("Name=Fixture","Name=QA Guest")
        .replace("OutputCX=640","OutputCX=512").replace("OutputCY=360","OutputCY=288")
        + "\n[PrivateTest]\nDoNotCopy=true\n", encoding="utf8")
    (export / "service.json").write_text("{}")
    state = app.send("profile.import")
    path = cfg / "basic/profiles/export"
    assert state["profileNames"] == ["Fixture", "QA Guest"], state
    assert "DoNotCopy" not in (path/"basic.ini").read_text(encoding="utf-8-sig")
    assert not (path/"service.json").exists()
    assert "already available" in app.send("profile.import", allow_error=True)["error"]
    print("PASS exported profile video settings, duplicate detection, private sections and service file excluded")
    state = app.send("preview.create", profile="QA Guest", title="QA-0cd2 Guest", collection="B", scene="Break", locked=False)
    p = state["panels"][1]
    assert state["profiles"] == 2 and p["title"] == "QA-0cd2 Guest" and p["device"] == camera_label(2), state
    assert p["collection"] == "B" and p["scene"] == "Break" and p["available"]
    assert p["profileName"] == "QA Guest" and "512 × 288" in p["video"]
    assert state["main"]["collection"] == "A" and state["editorProfile"] == "Fixture"
    app.send("scene", 1, "Stage")
    state = app.send("duplicate", 1)
    assert state["panels"][2]["scene"] == "Stage" and state["panels"][2]["profile"] == p["profile"]
    state = app.send("preview.create", profile="QA Guest", slot=4, scene="Break")
    assert state["panels"][3]["scene"] == "Break"
    assert len({p["device"] for p in state["panels"]}) == 4
    for i in (0,2,3):
        app.send("camera", i)
    state = app.send("preview.edit", 2, title="Host & guest %1", slot=2, locked=True, height=1080)
    assert state["panels"][2]["device"] == camera_label(3) and state["panels"][2]["height"] == 0
    assert state["panels"][2]["title"] == "Host & guest %1"
    assert state["panels"][1]["title"] == "QA-0cd2 Guest"
    assert all(state["panels"][i]["active"] for i in (0,2,3))
    time.sleep(.7)
    readers = [(capture(ffmpeg,state["panels"][i]["device"]),c) for i,c in [(0,RED),(2,BLUE),(3,GREEN)]]
    for r,c in readers:
        check_color(collect(r)[-1],c)
    state = app.send("profile", 2, "Fixture")
    assert state["panels"][2]["active"] and "640 × 360" in state["panels"][2]["video"]
    assert state["panels"][2]["collection"] == "B" and state["panels"][1]["profileName"] == "QA Guest"
    time.sleep(.35)
    check_color(collect(capture(ffmpeg, state["panels"][2]["device"]))[-1], BLUE)
    print("PASS duplicate profiles, live profile switch, three independent feeds, correct editor")
    state = app.send("option", 2, "Use scene")
    assert state["panels"][2]["scene"] == "Stage" and state["panels"][2]["collection"] == "A"
    state = app.send("stopAll")
    assert not any(p["active"] for p in state["panels"]) and len(registered()-app.baseline)==16
    state = app.send("preview.edit",1,slot=2,height=720,locked=False)
    assert state["panels"][1]["device"] == camera_label(2) and state["panels"][3]["height"] == 0
    state = app.send("repair")
    validate_devices(state)
    ids = [p["id"] for p in state["panels"]]
    app.exit()
    config = cfg / "obs-max.json"
    data = json.loads(config.read_text(encoding="utf8"))
    assert "profiles" not in data and data["version"] == 3
    state = app.start()
    assert state["profiles"] == 2 and [p["id"] for p in state["panels"]] == ids
    assert state["panels"][3]["collection"] == "A" and state["panels"][1]["collection"] == "B"
    assert state["panels"][1]["height"] == 720
    print("PASS camera assignment locks, repair, stop all, persisted preview choices and sizes")
    app.send("camera",2)
    for _ in range(4):
        state = app.send("close",0)
    assert state["profiles"] == 2 and not state["panels"] and len(registered()-app.baseline) == 16, state
    assert set(state["collections"]) >= {"A", "B"}
    app.send("preview.create",profile="Fixture",slot=1)
    app.exit()
    print("PASS closing all previews kept native profiles and scenes, empty dock and reopen")
    data = json.loads(config.read_text(encoding="utf8"))
    data["previews"].append({**data["previews"][0], "collection": "Vanished"})
    data["previews"].append({**data["previews"][0], "profile": "MissingProfile"})
    write_json(config, data)
    state = app.start()
    p, missing, invalid = state["panels"]
    assert p["id"] != missing["id"] and p["device"] != missing["device"]
    assert not missing["available"] and missing["issue"] and not app.send("camera",1)["panels"][1]["active"]
    assert invalid["listed"] and not invalid["available"] and invalid["issue"]
    state = app.send("collection",1,"B")
    assert state["panels"][1]["available"] and not state["panels"][1]["issue"]
    state = app.send("profile",2,"Fixture")
    assert state["panels"][2]["available"] and not state["panels"][2]["issue"]
    app.exit()
    config.write_bytes(b'{"version":2, "damaged":')
    state = app.start()
    assert state["profiles"] == 2 and len(state["panels"]) == 1 and state["writable"]
    assert list(cfg.glob("obs-max.json.*.bak"))
    assert state["pinned"] and state["cameraCount"] == 3
    app.exit(pinned=True)
    assert len(registered()-app.baseline)==12
    state = app.start()
    assert state["pinned"] and not state["panels"][0]["active"]
    app.send("settings",keep=False)
    app.exit()
    print("PASS missing scenes/profiles, duplicate IDs, corrupt layout backup and optional persistent device cleanup")
