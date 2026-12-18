"""Local OBS MAX runtime checks. Run on Windows in an interactive test session.
Uses a new portable sandbox, synthetic video, no microphone, no desktop capture.
Requires the test-enabled build and a Windows FFmpeg binary with DirectShow.
"""
from __future__ import annotations
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import uuid
import winreg

V = (33 << 24) | 3
RED, GREEN, BLUE, YELLOW = 0xff0000ff, 0xff00ff00, 0xffff0000, 0xff00ffff


def uid(name):
    return str(uuid.uuid5(uuid.NAMESPACE_DNS, "obs-max.test." + name))


def source(name, kind, settings, ver=0):
    return dict(name=name, uuid=uid(name), id=kind,
                versioned_id=kind + (f"_v{ver}" if ver else ""), settings=settings,
                prev_ver=V, enabled=True, muted=True, mixers=0, volume=1.0)


def item(name, n, x=0, y=0, visible=True):
    return dict(name=name, id=n, source_uuid=uid(name), align=5,
                pos=dict(x=x, y=y), scale=dict(x=1.0, y=1.0),
                visible=visible, locked=False, rot=0.0, bounds_type=0)


def collection(name, color):
    # Deliberately identical scene names, source names and UUIDs across files.
    scene = source("Stage", "scene", dict(id_counter=3, items=[
        item("Background", 1), item("Marker", 2, 20, 20), item("Hidden", 3, 110, 20, False)]))
    alt = source("Break", "scene", dict(id_counter=1, items=[item("Second", 1)]))
    def solid(name, c, w=640, h=360):
        return source(name, "color_source", dict(color=c, width=w, height=h), 3)
    return dict(name=name, version=2, resolution=dict(x=640, y=360),
                current_scene="Stage", current_program_scene="Stage",
                scene_order=[{"name": "Stage"}, {"name": "Break"}], groups=[],
                sources=[solid("Background", color), solid("Marker", 0xffffffff, 60, 40),
                         solid("Hidden", 0xff000000, 60, 40), solid("Second", GREEN), scene, alt])


def write_json(file, value):
    file.write_text(json.dumps(value, indent=2), encoding="utf8")


def camera_label(n):
    return f"OBS MAX - QA-0cd2 Camera {n}"


TEST_LABEL = camera_label(1)


def fixture_profile(cfg):
    """Keep test receivers unambiguous if the user is running OBS MAX."""
    start = dict(collection="A", scene="Stage", uuid=uid("Stage"))
    write_json(cfg / "obs-max.json", dict(
        version=2, previews=[dict(id=str(uuid.uuid4()), caption="Camera 1",
                                  camera=TEST_LABEL, profile="Fixture", **start)]))


def prepare(root, runtime):
    root.mkdir(parents=True, exist_ok=True)
    assert not any(root.iterdir()), "Always supply an empty test destination"
    for folder in ("bin", "core", "data"):
        shutil.copytree(runtime / folder, root / folder,
                        ignore=shutil.ignore_patterns("*.pdb", "*.lib", "*.exp", "*.bat", "obs64.exe"))
    cfg = root / "config/obs-studio"
    scenes = cfg / "basic/scenes"
    profile = cfg / "basic/profiles/Fixture"
    scenes.mkdir(parents=True)
    profile.mkdir(parents=True)
    (cfg / "global.ini").write_text(f"[General]\nLanguage=en-US\nLastVersion={V}\nEnableAutoUpdates=false\n")
    (cfg / "user.ini").write_text(
        "[General]\nFirstRun=true\nConfirmOnExit=false\n"
        "[Basic]\nProfile=Fixture\nProfileDir=Fixture\nSceneCollection=A\nSceneCollectionFile=A\n"
        "[BasicWindow]\nPreviewEnabled=true\nSysTrayEnabled=false\n"
    )
    (profile / "basic.ini").write_text(
        "[General]\nName=Fixture\n[Video]\nBaseCX=640\nBaseCY=360\nOutputCX=640\nOutputCY=360\n"
        "FPSType=0\nFPSCommon=30\nColorFormat=NV12\nColorSpace=709\nColorRange=Partial\n"
        "[Audio]\nSampleRate=48000\nChannelSetup=Stereo\n"
    )
    write_json(scenes / "A.json", collection("A", RED))
    write_json(scenes / "B.json", collection("B", BLUE))
    fixture_profile(cfg)
    fixture = root / "fixture"
    fixture.mkdir()
    (fixture / "obs-max-test.flag").touch()
    write_json(fixture / "import.json", collection("B", YELLOW))
    write_json(fixture / "invalid.json", {"sources": []})


