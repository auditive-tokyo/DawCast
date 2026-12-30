# DawCast

**Free VST3/AU Plugin!** [Download the beta](https://auditive.tokyo/?p=dsp/dawcast)

[![Open Source](https://img.shields.io/badge/Open%20Source-Yes-22c55e)](https://github.com/auditive-tokyo/DawCast)
[![License](https://img.shields.io/badge/License-GPLv3%20or%20Commercial-2563eb)](LICENSE.md)
[![Platform](https://img.shields.io/badge/macOS-Apple%20Silicon-111111?logo=apple)](docs/compatibility.md)
[![Formats](https://img.shields.io/badge/Formats-AUv2%20%7C%20VST3-0ea5e9)](#supported-formats)
[![Discussions](https://img.shields.io/github/discussions/auditive-tokyo/DawCast)](https://github.com/auditive-tokyo/DawCast/discussions)
[![Issues](https://img.shields.io/github/issues/auditive-tokyo/DawCast)](https://github.com/auditive-tokyo/DawCast/issues)

> **No virtual audio device. No routing. Just press REC.**  
> Whether you're creating tutorial videos, sending demos to clients, teaching online lessons,  
> or prepping content for Instagram Reels — DawCast records your DAW session (audio + screen) from inside the DAW.

## Overview

DawCast is a VST3/AU plugin that captures your DAW's master output audio and records your screen simultaneously — no virtual audio devices (BlackHole, Loopback, VB-Cable) required.

Insert it on your master channel, press REC, and you're recording.

- **Audio**: captured directly from DAW's internal audio buffer in `processBlock()` — zero routing setup
- **Video**: screen capture via ScreenCaptureKit at up to 60fps, hardware-accelerated by Apple Silicon
- **Output**: H.264 or ProRes 422 HQ video at a constant 60 fps, with AAC 320 kbps or uncompressed 24-bit PCM audio (MP4 for H.264 + AAC, MOV otherwise) — selectable in the plugin UI
- **Extra windows**: Record up to five plugin or app windows at the same time as separate, synchronized video files, plus one WAV of the master audio (ProRes 422 LT; needs a Mac with a ProRes encoder, which the base M1 does not have)
- **Two-process architecture**: the recorder runs as a separate background process, so it can never crash your DAW

## Supported Formats

| Format | Platform             |
| ------ | -------------------- |
| AUv2   | macOS, Apple Silicon |
| VST3   | macOS, Apple Silicon |

macOS 12.3 or later on Apple Silicon (tested on macOS 15 only; other versions are untested). Intel Macs and Windows/Linux are not supported.

For DAW-specific test results and full compatibility details, see [Compatibility Page](docs/compatibility.md).

## How It Works

```
DAW → Master Channel → DawCast Plugin
                            ├─ Writes audio to shared memory (ring buffer)
                            └─ Sends "start" command via IPC
                                          ↓
                                  DawCast Recorder (background process)
                                      ├─ Reads audio from shared memory
                                      ├─ Captures screen via ScreenCaptureKit
                                      └─ Muxes A/V with FFmpeg → MP4 / ProRes
```

## Installation

**[Download DawCast (Beta) from auditive.tokyo](https://auditive.tokyo/?p=dsp/dawcast)**

It's free. Enter your email there and the download page opens right away.

1. Close your DAW.
2. Double-click the `.pkg` and follow the steps. It installs both the AU and the VST3. To install only one, click **Customize**.
3. Open your DAW and insert DawCast on the master channel.
4. When macOS asks, allow **DawCastRecorder** in System Settings > Privacy & Security > Screen Recording.

The installer is signed and notarized by Apple. If you put an earlier version in `~/Library/Audio/Plug-Ins/`, delete that copy so your DAW does not load the old one.

### Updating from 0.1.3 or earlier

The new signature makes macOS treat the recorder as a different app. Recording is refused even though **DawCastRecorder** is still switched on in System Settings. Reset the permission once: close your DAW, run this in Terminal, then open your DAW, press REC and allow DawCastRecorder again.

```
tccutil reset ScreenCapture com.auditive.dawcast.recorder
```

Later updates keep the permission. If macOS asks once more when you switch between the AU and the VST3, click **Allow**.

See the [changelog](CHANGELOG.md) for what's new.

## Background

On macOS, recording DAW audio to video has always required a workaround — typically a virtual audio device that intercepts system audio and routes it to a recording app. This adds latency, setup friction, and a point of failure outside the DAW.

DawCast eliminates the workaround entirely. As a plugin running inside the DAW, it has direct access to the final audio buffer before it reaches the audio driver. The screen recorder is launched automatically in the background when the plugin loads, and shut down when the plugin is removed. From the user's perspective, recording a session is just pressing one button.

## Community and Feedback

- Compatibility reports: Sharing your DAW/OS/CPU test results in [Compatibility Reports](https://github.com/auditive-tokyo/DawCast/discussions/1) is highly appreciated.
- Bug reports: Please open them in [GitHub Issues](https://github.com/auditive-tokyo/DawCast/issues).
- Feature requests: Implementation scope is selective. Features that improve the core recording workflow are most likely to be considered.

## Contributors

Contributions of any kind are welcome — compatibility testing, bug fixes, and more. Contributors will be listed here by their developer or producer name.

| Name | Contribution |
| ---- | ------------ |
