# Compatibility

## Platform Requirements

|                  |                                                         |
| ---------------- | ------------------------------------------------------- |
| **OS**           | macOS only (Windows / Linux not supported at this time) |
| **macOS version** | macOS 12.3 Monterey or later (tested on macOS 15 only; other versions are untested) |
| **Architecture** | Apple Silicon (arm64) — Intel Macs are not supported    |
| **Formats**      | AUv2, VST3                                              |

> The distributed binary is arm64-only and is not a universal build.
>
> macOS 12.3 is required by ScreenCaptureKit. Recording a custom region needs macOS 14.2 or later; on older versions DawCast records the entire display instead.

---

Tested environments are listed below. If you have tested DawCast on a configuration not listed below, please share your results in [Compatibility Reports page](https://github.com/auditive-tokyo/DawCast/discussions/1) — your contribution will help the community. Thank you!

## Tested Configurations

| DAW             | OS                   | CPU          | Format     | Status   |
| --------------- | -------------------- | ------------ | ---------- | -------- |
| Ableton Live 12 | macOS 15.3.1 (24D70) | Apple M4 Pro | AUv2, VST3 | ✅ Works |
| Logic Pro       | —                    | —            | AUv2       | —        |
| Cubase          | —                    | —            | VST3       | —        |
| Bitwig Studio   | —                    | —            | VST3       | —        |
| Reaper          | —                    | —            | AUv2, VST3 | —        |
| Studio One      | —                    | —            | AUv2, VST3 | —        |