def registered():
    prefix = r"Software\Classes\CLSID"
    category = prefix + r"\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\Instance"
    result = set()
    for bit in [winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY]:
        for path in [prefix, category]:
            try:
                with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path, 0, winreg.KEY_READ | bit) as key:
                    for i in range(winreg.QueryInfoKey(key)[0]):
                        name = winreg.EnumKey(key, i)
                        if name.upper().startswith("{8E26B17A-38A6-"):
                            result.add((bit, path, name))
            except FileNotFoundError:
                pass
    return result


class App:
    def __init__(self, root):
        self.root = root
        self.fixture = root / "fixture"
        self.n = 0
        self.proc = None
        self.baseline = registered()

    def start(self, *, shared=False, concurrent=False):
        self.n = 0
        for name in ("request.json", "reply.json"):
            (self.fixture / name).unlink(missing_ok=True)
        exe = self.root / "bin/64bit/obs-max.exe"
        roaming = self.fixture / "roaming"
        roaming.mkdir(exist_ok=True)
        flags = ["--multi", "--only-bundled-plugins", "--disable-missing-files-check", "--obs-max-test"]
        if shared:
            assert (roaming / "obs-max-test.flag").exists()
            flags.append("--obs-max-shared-test")
        else:
            flags.append("--max-isolated")
        if concurrent:
            flags.append("--max-test-other-editor")
        self.proc = subprocess.Popen([str(exe), *flags], env={**os.environ, "APPDATA":str(roaming)},
            cwd=exe.parent, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        print("OBS MAX PID", self.proc.pid, "in", self.root, flush=True)
        return self.wait(85)

    def wait(self, timeout):
        started = time.monotonic()
        while time.monotonic() - started < timeout:
            code = self.proc.poll()
            if code is not None:
                raise RuntimeError(f"App exited early, status {code:#x}")
            try:
                result = json.loads((self.fixture / "reply.json").read_text(encoding="utf8"))
                if result["n"] == self.n:
                    return result
            except (OSError, ValueError):
                pass
            time.sleep(.035)
        raise TimeoutError(f"No reply to {self.n}")

    def send(self, cmd="status", panel=0, arg="", allow_error=False, **kw):
        self.n += 1
        # Avoid a Windows sharing conflict with QSaveFile::commit. Always
        # consume the previous response before posting a fresh command.
        (self.fixture / "reply.json").unlink(missing_ok=True)
        tmp = self.fixture / "incoming.tmp"
        write_json(tmp, dict(n=self.n, cmd=cmd, arg=arg, panel=panel, **kw))
        tmp.replace(self.fixture / "request.json")
        started = time.monotonic()
        result = self.wait(25)
        elapsed = time.monotonic() - started
        if elapsed > 1:
            print("Slow request", self.n, cmd, round(elapsed, 2), flush=True)
        if not allow_error:
            assert not result["error"], (cmd, result["error"])
        return result

    def exit(self, *, pinned=False):
        if self.proc is None:
            return
        if self.proc.poll() is None:
            try:
                if not pinned:
                    state = self.send()
                    if state["ownsCameras"] and state["pinned"]:
                        assert not self.send("settings", keep=False)["pinned"]
                self.send("exit")
                # OBS may have finished its normal shutdown while Chromium
                # and Windows are still releasing renderer/device resources.
                self.proc.wait(60)
            except Exception:
                if self.proc.poll() is None:
                    # Only the exact process started in this private test directory.
                    self.proc.terminate()
                    self.proc.wait(8)
                raise
        assert self.proc.returncode == 0, f"Exit code {self.proc.returncode:#x}"
        self.proc = None
        if pinned:
            return
        assert registered() == self.baseline, "OBS MAX camera registrations left behind or changed"


def validate_devices(state):
    category = r"CLSID\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\Instance"
    expected = bytes.fromhex('02000000 00002000 01000000 00000000 30706933 08000000 00000000 '
                             '01000000 00000000 00000000 30747933 00000000 38000000 48000000 '
                             '7669647300001000800000aa00389b71 4e56313200001000800000aa00389b71')
    for bit in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
        for panel in state.get("devices", state.get("panels", [])):
            with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, category + "\\" + panel["clsid"],
                                0, winreg.KEY_READ | bit) as key:
                actual = winreg.QueryValueEx(key, 'FilterData')
                assert actual == (expected, winreg.REG_BINARY), actual
                assert winreg.QueryValueEx(key,'FriendlyName') == (panel['device'], winreg.REG_SZ)
                assert winreg.QueryValueEx(key,'CLSID') == (panel['clsid'], winreg.REG_SZ)
                assert winreg.QueryValueEx(key,'DevicePath') == ("OBSMaxCamera-"+panel["clsid"], winreg.REG_SZ)


