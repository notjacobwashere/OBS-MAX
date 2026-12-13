"""Verify ultrawide imports, nested scenes and actual output frame geometry."""
import json
import re
import subprocess
import time
from runtime import BLUE, RED, YELLOW, GREEN, source, item, write_json, fixture_profile


def layout(name, width, height):
    def solid(label, color, w):
        return source(label, "color_source", dict(color=color, width=w, height=height), 3)
    def place(label, n, x=0):
        data = item(label, n, x=x)
        data.update(pos_rel={"x":(2*x-width)/height, "y":-1.0},
                    scale_rel={"x":1.0, "y":1.0}, scale_ref={"x":width,"y":height})
        return data
    edge = width // 10
    stage = source("Stage", "scene", dict(id_counter=3, items=[
        place("Background", 1), place("Left", 2), place("Right", 3, width-edge)]))
    nested = source("Nested", "scene", dict(id_counter=1, items=[place("Stage", 1)]))
    return dict(name=name, version=2, resolution=dict(x=width,y=height),
                current_scene="Stage", current_program_scene="Stage",
                scene_order=[{"name":"Stage"}, {"name":"Nested"}], groups=[],
                sources=[solid("Background", RED, width), solid("Left", BLUE, edge),
                         solid("Right", YELLOW, edge), stage, nested])


def frame(ffmpeg, device, width, height):
    result = subprocess.run([ffmpeg,"-hide_banner","-nostdin","-rtbufsize","128M","-f","dshow",
                            "-i","video="+device,"-an","-frames:v","2","-pix_fmt","rgb24","-f","rawvideo","pipe:1"],
                            capture_output=True, timeout=20)
    log = result.stderr.decode("utf8","replace")
    assert result.returncode == 0 and len(result.stdout) == 2*width*height*3, (log[:950],len(result.stdout))
    assert f"{width}x{height}" in log and re.search(r'\b60(?:\.0+)? fps\b',log), log[:950]
    return result.stdout[width*height*3:]


def verify(frame, w, h, canvas, layout_size, mid=RED):
    def pixel(x,y,expected):
        x, y = int(x), int(y)
        start = (w*y+x)*3
        value = tuple(frame[start:start+3])
        target = tuple((expected >> offset)&255 for offset in (0,8,16))
        assert len(value) == 3 and max(abs(a-b) for a,b in zip(value,target)) < 40, (w,h,canvas,layout_size,x,y,value,target)
    fit = min(canvas[0]/layout_size[0], canvas[1]/layout_size[1]) * min(w/canvas[0], h/canvas[1])
    innerW = layout_size[0]*fit
    innerH = layout_size[1]*fit
    for at in [-.40,0,.40]:
        pixel(w*.5 - .45*innerW, h*.5+innerH*at, BLUE)
        pixel(w*.5 + .45*innerW, h*.5+innerH*at, YELLOW)
        pixel(w*.5, h*.5+innerH*at, mid)
    if (w-innerW)>20:
        pixel((w-innerW)/4,h*.5,0)
        pixel(w-1-(w-innerW)/4,h*.5,0)
    if (h-innerH)>20:
        pixel(w*.5,(h-innerH)/4,0)
        pixel(w*.5,h-1-(h-innerH)/4,0)


def test_wide(app, ffmpeg):
    cfg = app.root / "config/obs-studio"
    ini = cfg / "basic/profiles/Fixture/basic.ini"
    template = ini.read_text()
    user = (cfg / "user.ini").read_text()
    for i,(width, out_w, out_h, other_w, preset) in enumerate([
            (8304,2768,480,3440,720), (3440,2752,1152,8304,1080), (5744,1912,480,8304,720)]):
        ini.write_text(template.replace("BaseCX=640",f"BaseCX={width}").replace("BaseCY=360","BaseCY=1440")
                       .replace("OutputCX=640",f"OutputCX={out_w}").replace("OutputCY=360",f"OutputCY={out_h}")
                       .replace("FPSCommon=30","FPSCommon=60"))
        (cfg / "user.ini").write_text(user)
        fixture_profile(cfg)
        imported = f"Other {i}"
        write_json(cfg / "basic/scenes/A.json",layout("A",width,1440))
        original = app.fixture / "import.json"
        write_json(original,layout(imported,other_w,1440))
        before = original.read_bytes()
        app.start()
        state = app.send("import")
        assert imported in state["collections"] and original.read_bytes() == before
        state = app.send("preview.create",title="QA-0cd2 Guest",collection=imported,scene="Stage",height=preset)
        assert state["panels"][1]["height"] == preset and state["panels"][1]["available"], state
        for k in range(2):
            state = app.send("camera",k)
            assert state["panels"][k]["active"], state
        time.sleep(.8)
        labels = [p["device"] for p in state["panels"]]
        canvas = (width,1440)
        other = (other_w,1440)
        dest = (preset*16//9, preset)
        verify(frame(ffmpeg,labels[0],out_w,out_h),out_w,out_h,canvas,canvas)
        verify(frame(ffmpeg,labels[1],*dest),*dest,canvas,other)
        print("PASS 60fps",canvas,"->",(out_w,out_h),"and",other,"->",dest,"both edges, shape and black bars")
        app.send("scene",1,"Nested")
        time.sleep(.3)
        verify(frame(ffmpeg,labels[1],*dest),*dest,canvas,other)
        app.send("edit",1)
        time.sleep(.4)
        app.send("setColor",arg=f"{GREEN:x}")
        time.sleep(.35)
        verify(frame(ffmpeg,labels[1],*dest),*dest,canvas,other,GREEN)
        verify(frame(ffmpeg,labels[0],out_w,out_h),out_w,out_h,canvas,canvas)
        app.send("edit",0)
        time.sleep(.4)
        verify(frame(ffmpeg,labels[1],*dest),*dest,canvas,other,GREEN)
        assert original.read_bytes() == before
        print("PASS nested scene survives editor handoff, live edit, original copy intact")
        app.exit()
