# OBS MAX Beta 1 for Windows

OBS MAX is an independently modified edition of OBS Studio 33.0.3, based on upstream commit `f2aa9ce69caa7239ef26660b5889de4f53d9880e`. This folder contains the application sources, OBS submodules, launch code and integration tests. See [the user guide](frontend/max/START%20HERE.txt) for the controls, and [COPYING](COPYING) and [AUTHORS](AUTHORS) for the project license and credits. Third-party libraries retain their own licenses.

## Build

Extract to a short, writable Windows path. Use CMake 3.28 or later with the Visual Studio 17 2022 generator, Visual Studio 2022 v143 C++ x64 and x86 build tools including ATL, the Windows 10.0.26100.0 SDK and Python 3.11 or later. Run the following from the extracted source root in PowerShell. Keep the quotes around the version argument. OBS CMake downloads the pinned third-party dependencies, including Qt and CEF, on first configure.

```powershell
cmake -S . -B build_x64 -G "Visual Studio 17 2022" -A "x64,version=10.0.26100.0" -T v143 -DENABLE_BROWSER=ON -DVIRTUALCAM_GUID=A3FCE0F5-3493-419F-958A-ABA1250EC20B -DENABLE_CCACHE=OFF -DENABLE_WHATSNEW=OFF -DOBS_MAX_TESTS=OFF '-DOBS_VERSION_OVERRIDE=33.0.3-modified'
$env:_CL_ = "/MP6"
cmake --build build_x64 --config RelWithDebInfo --parallel 1 -- /nr:false
python frontend/max/tests/package.py build_x64 "../OBS MAX" --zip "../OBS MAX.zip"
```

Build the whole solution to include the Direct3D, OpenGL and scripting runtimes. Use an empty destination. The packaging script checks that the test bridge is disabled. The native launcher sets the program directory. The editor and the dock use the standard OBS Studio profile and scene collection folders, including custom locations. MAX keeps its own window state and preview layout locally. Pass `--max-isolated` to use only the package's local library. Close other editors before editing shared files. See the guide for recovery behavior.

On first launch MAX registers three numbered per-user DirectShow cameras in both Windows registry views. Open the dock’s gear > Number of cameras to change the count. The Camera dropdown assigns a preview to a number. Devices stay listed and send standby frames on exit by default. Use zero cameras to remove all numbered devices, or disable persistence before closing MAX. The main OBS camera is separate. Avoid using regsvr32 to install these modules.

## Development tests

Do these in a separate copy without other OBS MAX cameras running. Use a Windows desktop session. The tests create new application folders and synthetic scenes, then temporarily start and stop test cameras. Use a fresh destination per suite. The browser test requires Node, Playwright, Chrome and Edge. The native client test needs the x86 and x64 test receivers built below.

```powershell
cmake -S . -B build_x64 -DOBS_MAX_TESTS=ON
cmake --build build_x64 --config RelWithDebInfo --parallel 1 -- /nr:false
cmake -S frontend/max/tests/receiver -B probe32 -G "Visual Studio 17 2022" -A Win32
cmake -S frontend/max/tests/receiver -B probe64 -G "Visual Studio 17 2022" -A x64
cmake --build probe32 --config Release
cmake --build probe64 --config Release
& .\probe32\Release\max-fit.exe
& .\probe64\Release\max-fit.exe
foreach ($suite in "smoke","routing","live","projectors","shared","profiles","groups","wide","stress","cycles","receivers","idle","browser","interrupted") {
    python -u frontend/max/tests/runtime.py --runtime build_x64/rundir/RelWithDebInfo --destination "../test-$suite" --suite $suite --ffmpeg ffmpeg --client32 probe32/Release/max-receiver.exe --client64 probe64/Release/max-receiver.exe
    if ($LASTEXITCODE -ne 0) { throw "Check failed for $suite" }
}
```

The routing suite uses the settings dialog and camera dropdowns to test counts, standby devices, multiple previews of the same profile, cancellation, live swaps and persistence. The live suite applies video changes while receivers are connected. The projector suite checks the real projector code with synthetic scenes and an offscreen fullscreen window. The browser suite verifies live reassignment and device-count changes with two open camera tracks. Test-enabled sessions use separate identities and synthetic camera names.

The shared-library suite builds two synthetic Studio libraries, redirects APPDATA for the test process only and checks default and custom locations, live updates, wide formats, simultaneous operation and conflicting edits. The shared test flag requires a marker in the fixture. The idle suite connects both native Windows clients before starting a camera and keeps them open across restarts and list repair.

The interruption test intentionally terminates only the test process in the marked destination, then relaunches it and checks recovery. For the final release reconfigure with tests OFF and rebuild. `frontend/max/tests/portable.py` runs the packaged launcher in a disposable copy and captures the app window for review.

## Where to look

- In shared-library mode, `MaxStorage.cpp` reads Studio's plugin enablement for InputUI. `frontend/plugin-manager/PluginModuleLoader_Windows.cpp` finds the existing Windows InputUI plugin under ProgramData before browser sources load. MAX keeps its own plugin preferences and honors disabled modules, portable overrides and safe mode. The third-party plugin and local overlay files stay on the user's computer.
- `frontend/max` implements the dock, shared library selection and conflict handling, video profiles, live previews, imported collections, isolated scene loading, numbered cameras and assignment controls, launcher and tests.
- `frontend/components/SourceTree*` and `frontend/widgets/OBSBasic*` implement native nested group actions, main canvas editing, collection lifecycle and the Windows portable layout.
- `libobs/obs-scene.c` contains recursive group handling. `libobs/obs-view.c` and `libobs/obs-video.c` implement fitted camera rendering. `libobs/obs.c` exposes per-view raw video callbacks.
- `plugins/win-dshow/virtualcam-module` and `shared/obs-shared-memory-queue` implement the Windows DirectShow receiver, unique device identities and separate shared video buffers.
- The source archive omits build trees, user settings, installed software, signing keys and prebuilt dependencies.
