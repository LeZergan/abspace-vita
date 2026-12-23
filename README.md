> [!CAUTION]
> ## WARNING: THIS PORT WAS WRITTEN WITH AI
>
> **Fully vibecoded with Claude and DeepSeek, directed and tested by LeZergan.**
>
> It has not had a complete playthrough. Expect unexpected bugs.

# Angry Birds Space — PS Vita

Unofficial PS Vita loader for the Android version of *Angry Birds Space*.

[Download](../../releases/latest) — [Setup](#setup) — [Report a problem](../../issues/new?template=bug-report.yml)

| | |
| :-- | :-- |
| Current release | 1.0.0 |
| Supported Android version | 2.2.14 |
| Data path | `ux0:data/abspace` |
| Licence | [LGPL-3.0](COPYING.LESSER) |

No Android game files are included. You must supply your own APK.

## Features

- 60 FPS in nearly every level at low clocks (CPU 333 MHz, GPU 111 MHz)
- Buttons, sticks and touch, with button icons on screen
- LiveArea pictures that jump straight into the game
- No ads, free shop, 11 languages

## Requirements

| Component | Location | Notes |
| :-- | :-- | :-- |
| [VitaShell](https://github.com/TheOfficialFloW/VitaShell/releases) | — | Used to install the VPK and copy the APK |
| [kubridge](https://github.com/bythos14/kubridge/releases) | `*KERNEL` | Required; reboot after installing |
| `libshacccg.suprx` | `ur0:data/` | [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D/releases) can install it |

## Setup

1. Install `angry_birds_space_vita.vpk` with VitaShell.
2. Copy your APK into `ux0:data/abspace/`. Any file name works.
3. Launch the game. The first boot takes a little longer.

## Controls

Every button on screen shows which Vita button presses it.

| Input | In a level |
| :-- | :-- |
| Cross + left stick | Grab and aim the bird; release Cross to fire |
| Cross in flight | Special move |
| L / R | Zoom |
| D-pad | Up opens the powers; Left, Down and Right use them |
| Triangle / Square | Mighty Eagle / Wingman |
| Start | Pause |

## Known issues

- The heaviest Danger Zone level drops to about 59 FPS.
- No cloud saves.
- Translations have not been checked by native speakers.

If something breaks, attach `ux0:data/abspace/error.log` (if there is one) and any new
`psp2core` file from `ux0:data/` to a [bug report](../../issues/new?template=bug-report.yml).

## Building from source

Requires the softfp VitaSDK. See the [build guide](docs/BUILDING.md).

## Credits

- Andy "TheFloW" Nguyen — `.so` loader groundwork, so_util, fios
- Rinnegatamante — vitaGL, vitaShaRK, so_util
- Volodymyr Atamanenko — soloader-boilerplate and FalsoJNI
- Ellie J Turner, memory-hunter, fgsfds, GrapheneCt — boilerplate and runtime work
- bythos14 — kubridge
- Doug Lea — dlmalloc; Brad Conte — SHA-1; Michael G Schwern — time conversion; the VitaSDK team
- Rovio Entertainment — game, artwork and IP; not affiliated

## Licence

Copyright © 2026 LeZergan. Licensed under the [GNU LGPL v3.0 or later](COPYING.LESSER).
Inherited parts keep their own notices ([MIT](LICENSE.MIT)). Rovio's artwork is not covered.
