"""Regression check for off-editor media and two independent camera rates."""
import argparse
import concurrent.futures
from pathlib import Path
import subprocess
import time

from runtime import App, collection, item, prepare, source, write_json, RED, BLUE


def create_fixture(root, runtime, ffmpeg):
    prepare(root, runtime)
    cfg = root / "config/obs-studio"
    profile = cfg / "basic/profiles/Fixture/basic.ini"
    original = profile.read_text()
    video = original.replace("BaseCX=640", "BaseCX=3440").replace("BaseCY=360", "BaseCY=1440")
    video = video.replace("OutputCX=640", "OutputCX=2580").replace("OutputCY=360", "OutputCY=1080")
    profile.write_text(video.replace("FPSCommon=30", "FPSCommon=60"))
    slow = cfg / "basic/profiles/Fixture30"
    slow.mkdir()
    (slow / "basic.ini").write_text(video.replace("Name=Fixture", "Name=Fixture30"))
    media = root / "fixture/motion.mp4"
    subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                    "testsrc2=size=860x360:rate=60", "-t", "12", "-an", "-c:v", "libx264",
                    "-preset", "ultrafast", "-pix_fmt", "yuv420p", str(media)], check=True)
    for name, color in (("A", RED), ("B", BLUE)):
        doc = collection(name, color)
        clip = source("Clip", "ffmpeg_source", dict(is_local_file=True, local_file=str(media),
                     looping=True, restart_on_activate=True, close_when_inactive=True))
        doc["sources"].append(clip)
        for scene in doc["sources"]:
            if scene["name"] == "Break":
                media_item = item("Clip", 1)
                media_item["scale"] = dict(x=4.0, y=4.0)
                scene["settings"]["items"] = [media_item]
        write_json(cfg / "basic/scenes" / (name + ".json"), doc)


def sample(ffmpeg, device, fps):
    args = [ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-f", "dshow",
            "-rtbufsize", "128M", "-i", "video=" + device, "-an",
            "-vf", "scale=80:40", "-frames:v", str(fps), "-f", "framemd5", "pipe:1"]
    proc = subprocess.run(args, capture_output=True, timeout=22, check=True)
    hashes = [line.split(",")[-1].strip() for line in proc.stdout.decode().splitlines() if not line.startswith("#")]
    assert len(hashes) == fps, (device, len(hashes))
    return len(set(hashes))


def check_player(state):
    assert state["main"]["collection"] == "A" and state["main"]["scene"] == "Stage", state["main"]
    for panel in state["panels"]:
        media = panel["media"]
        assert len(media) == 1 and media[0]["playing"], media
        assert media[0]["active"] and not media[0]["program"], media
    return [p["media"][0]["time"] for p in state["panels"]]


def run(app, ffmpeg, baseline=False):
    app.start()
    app.send("scene", 0, "Break")
    app.send("preview.create", profile="Fixture", collection="B", scene="Break", title="Second camera")
    time.sleep(1.4)
    first = app.send()
    if not baseline:
        t1 = check_player(first)
        time.sleep(0.7)
        t2 = check_player(app.send())
        assert all(b > a + 100 for a, b in zip(t1, t2)), (t1, t2)
        print("PASS media plays in both open previews before either camera is started, without program activation.", flush=True)
    app.send("camera", 0)
    app.send("camera", 1)
    time.sleep(0.7)
    before = app.send()
    now = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as executor:
        tasks = [executor.submit(sample, ffmpeg, p["device"], 36) for p in before["panels"]]
        changes = [task.result() for task in tasks]
    after = app.send()
    elapsed = time.monotonic() - now
    rates = [(b["frames"] - a["frames"]) / elapsed for a, b in zip(before["panels"], after["panels"])]
    print("Both 60 FPS cameras: unique frames", changes, "producer FPS", [round(x, 1) for x in rates], flush=True)
    if baseline:
        return
    assert min(changes) >= 12, changes
    assert min(rates) >= 20 and abs(rates[0] - rates[1]) < 8, rates
    check_player(after)
    app.send("profile", 1, "Fixture30")
    time.sleep(1.0)
    before = app.send()
    now = time.monotonic()
    time.sleep(2.0)
    after = app.send()
    elapsed = time.monotonic() - now
    rates = [(b["frames"] - a["frames"]) / elapsed for a, b in zip(before["panels"], after["panels"])]
    print("60/30 FPS cameras: producer FPS", [round(x, 1) for x in rates], "render FPS", after["renderFps"],
          "render lag during sample", after["renderLag"] - before["renderLag"], flush=True)
    assert 15 <= rates[1] <= 35 and rates[0] >= rates[1] - 3, rates
    check_player(after)
    # A second card using the exact same scene must share its activity
    # without restarting the clip when the original card switches away.
    app.send("preview.create", profile="Fixture", collection="A", scene="Break", title="Same clip")
    time.sleep(0.25)
    before = app.send()["panels"][2]["media"][0]["time"]
    app.send("camera", 0)
    app.send("scene", 0, "Stage")
    time.sleep(0.45)
    state = app.send()
    assert state["panels"][1]["active"]
    media = state["panels"][2]["media"][0]
    assert media["playing"] and media["time"] > before and not media["program"], media
    print("PASS both camera readers receive changing video and lower-profile FPS is respected.", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("runtime", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("ffmpeg")
    parser.add_argument("--baseline", action="store_true")
    args = parser.parse_args()
    destination = args.destination.resolve()
    create_fixture(destination, args.runtime.resolve(), args.ffmpeg)
    app = App(destination)
    try:
        run(app, args.ffmpeg, args.baseline)
    finally:
        app.exit()
