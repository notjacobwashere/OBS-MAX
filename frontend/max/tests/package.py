"""Assemble a clean Windows portable distribution. Refuse test builds."""
import argparse
import hashlib
from pathlib import Path
import shutil
import zipfile

def package(build, dest, archive=None):
    source = Path(__file__).resolve().parents[3]
    runtime = build / "rundir/RelWithDebInfo"
    app = runtime / "bin/64bit/obs-max.exe"
    binary = app.read_bytes()
    assert "OBS_MAX_TESTS:BOOL=OFF" in (build / "CMakeCache.txt").read_text()
    for token in ("--obs-max-test","--obs-max-shared-test","--max-test-other-editor","obs-max-test.flag","preview.create","profile.create","OBS_MAX_TRACE_ALLOCATIONS"):
        for encoding in ("ascii","utf-16le"):
            assert token.encode(encoding) not in binary, "Test build " + token
    launcher = build / "frontend/RelWithDebInfo/OBS MAX.exe"
    assert launcher.exists()
    for name in ("bin/64bit/libobs-d3d11.dll","bin/64bit/libobs-opengl.dll","bin/64bit/libobs-winrt.dll",
                 "data/obs-scripting/64bit/obslua.dll","data/obs-scripting/64bit/_obspython.pyd",
                 "data/obs-scripting/64bit/obspython.py"):
        if not (runtime/name).is_file():
            raise RuntimeError(f"Missing {name}. Build the entire solution before packaging.")
    dest.mkdir(exist_ok=False,parents=True)
    for folder in ("bin","core","data"):
        shutil.copytree(runtime / folder,dest / folder,
             ignore=shutil.ignore_patterns("*.pdb","*.exp","*.lib","obs64.exe","*.bat","*.ilk","*.map","__pycache__"))
    for name in ["COPYING","AUTHORS"]:
        shutil.copy2(source/name,dest/name)
    shutil.copy2(source/"frontend/max/START HERE.txt",dest)
    shutil.copy2(launcher,dest)
    for name in ("bin/64bit/obs-max.exe","bin/64bit/obs.dll","core/win-dshow/data/obs-virtualcam-module32.dll",
                 "core/win-dshow/data/obs-virtualcam-module64.dll","OBS MAX.exe"):
        assert (dest / name).is_file()
    files = [p for p in dest.rglob("*") if p.is_file()]
    print("Staged",len(files), "files",sum(p.stat().st_size for p in files),"bytes")
    print("Launcher",hashlib.sha256(launcher.read_bytes()).hexdigest())
    print("OBS MAX",hashlib.sha256(binary).hexdigest())
    if archive:
        with zipfile.ZipFile(archive,"x",compression=zipfile.ZIP_DEFLATED,compresslevel=5) as out:
            for path in sorted(files):
                out.write(path,path.relative_to(dest.parent))
        with zipfile.ZipFile(archive) as check:
            assert check.testzip() is None
        print("Archive",archive.stat().st_size,hashlib.file_digest(archive.open("rb"),"sha256").hexdigest())

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("dest",type=Path)
    parser.add_argument("--zip",type=Path)
    args = parser.parse_args()
    package(args.build.resolve(),args.dest.resolve(),args.zip)