def devices(ffmpeg):
    result = subprocess.run([ffmpeg, "-hide_banner", "-list_devices", "true", "-f", "dshow", "-i", "dummy"],
                            capture_output=True, timeout=15)
    return result.stderr.decode("utf8", "replace")


def capture(ffmpeg, device, frames=4):
    return subprocess.Popen([ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-f", "dshow",
                             "-i", "video=" + device, "-an", "-vf", "scale=16:10", "-frames:v", str(frames),
                             "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1"],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def collect(proc, expected=4):
    try:
        data, error = proc.communicate(timeout=16)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        raise
    assert proc.returncode == 0, error.decode("utf8", "replace")[:600]
    length = 16*10*3
    assert len(data) == expected*length, (len(data), expected)
    index = (16*5+8)*3
    return [tuple(data[i+index:i+index+3]) for i in range(0, len(data), length)]


def check_color(rgb, color):
    target = tuple((color >> offset) & 0xff for offset in (0,8,16))
    assert max(abs(x-y) for x,y in zip(rgb, target)) < 38, (rgb, target)


def print_status(state):
    print("Editor", state["main"], "profiles", state["profiles"], "collections", state["collections"])
    for p in state["panels"]:
        print(p, flush=True)


def smoke(app, ffmpeg):
    baseline = devices(ffmpeg)
    initial = app.start()
    print_status(initial)
    assert initial["writable"] and initial["main"]["collection"] == "A"
    assert len(initial["panels"]) == 1 and initial["panels"][0]["available"]
    app.send("resize", width=1500, height=890, dock=360)
    dup = app.send("duplicate")
    assert len(dup["panels"]) == 2
    assert dup["panels"][0]["profile"] == dup["panels"][1]["profile"]
    assert dup["panels"][0]["id"] != dup["panels"][1]["id"]
    app.send("collection", 1, "B")
    time.sleep(.35)
    s = app.send("snapshot")
    print_status(s)
    first, second = s["panels"]
    assert first["available"] and second["available"]
    assert first["collection"] == "A" and second["collection"] == "B"
    assert s["main"]["collection"] == "A" and first["source"] != second["source"]
    assert first["device"] != second["device"]
    print("PASS duplicate independently selecting identical scene names and UUIDs", flush=True)
    assert all(p["listed"] and not p["active"] for p in s["panels"])
    before = devices(ffmpeg)
    assert all(f'"{p["device"]}"' in before for p in s["panels"])
    validate_devices(s)
    print("PASS both cameras visible while off, both Windows views match the native OBS pin", flush=True)
    app.send("camera", 0)
    app.send("camera", 1)
    time.sleep(1.7)
    s = app.send("status")
    print_status(s)
    names = devices(ffmpeg)
    print("DirectShow camera enumeration", [line for line in names.splitlines() if 'OBS' in line], flush=True)
    print("New registrations", registered() - app.baseline, flush=True)
    assert all(p["active"] and p["frames"] >= 5 for p in s["panels"])
    assert all(f'"{p["device"]}"' in names for p in s["panels"])
    assert ('"OBS Virtual Camera"' in names) == ('"OBS Virtual Camera"' in baseline)
    names = [p["device"] for p in s["panels"]]
    with contextlib.ExitStack() as stack:
        a, b = [stack.enter_context(capture(ffmpeg, name)) for name in names]
        fa, fb = collect(a), collect(b)
    print("Simultaneous frames", fa, fb, flush=True)
    check_color(fa[-1], RED)
    check_color(fb[-1], BLUE)
    print("PASS two concurrent external camera readers", flush=True)
    app.send("scene", 0, "Break")
    time.sleep(.25)
    check_color(collect(capture(ffmpeg, names[0]))[-1], GREEN)
    app.send("scene", 0, "Stage")
    app.send("setColor", arg=f"{YELLOW:x}")
    time.sleep(.25)
    check_color(collect(capture(ffmpeg, names[0]))[-1], YELLOW)
    print("PASS manual scene switch and live source edit", flush=True)
    app.send("edit", 1)
    time.sleep(.6)
    s = app.send()
    print_status(s)
    assert s["main"]["collection"] == "B"
    check_color(collect(capture(ffmpeg, names[0]))[-1], YELLOW)
    check_color(collect(capture(ffmpeg, names[1]))[-1], BLUE)
    print("PASS editor handoff across collections", flush=True)
    app.send("camera", 0)
    available = devices(ffmpeg)
    assert f'"{names[0]}"' in available and f'"{names[1]}"' in available
    check_color(collect(capture(ffmpeg, names[1]))[-1], BLUE)
    app.send("camera", 1)
    assert all(f'"{name}"' in devices(ffmpeg) for name in names)
    print("PASS independent stop without disappearing from the device list", flush=True)
    app.exit()
    restored = app.start()
    assert len(restored["panels"]) == 2 and not any(p["active"] for p in restored["panels"])
    assert [p["id"] for p in restored["panels"]] == [p["id"] for p in s["panels"]]
    print("PASS saved layout and cameras off after restart", flush=True)


def browsers(app):
    from queue import Queue
    from threading import Thread
    app.start()
    app.send("resize", width=1550, height=950, dock=368)
    app.send("duplicate")
    app.send("collection", 1, "B")
    app.send("camera", 0)
    app.send("camera", 1)
    time.sleep(1.2)
    s = app.send("snapshot")
    names = [p["device"] for p in s["panels"]]
    assert len(names) == 2 and all(p["active"] and p["frames"] for p in s["panels"])
    node = shutil.which("node")
    assert node
    env = dict(os.environ)
    env.setdefault("NODE_PATH", str(Path(node).parent.parent / "node_modules"))
    for channel in ["chrome", "msedge"]:
        app.send("setColor", arg=f"{RED:x}")
        app.send("scene", 1, "Stage")
        q = Queue()
        with subprocess.Popen([node, str(Path(__file__).with_name("browser.cjs")), channel, *names],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              encoding="utf8", errors="replace", env=env) as test:
            def pump():
                for line in test.stdout:
                    q.put(line)
                q.put(None)
            def receive():
                line = q.get(timeout=45)
                assert line, f"{channel} closed early"
                print(channel, line.strip()[:650], flush=True)
                return json.loads(line)
            def sample():
                test.stdin.write("sample\n")
                test.stdin.flush()
                return receive()["after"]
            Thread(target=pump,daemon=True).start()
            try:
                labels = receive()["labels"]
                assert all(n in labels for n in names), labels
                before = receive()["before"]
                assert all(d["state"] == "live" for d in before)
                check_color(before[0]["rgb"], RED)
                check_color(before[1]["rgb"], BLUE)
                app.send("setColor", arg=f"{YELLOW:x}")
                app.send("scene", 1, "Break")
                after = sample()
                check_color(after[0]["rgb"], YELLOW)
                check_color(after[1]["rgb"], GREEN)
                app.send("edit", 1)
                time.sleep(.5)
                after = sample()
                check_color(after[0]["rgb"], YELLOW)
                check_color(after[1]["rgb"], GREEN)
                app.send("edit", 0)
                time.sleep(.55)
                app.send("setColor", arg=f"{RED:x}")
                after = sample()
                check_color(after[0]["rgb"], RED)
                check_color(after[1]["rgb"], GREEN)
                print("PASS", channel, "two live streams, retained across scene edits and editor switches", flush=True)
                assert sorted(labels)==[camera_label(i) for i in (1,2,3)], labels
                # Keep the same browser tracks open while the feeds trade numbers.
                app.send("route", 0, slot=2, confirm=True)
                switched=sample()
                check_color(switched[0]["rgb"],GREEN)
                check_color(switched[1]["rgb"],RED)
                app.send("route", 0, slot=1, confirm=True)
                restored=sample()
                check_color(restored[0]["rgb"],RED)
                check_color(restored[1]["rgb"],GREEN)
                print("PASS",channel,"swapped both live feeds on their original browser tracks",flush=True)
                extra=app.send("settings",count=4)["devices"][3]["device"]
                def wait_device(present):
                    for _ in range(12):
                        time.sleep(.45)
                        test.stdin.write("list\n")
                        test.stdin.flush()
                        result=receive()
                        if (extra in result["labels"]) == present and result["changes"] >= (1 if present else 2):
                            assert all(name in result["labels"] for name in names)
                            return result
                    raise AssertionError(("No device list refresh", channel, present, result))
                added=wait_device(True)
                app.send("settings",count=3)
                removed=wait_device(False)
                print("PASS",channel,"added and removed a live-list camera without restarting the browser",
                      added["changes"],removed["changes"],flush=True)
            finally:
                if test.poll() is None:
                    try:
                        test.stdin.write("close\n")
                        test.stdin.flush()
                        test.stdin.close()
                        test.wait(30)
                    except (OSError, subprocess.TimeoutExpired):
                        if test.poll() is None:
                            test.terminate()
                            test.wait(30)
                        raise
            assert test.returncode == 0,(channel,test.returncode)


def idle(app, opts):
    # Connect while the camera is still OFF. Keep both Windows clients
    # open across two starts, one stop, a local edit and re-registration.
    state = app.start()
    panel = state["panels"][0]
    assert not panel["active"] and panel["listed"] and panel["device"] == TEST_LABEL
    validate_devices(state)
    for bit in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
        with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, "CLSID\\"+panel["clsid"],0,winreg.KEY_READ|bit) as key:
            for name,wanted in (("Width",640),("Height",360),("Interval",333333)):
                assert winreg.QueryValueEx(key, "OBSMax"+name) == (wanted,winreg.REG_DWORD)
    with contextlib.ExitStack() as stack:
        clients = [stack.enter_context(subprocess.Popen(
            [str(path.resolve()), TEST_LABEL,"135"], stdout=subprocess.PIPE,stderr=subprocess.PIPE,bufsize=0))
            for path in (opts.client32, opts.client64)]
        def read(client):
            raw = client.stdout.readline()
            assert raw, "Native camera receiver stopped before the end of the test"
            vals = list(map(int,raw.split()))
            assert vals[1:3] == [640,360], vals
            return vals[3:]
        def both(predicate):
            for _ in range(28):
                samples=[read(client) for client in clients]
                if all(predicate(v) for v in samples):
                    return samples
            raise AssertionError(("unexpected samples",samples))
        idle_samples = [read(c) for c in clients]
        assert idle_samples[0]==idle_samples[1]
        print("PASS 32 and 64-bit idle device negotiation at the native resolution", idle_samples, flush=True)
        assert app.send("camera")["panels"][0]["active"]
        both(lambda p:abs(p[0]-63)<15 and p[2]>195)
        assert not app.send("camera")["panels"][0]["active"]
        both(lambda p:p==idle_samples[0])
        app.send("scene",0,"Break")
        assert app.send("camera")["panels"][0]["active"]
        both(lambda p:abs(p[0]-172)<15)
        app.send("repair")
        both(lambda p:abs(p[0]-172)<15)
        app.send("scene",0,"Stage")
        both(lambda p:abs(p[0]-63)<15 and p[2]>195)
        for client in clients:
            data, err = client.communicate(timeout=18)
            assert client.returncode == 0, err[:300]
        print("PASS both clients stayed connected through Start, Stop, restart, repair and scene switch", flush=True)


