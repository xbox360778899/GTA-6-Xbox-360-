# GTA VI Fan Prank Demo for Xbox 360

This unofficial XSDK C++ demo shows a GTA VI-inspired first-time setup screen and a main menu, then plays two user-provided trailer videos as a full-screen JPEG sequence. It is a fan-made mockup only, not a Rockstar Games product; it contains no GTA VI game code or gameplay.

## Processed videos

The uploaded `GTA 6 - 1 [z_RUhg96MiI].mkv` and `GTA 6 2 .mp4` clips have been joined in that order. The merged preview is 640×360 H.264/AAC at 30 FPS and 1:54 long. The Xbox app consumes the video frames as JPEGs; it does not currently play the merged file's audio.

The prepared `gta6_video` folder contains `frame_00001.jpg` through `frame_03424.jpg` at 640×360. Download the prepared archive, extract it, and copy its `gta6_video` folder to the Xbox HDD root. The app reads `hdd:/gta6_video/frame_00001.jpg` onward.

## Controls and setup

Use D-pad up/down to select Screen Narration, Navigation, UI Text & Subtitle Size, or Finish Setup. Press **A** or left/right to change a setting; press **A** on Finish Setup to continue. **B** backs out to the main menu.

On the main menu, **A** on Start begins playback and **B** exits. During playback, **B** returns to the main menu. Reaching the end of the sequence also returns to the menu.

These setup values are a visual demo simulation: the prerecorded trailer cannot dynamically change its baked-in subtitles, and the app does not provide speech narration or live route guidance.

## Build

Pushes to `main` run `.github/workflows/build.yml`. The workflow builds the Xenosworks XSDK PowerPC toolchain, compiles the XEX, and publishes the `gta6-fan-prank-xbox-360` workflow artifact.
