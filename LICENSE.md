# DawCast License

DawCast is dual-licensed. Choose the license that fits your use case:

---

## Option 1 — GNU General Public License v3 (GPLv3)

If you are building **open-source software**, you may use DawCast under the
terms of the [GNU General Public License v3](https://www.gnu.org/licenses/gpl-3.0.html).

Key conditions:

- You must release your complete application source code under GPLv3.
- Derivative works must carry the same license.
- Attribution must be preserved.

The full license text is available at  
<https://www.gnu.org/licenses/gpl-3.0.html>.

---

## Option 2 — Commercial License

If you want to distribute DawCast or code derived from it as part of a
**closed-source or commercial product** — including VST/AU plugins, DAW
integrations, or other proprietary software — you must obtain a commercial
license.

**Contact:** <info@auditive.tokyo>

---

## Which license applies to you?

| Your use case                                          | License required   |
| ------------------------------------------------------ | ------------------ |
| Open-source project (GPLv3-compatible)                 | GPLv3 (free)       |
| Closed-source / commercial software product            | Commercial license |
| Internal / personal use (not distributed)              | GPLv3 (free)       |

---

## Third-party components

DawCast includes the following third-party software. Each component stays under
its own license, whichever option you choose above.

| Component | How it is used | License |
| --------- | -------------- | ------- |
| [JUCE](https://juce.com) 8 | Plugin and app framework (built into the plugin and DawCastRecorder) | [AGPLv3](https://www.gnu.org/licenses/agpl-3.0.html) or the commercial JUCE licence |
| [FFmpeg](https://ffmpeg.org) 9.1 | Video/audio encoding in DawCastRecorder (statically linked) | [LGPL 2.1 or later](https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html) |
| [VST 3 SDK](https://github.com/steinbergmedia/vst3sdk) 3.8 (bundled with JUCE) | VST3 plugin format | [MIT](https://opensource.org/license/mit) |
| [AudioUnitSDK](https://github.com/apple/AudioUnitSDK) (bundled with JUCE) | AU plugin format | [Apache 2.0](https://www.apache.org/licenses/LICENSE-2.0) |

Notes:

- **JUCE**: binaries built under Option 1 are distributed under the AGPLv3 terms
  of JUCE as well. Under Option 2, you need your own commercial JUCE licence.
- **FFmpeg**: built from the unmodified FFmpeg 9.1 source release, with only
  LGPL components enabled. The exact version, source URL, SHA-256 and configure
  options are in [`cmake/build_ffmpeg.sh`](cmake/build_ffmpeg.sh). The FFmpeg
  source code is available at <https://ffmpeg.org/releases/>. If you distribute
  DawCastRecorder under Option 2, you must still meet the LGPL terms for FFmpeg,
  for example by allowing users to relink it with a modified FFmpeg.

---

© 2026 AUDITIVE (auditive-tokyo). All rights reserved.