def interrupted(app, ffmpeg):
    import ctypes
    from ctypes import wintypes
    from live import queue_version
    initial=app.start()
    standby=collect(capture(ffmpeg,initial["panels"][0]["device"]))[-1]
    app.send("duplicate")
    app.send("collection", 1, "B")
    app.send("camera", 0)
    app.send("camera", 1)
    time.sleep(.6)
    state = app.send("save")
    assert all(p["active"] and p["frames"] > 3 for p in state["panels"])
    assert len(registered() - app.baseline) == 12
    assert (app.fixture / "obs-max-test.flag").exists()
    assert Path(app.proc.args[0]).parent.parent.parent.resolve() == app.root
    # Keep a second client mapping open after the producer exits. Reopening
    # the filter must never loop the last private frame from the old writer.
    kernel=ctypes.WinDLL("kernel32",use_last_error=True)
    kernel.OpenFileMappingW.argtypes=(wintypes.DWORD,wintypes.BOOL,wintypes.LPCWSTR)
    kernel.OpenFileMappingW.restype=wintypes.HANDLE
    kernel.CloseHandle.argtypes=(wintypes.HANDLE,)
    original=state["panels"][0]
    mapping="Local\\OBSMax.Camera."+original["clsid"]+"."+str(queue_version(original))
    held=kernel.OpenFileMappingW(4,False,mapping)
    assert held
    check_color(collect(capture(ffmpeg,original["device"]))[-1],RED)
    # Only this test process. Keep the sentinel as an artifact, simulating
    # the user choosing a normal restart after an abrupt power loss.
    app.proc.terminate()
    # Windows can take longer to tear down GPU clients during a build.
    app.proc.wait(30)
    app.proc = None
    for file in (app.root / "config/obs-studio/.sentinel").glob("run_*"):
        file.rename(app.fixture / file.name)
    print("Test app interrupted. Checking an open video mapping before restart.", flush=True)
    try:
        time.sleep(2.85)
        expired=collect(capture(ffmpeg,original["device"]))[-1]
    finally:
        kernel.CloseHandle(held)
        restored = app.start()
    assert expired==standby,(expired,standby)
    assert [p["clsid"] for p in state["devices"]]==[p["clsid"] for p in restored["devices"]]
    print("PASS abandoned mapping displayed standby and retained all three camera IDs",flush=True)
    assert restored["writable"]
    assert len(restored["panels"]) == 2 and not any(p["active"] for p in restored["panels"])
    assert len(registered() - app.baseline) == 12
    assert all(p["listed"] for p in restored["panels"])
    first = app.send("camera", 0)["panels"][0]
    assert first["active"] and first["id"] == state["panels"][0]["id"]
    time.sleep(.4)
    check_color(collect(capture(ffmpeg, first["device"]))[-1], RED)
    print("PASS interrupted previews restored as idle devices with stable IDs and correct video on restart", flush=True)


