# Angry Birds Space for PS Vita

A port of the Android version of Angry Birds Space (2.2.14) to the PlayStation Vita. It runs the
game's own code natively on the Vita, reading everything from your copy of the APK.

**The game is not included.** You need your own Angry Birds Space 2.2.14 APK.

## Features

- 60 fps in nearly every level, at low clocks to save the battery (CPU 333 MHz, GPU 111 MHz)
- Full button and stick controls, with the matching button shown on everything you can press
- Touch controls as on a phone
- LiveArea page whose pictures are shortcuts: continue, a random level, the next boss, the map, the ice world
- No ads, no links to social networks; everything in the shop is free
- Follows the console's language: English, Japanese, Simplified Chinese, German, French, Spanish,
  Italian, Portuguese, Brazilian Portuguese, Polish and Russian

## Install

You need a Vita with HENkaku or h-encore and two common plugins:

- [kubridge](https://github.com/bythos14/kubridge/releases): put `kubridge.skprx` in `ur0:tai/`,
  add it under `*KERNEL` in `ur0:tai/config.txt`, and reboot
- `libshacccg.suprx`: run [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D) once

Then:

1. Install the VPK from the [releases](../../releases) with VitaShell.
2. Copy your APK into `ux0:data/abspace/`. Any file name works.
3. Start the game.

The first start takes a little longer. Progress is saved in `ux0:data/abspace/save/`.

## Controls

| Input | In menus | In a level |
|---|---|---|
| Touch | As on a phone | As on a phone, with two-finger zoom |
| Cross | The button that shows the Cross icon | Hold to grab the bird, release to fire; in flight, the bird's special move |
| Left stick | Next button or level | Aim while Cross is held |
| D-pad | Same as the left stick | Up opens the power row; Left, Down and Right use the powers; fine aiming while Cross is held |
| Circle | Back | Pause |
| Triangle / Square | As shown on screen | Mighty Eagle / Wingman |
| L / R | Turn pages | Zoom |
| Right stick | Pointer | Zoom |
| Start | Back to the game | Pause |

If your console confirms with Circle, Cross and Circle are swapped.

## Known issues

- The heaviest Danger Zone level measured drops to about 59 fps.
- There are no online features, so no cloud saves.
- The translations have not been checked by native speakers. They are in
  [`source/vita/lang`](source/vita/lang), and corrections are welcome.
- Pictures with text, such as the planets' signs, are only translated where the game does it.

If something goes wrong, an `error.log` appears in `ux0:data/abspace/`. Please attach it to your
report, along with any new `psp2core` file from `ux0:data/`.

## Building

See [docs/BUILDING.md](docs/BUILDING.md).

## Credits

- **LeZergan**: this port
- [TheFloW](https://github.com/TheOfficialFloW): the original Android so-loader
- [Rinnegatamante](https://github.com/Rinnegatamante): [vitaGL](https://github.com/Rinnegatamante/vitaGL),
  [so_util](https://github.com/Rinnegatamante/so_util) and vitaShaRK
- [Volodymyr Atamanenko](https://github.com/v-atamanenko): [SoLoBoP](https://github.com/v-atamanenko/soloader-boilerplate),
  which this port is built on, and [FalsoJNI](https://github.com/v-atamanenko/FalsoJNI)
- [Ellie J Turner](https://github.com/elliencode), [memory-hunter](https://github.com/memory-hunter),
  [fgsfds](https://github.com/fgsfds) and GrapheneCt: SoLoBoP and FalsoNDK
- [bythos14](https://github.com/bythos14): kubridge
- Doug Lea: dlmalloc; Brad Conte: SHA-1

## License

GNU Lesser General Public License, version 3 or later, the same as vitaGL: see
[COPYING.LESSER](COPYING.LESSER) and [COPYING](COPYING). Parts from SoLoBoP and the original
so-loader remain under the [MIT license](LICENSE.MIT); the libraries in `lib` keep their own.

Angry Birds, its characters and the artwork on the LiveArea page belong to Rovio Entertainment.
They are not covered by this license. This is an unofficial fan project, not affiliated with or
endorsed by Rovio or Sony.
