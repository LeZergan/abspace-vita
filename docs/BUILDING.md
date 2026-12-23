# Building

The port needs the **SoftFP** VitaSDK, CMake 3.14 or newer, make and Python 3. The usual
hard-float VitaSDK does not work.

## Toolchain

The releases are built on Windows with:

- the [softfp-win-v2.228](https://github.com/vitasdk/buildscripts/releases/tag/softfp-win-v2.228)
  SDK (GCC 10.3.0)
- the [SoftFP vita-headers](https://github.com/vitasdk-softfp/vita-headers) at
  `238339ab54187f82a8e614544f3777afdac21d8d`, because the SDK's own headers are too old for vitaGL
- these packages from [vitasdk-softfp/packages](https://github.com/vitasdk-softfp/packages/releases/tag/master),
  unpacked into the SDK's `arm-vita-eabi` folder: SceShaccCgExt, zlib, libmathneon, vitaShaRK,
  kubridge, taihen, opensles, libsndfile, lame, mpg123, opus, libvorbis, libogg, flac

`VITASDK` must point to the SDK, and its `bin` folder must be in `PATH`.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The result is `build/angry_birds_space_vita.vpk`. With `-DCMAKE_BUILD_TYPE=Debug` the game writes
logs to `ux0:data/abspace/logs/`.

## Layout

| Path | Contents |
|---|---|
| `source/main.c`, `fusion.c`, `java.c` | start, main loop, and the Java side the game expects |
| `source/patch.c`, `binding.c`, `draw.c`, `step.c`, `physics.c`, `particles.c`, `lookup.c`, `lua_fast.c` | faster replacements for parts of the engine |
| `source/preload.c` | unpacks pictures and sounds on the other cores |
| `source/reimpl` | Android and C library functions, controls, saving, reading the APK |
| `source/vita/vita.lua` | additions that run inside the game's own Lua: button icons, LiveArea shortcuts, no ads |
| `source/vita/lang` | translations, one line per text in the order of `keys.txt` |
| `extras/livearea` | LiveArea page |

## Libraries

These are copies with changes for this port, not submodules:

| Library | Taken from | Changes |
|---|---|---|
| `lib/vitagl` | [vitaGL](https://github.com/Rinnegatamante/vitaGL) `9c23758`, without its samples | builds with the SDK above |
| `lib/so_util` | [so_util](https://github.com/Rinnegatamante/so_util) `c473237` | how the library is loaded into memory |
| `lib/falso_jni` | [FalsoJNI](https://github.com/v-atamanenko/FalsoJNI) `083d5a0` | fixes, logging |
| `lib/falso_ndk` | [FalsoNDK](https://github.com/elliencode/FalsoNDK) `7dceb3b` | none; not used by this game |
