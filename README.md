# GTA VI Fan Prank Demo for Xbox 360

An unofficial XSDK C++ demo scaffold for Xbox 360. It displays a simulated loading screen, a local first-time setup menu, and a main menu, then plays an extracted JPEG sequence from the console HDD. This is a fan-made prank/demo only: it is not a Rockstar Games product and contains no GTA VI game code or gameplay.

## Build

Pushes to `main` run the GitHub Actions workflow in `.github/workflows/build.yml`. The workflow builds the Xenosworks XSDK PowerPC toolchain, compiles the XEX, and publishes it as the `gta6-fan-prank-xbox-360` workflow artifact.

## Prepare the trailer frames on a PC

Install FFmpeg, create an output folder, and run this from the directory containing the uploaded MP4:

```bash
mkdir -p gta6_video
ffmpeg -i "GTA 6 Loading Screen (FULL) – First Look! [l4ukT5Ie-Go].mp4" \
  -vf "fps=30,scale=640:360:flags=fast_bilinear" \
  -q:v 4 -start_number 1 "gta6_video/frame_%05d.jpg"
```

This creates `frame_00001.jpg`, `frame_00002.jpg`, and so on. Copy the resulting `gta6_video` folder to the Xbox 360 HDD root so the console paths are `hdd:/gta6_video/frame_00001.jpg`, etc. The player displays frames at approximately 30 FPS, accepts **B** to stop playback, and returns to the dashboard when the sequence ends. Keep frames at 640×360 or smaller for practical decode and memory use.

## Controls

- Setup screen: D-pad up/down to navigate, left/right or **A** to change a setting, **A** on Continue to proceed, **B** to leave.
- Main menu: **A** on START GAME begins playback; **B** exits.
- Playback: **B** exits.
