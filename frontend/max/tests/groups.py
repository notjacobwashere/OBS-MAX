"""Exercise the native Sources tree in a running OBS MAX test process."""
import subprocess
import time


def sample(ffmpeg, device, x, y):
    # Sample actual receiver output, including parent transformations.
    result = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-f", "dshow",
                             "-i", "video=" + device, "-an", "-vf", f"crop=4:4:{x}:{y}",
                             "-frames:v", "3", "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1"],
                            capture_output=True, timeout=15)
    assert result.returncode == 0, result.stderr[:500]
    assert len(result.stdout) == 3 * 4 * 4 * 3, len(result.stdout)
    return tuple(result.stdout[-3:])


def test_groups(app, ffmpeg):
    app.start()
    app.send("resize", width=1530, height=960, dock=350)
    def rows():
        return app.send()["rows"]
    def by_name():
        return {r["name"]: r for r in rows()}
    def select(*names):
        s = app.send("tree.select", selected=list(names))
        assert sorted(r["name"] for r in s["rows"] if r["selected"]) == sorted(names), s["rows"]
    def edit(cmd, arg="", **kw):
        s = app.send("tree." + cmd, arg=arg, **kw)
        time.sleep(.12)
        return s
    def create(action, name):
        edit(action)
        print("Before inline rename", rows(), flush=True)
        edit("rename", name)
        assert name in by_name(), rows()
    def parents(**expected):
        r = by_name()
        assert all(name in r and r[name]["parent"] == parent for name, parent in expected.items()), (expected, r)
    def white(x=40, y=40):
        rgb = sample(ffmpeg, device, x, y)
        assert min(rgb) > 220, ("expected white", x, y, rgb, rows())
    def red(x=40, y=40):
        rgb = sample(ffmpeg, device, x, y)
        assert rgb[0] > 200 and max(rgb[1:]) < 35, ("expected red", x, y, rgb, rows())
    print("Initial rows", rows(), flush=True)
    state = app.send("camera", 0)
    device = state["panels"][0]["device"]
    time.sleep(.5)
    white()
    select("Marker", "Hidden")
    create("group", "Graphics")
    parents(Marker="Graphics", Hidden="Graphics", Graphics="Stage")
    white()
    select("Graphics")
    create("add", "Details")
    parents(Details="Graphics")
    select("Marker")
    edit("move", "Details")
    parents(Marker="Details", Details="Graphics", Graphics="Stage")
    white()
    select("Details")
    create("group", "Widgets")
    parents(Marker="Details", Details="Widgets", Widgets="Graphics", Graphics="Stage")
    white()
    app.send("snapshot")
    print("PASS three nested groups, sibling grouping, subgroup command and inline rename", flush=True)
    select("Graphics")
    rejected = edit("move", "Details", allow_error=True)
    assert rejected["error"] == "Rejected move", rejected
    rejected = edit("move", "Graphics", allow_error=True)
    assert rejected["error"] == "Rejected move", rejected
    parents(Marker="Details", Details="Widgets", Widgets="Graphics", Graphics="Stage")
    print("PASS self and descendant moves rejected", flush=True)
    edit("collapse", "Widgets")
    assert set(by_name()) == {"Graphics", "Widgets", "Hidden", "Background"}, rows()
    edit("collapse", "Graphics")
    assert set(by_name()) == {"Graphics", "Background"}, rows()
    white()
    edit("collapse", "Graphics")
    assert "Details" not in by_name() and "Widgets" in by_name()
    edit("collapse", "Widgets")
    parents(Marker="Details")
    print("PASS independent nested collapse state with video unchanged", flush=True)
    edit("toggle", "Graphics")
    red()
    edit("toggle", "Graphics")
    white()
    red(130, 40)
    assert by_name()["Hidden"]["visible"] is False
    edit("toggle", "Widgets")
    red()
    edit("toggle", "Widgets")
    white()
    print("PASS ancestor eye toggles preserve hidden child, verified by color samples", flush=True)
    edit("position", "Graphics", x=220, y=140)
    white(240, 160)
    red()
    edit("scale", "Graphics", x=1.5, y=1.5)
    white(280, 160)
    select("Details")
    edit("out")
    parents(Details="Graphics", Marker="Details")
    white(280, 160)
    edit("undo")
    parents(Details="Widgets", Marker="Details")
    white(280, 160)
    edit("redo")
    parents(Details="Graphics", Marker="Details")
    white(280, 160)
    select("Details")
    edit("move", "Widgets")
    parents(Details="Widgets", Marker="Details")
    white(280, 160)
    print("PASS transformed subtree movement, undo and redo, preserving output position", flush=True)
    select("Marker")
    edit("move")
    parents(Marker="Stage")
    white(280, 160)
    select("Marker")
    edit("move", "Details")
    white(280, 160)
    print("PASS reparenting into and out of scaled ancestors", flush=True)
    edit("collapse", "Widgets")
    app.send("save")
    app.exit()
    app.start()
    time.sleep(.3)
    assert set(by_name()) == {"Graphics", "Widgets", "Hidden", "Background"}, rows()
    edit("collapse", "Widgets")
    parents(Marker="Details", Details="Widgets", Widgets="Graphics", Graphics="Stage")
    assert not by_name()["Hidden"]["visible"]
    app.send("camera", 0)
    time.sleep(.5)
    white(280, 160)
    print("PASS scene save, exit, reload, visibility, position and collapse state", flush=True)
    app.send("duplicate")
    app.send("collection", 1, "B")
    app.send("edit", 1)
    time.sleep(.5)
    white(280, 160)
    app.send("edit", 0)
    time.sleep(.5)
    parents(Marker="Details", Details="Widgets", Widgets="Graphics", Graphics="Stage")
    white(280, 160)
    print("PASS nested groups across active and inactive collections on a live camera", flush=True)
    select("Widgets")
    edit("ungroup")
    assert "Widgets" not in by_name()
    parents(Marker="Details", Details="Graphics")
    white(280, 160)
    edit("undo")
    parents(Marker="Details", Details="Widgets", Widgets="Graphics")
    white(280, 160)
    edit("remove", "Graphics")
    assert set(by_name()) == {"Background"}, rows()
    red(280, 160)
    print("PASS ungroup, undo, removal of full branch", flush=True)
