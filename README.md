# GTA VI Video Player for Xbox 360

A minimal XSDK C++ player for the two user-uploaded videos. On XEX launch it opens the 720p display and immediately starts drawing the JPEG sequence full-screen. There is no loading screen, menu, setup screen, title overlay, or on-screen text.

## Video files

The uploaded `GTA 6 - 1 [z_RUhg96MiI].mkv` and `GTA 6 2 .mp4` clips were joined in that order. The merged preview is 640×360 H.264/AAC at 30 FPS and 1:54 long. The XEX uses the sequential JPEGs and does not currently play the preview's audio.

The prepared `gta6_video` folder contains `frame_00001.jpg` through `frame_03424.jpg` at 640×360. Extract the `gta6_video` folder from the provided ZIP to the Xbox HDD root so the first frame is at `hdd:/gta6_video/frame_00001.jpg`. The app auto-plays frames at approximately 30 FPS and returns to the dashboard when the sequence ends. Press **B** to stop playback early; there is no button prompt on screen.

## Build

Pushes to `main` run `.github/workflows/build.yml`. The workflow builds the Xenosworks XSDK PowerPC toolchain, compiles `gta6_xbox_360.xex`, and publishes it as the `gta6-xbox-360-video-player` workflow artifact.