def stress(app, ffmpeg):
    app.start()
    app.send("settings", count=4)
    app.send("resize", width=1740, height=990, dock=695)
    original = (app.fixture / "import.json").read_bytes()
    assert app.send("import", arg="invalid", allow_error=True)["error"]
    assert "B (2)" in app.send("import")["collections"]
    assert "B (3)" in app.send("import")["collections"]
    assert (app.fixture / "import.json").read_bytes() == original
    print("PASS malformed import rejected, duplicate collection names disambiguated and originals preserved", flush=True)
    for _ in range(3):
        app.send("duplicate")
    app.send("collection", 1, "B")
    app.send("collection", 2, "B (2)")
    app.send("scene", 3, "Break")
    for i in range(4):
        app.send("camera", i)
    time.sleep(1.1)
    s = app.send("snapshot")
    assert all(p["preview"] and p["active"] and p["frames"] > 10 for p in s["panels"])
    names = [p["device"] for p in s["panels"]]
    assert len(set(names)) == 4
    def four():
        with contextlib.ExitStack() as stack:
            readers = [stack.enter_context(capture(ffmpeg, name, 9)) for name in names]
            samples = [collect(r,9)[-1] for r in readers]
            print("Four receivers", samples, flush=True)
            for color, rgb in zip((RED, BLUE, YELLOW, GREEN), samples):
                check_color(rgb, color)
    four()
    print("PASS four concurrently active cards and four independently captured feeds", flush=True)
    for i in range(96):
        app.send("scene", (i // 2) % 3, "Stage" if i%2 else "Break")
    for i in range(12):
        s = app.send("edit", i%3)
        assert s["main"]["collection"] == s["panels"][i%3]["collection"]
        assert all(p["active"] and p["available"] for p in s["panels"])
    app.send("edit",0)
    time.sleep(.4)
    four()
    print("PASS 96 rapid scene selections and 13 editor changes with cameras running", flush=True)
    app.send("renameScene", arg="Renamed")
    time.sleep(.25)
    s = app.send()
    assert s["panels"][0]["sceneText"] == "Renamed" and s["panels"][1]["sceneText"] == "Stage", s
    app.send("renameCollection", arg="Studio A")
    time.sleep(.35)
    s = app.send()
    assert s["main"]["collection"] == "Studio A" and all(p["available"] for p in s["panels"]), s
    assert s["panels"][3]["collectionText"] == "Studio A" and s["panels"][3]["sceneText"] == "Break", s
    four()
    print("PASS renamed scene and collection followed, unrelated collections unchanged", flush=True)
    for i in range(18):
        p = i%4
        assert not app.send("camera",p)["panels"][p]["active"]
        assert app.send("camera",p)["panels"][p]["active"]
    time.sleep(.55)
    four()
    print("PASS 18 rapid camera stop and restart cycles", flush=True)
    state = app.send("close",1)
    assert len(state["panels"]) == 3 and all(p["active"] for p in state["panels"])
    assert f'"{names[1]}"' in devices(ffmpeg) and not state["devices"][1]["active"]
    state = app.send("duplicate")
    assert state["panels"][-1]["device"] == names[1] and not state["panels"][-1]["active"]
    print("PASS close one live panel, keep other cameras, reuse profile in a new preview", flush=True)
    app.exit()
    s = app.start()
    assert len(s["panels"]) == 4 and all(p["available"] and not p["active"] for p in s["panels"]), s
    print("PASS four-panel restore", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--destination", type=Path, required=True)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--suite", default="smoke")
    parser.add_argument("--client32", type=Path)
    parser.add_argument("--client64", type=Path)
    opts = parser.parse_args()
    runtime, root = opts.runtime.resolve(), opts.destination.resolve()
    prepare(root, runtime)
    app = App(root)
    try:
        if opts.suite == "routing":
            from routing import test_routing
            test_routing(app, opts.ffmpeg)
        elif opts.suite == "smoke":
            smoke(app, opts.ffmpeg)
        elif opts.suite == "browser":
            browsers(app)
        elif opts.suite == "interrupted":
            interrupted(app, opts.ffmpeg)
        elif opts.suite == "stress":
            stress(app, opts.ffmpeg)
        elif opts.suite == "idle":
            idle(app, opts)
        elif opts.suite == "receivers":
            app.start()
            app.send("duplicate")
            app.send("collection", 1, "B")
            app.send("camera", 0)
            app.send("camera", 1)
            time.sleep(1.0)
            s = app.send()
            names = [p["device"] for p in s["panels"]]
            assert all(p["active"] for p in s["panels"])
            with contextlib.ExitStack() as stack:
                readers = []
                for bits, path in [(32,opts.client32), (64,opts.client64)]:
                    for i, name in enumerate(names):
                        reader = stack.enter_context(subprocess.Popen([str(path.resolve()),name,"80"],
                                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0))
                        readers.append((bits,i,reader))
                # Wait for each receiver to deliver video. Cold Windows activation
                # can take a different amount of time for each client.
                initial = [reader.stdout.readline() for _,_,reader in readers]
                assert all(initial), initial
                app.send("setColor",arg=f"{YELLOW:x}")
                app.send("scene",1,"Break")
                results = []
                for bits,i,reader in readers:
                    output,errors = reader.communicate(timeout=15)
                    frames = [[int(s) for s in line.split()] for line in (initial[len(results)] + output).splitlines()]
                    print(bits,i,"receiver",reader.returncode,frames[:1],frames[-1:],errors[:250],flush=True)
                    results.append((bits,i,reader.returncode,frames))
                for bits,i,rc,frames in results:
                    assert not rc and len(frames) == 80
                    assert all(f[:3] == [bits,640,360] for f in frames)
                    assert abs(frames[0][3] - [63,32][i]) < 15
                    assert abs(frames[-1][3] - [219,172][i]) < 15
                print("PASS four simultaneous native 32- and 64-bit receivers kept both live feeds",flush=True)
        elif opts.suite == "groups":
            from groups import test_groups
            test_groups(app, opts.ffmpeg)
        elif opts.suite == "shared":
            from shared import test_shared
            test_shared(app, opts.ffmpeg)
        elif opts.suite == "live":
            from live import test_live
            test_live(app, opts.ffmpeg)
        elif opts.suite == "projectors":
            from live import test_projectors
            test_projectors(app, opts.ffmpeg)
        elif opts.suite == "profiles":
            from profiles import test_profiles
            test_profiles(app, opts.ffmpeg)
        elif opts.suite == "wide":
            from wide import test_wide
            test_wide(app, opts.ffmpeg)
        elif opts.suite == "cycles":
            app.start()
            app.send("duplicate")
            app.send("collection", 1, "B")
            for _ in range(3):
                app.send("camera", 0)
                app.send("camera", 1)
                time.sleep(.35)
                app.send("camera", 1)
                app.send("camera", 0)
            time.sleep(.5)
        else:
            raise ValueError(opts.suite)
    finally:
        app.exit()
    print("PASS OBS MAX runtime checks", flush=True)


if __name__ == "__main__":
    main()
