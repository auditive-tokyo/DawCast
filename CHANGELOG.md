# Changelog

## 0.2.1-beta (2026-12-31)

**New**

- **Record extra windows:** capture up to five plugin or app windows at the same time as the main recording. Each window becomes its own synchronized ProRes 422 LT file, and the master audio is also saved as `Audio.wav`. This needs a Mac with a ProRes encoder, which the base M1 does not have.
- **One installer:** the AU and VST3 now come in a single `.pkg`, signed and notarized by Apple. No Terminal commands are needed anymore.
- **New download page:** DawCast is now distributed from [auditive.tokyo](https://auditive.tokyo/?p=dsp/dawcast) and labeled as a beta until it has been tested in more DAWs and macOS versions.

**Fixed**

- Removing DawCast and inserting it again could leave it disconnected from the recorder.
- Output folders with non-English names, such as Japanese, were created with garbled names.

**Upgrading:** the installer puts the plugins in `/Library/Audio/Plug-Ins/`. If you put an earlier version in `~/Library/Audio/Plug-Ins/`, delete that copy so your DAW does not load the old one. You also need to allow screen recording again, once. See [Updating from 0.1.3 or earlier](README.md#updating-from-013-or-earlier).

## 0.1.3 (2026-12-28)

- Recordings keep the aspect ratio of the display.
- Fixed dropped frames, and matched the length of the audio and the video.
- Better quality: higher audio bitrate, a constant 60 fps, tighter audio/video sync and correct color information.
- Built for macOS 12.3 or later.

## 0.1.2 (2026-12-26)

- Custom region recordings keep the full Retina resolution.
- The recorder no longer depends on FFmpeg from Homebrew.
- Corrected the license name and added the list of third-party software.

## 0.1.1 (2026-05-09)

- FFmpeg is now built into the recorder instead of being loaded from Homebrew.

## 0.1.0 (2026-05-03)

First public release.

- HD and 4K output resolutions.
- Fixed the capture scale on Retina displays.
