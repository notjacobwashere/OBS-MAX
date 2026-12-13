# OBS MAX Beta 1

**[Download for Windows x64](https://github.com/notjacobwashere/OBS-MAX/releases/download/v1.0.0-beta.1/OBS-MAX-Beta-1-Windows-x64.zip)** · [Release notes](https://github.com/notjacobwashere/OBS-MAX/releases/tag/v1.0.0-beta.1) · [User guide](frontend/max/START%20HERE.txt) · [Build from source](BUILD%20OBS%20MAX.md)

OBS MAX is an independent Windows edition of [OBS Studio](https://github.com/obsproject/obs-studio) for running several scene previews and virtual cameras in one window. It is based on OBS Studio 33.0.3 and is unaffiliated with the OBS Project.

## Get started

1. Back up your OBS profiles and scene collections, then close regular OBS. MAX uses the same library by default, so saved edits can affect both apps. For a separate library, start a fresh copy with `OBS MAX.exe --max-isolated`.
2. Extract the entire Windows ZIP to a writable folder you plan to keep. Open **OBS MAX.exe**. This beta is unsigned.
3. Choose **Docks → OBS MAX** if the panel is hidden. Click **+ New Preview**, select a profile, then pick a collection and scene. You can open the same profile several times.
4. Change scenes on individual cards. Edit sources in the main OBS canvas. Use **Projector** for a separate window or a fullscreen view. In **Sources**, right-click a group to create a subgroup.
5. Choose a number on the card and click **Start Camera**. Select that same **OBS MAX Camera** number in your video app. Idle numbers show a standby image.

## Discord and camera setup

MAX registers three Windows DirectShow cameras by default. Change the count from 0 to 32 using the gear beside **Import**. In Discord, use **Voice & Video → Camera** or the arrow beside the camera button in a call. The standard **OBS Virtual Camera** is separate.

If Discord shows old names, finish any active share before pressing **Ctrl+R** in Discord. Reloading can briefly disconnect voice and end a stream. Switching a scene on an existing camera keeps the same device name.

**Before deleting or moving MAX**, stop all MAX cameras, set the camera count to zero and save. The registrations point into the extracted folder.

## Compatibility

Some camera apps cache device lists or video sizes. Third-party sources may need their original plugins and media. If you use [InputUI](https://github.com/notjacobwashere/InputUI-For-OBS), leave it installed and enabled in regular OBS. See the [guide](frontend/max/START%20HERE.txt) for setup, recovery and limitations.

## Source and credits

This repository contains the modified source snapshot, including the OBS submodule contents. The release source ZIP also includes dependency notices. See [COPYING](COPYING), [AUTHORS](AUTHORS) and [build instructions](BUILD%20OBS%20MAX.md). Third-party components retain their respective licenses.
