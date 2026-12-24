# YasminS5

[![License](https://img.shields.io/badge/license-GPL--2.0--only-blue.svg)](LICENSE)
[![Upstream](https://img.shields.io/badge/fork%20of-KytyPS5%20Plus-38AAEB.svg)](https://github.com/erickmendes22/KytyPS5Plus-Android)

**A PlayStation 5 emulator for Android ARM64.**

YasminS5 is a fork of [Bachata S5 Core](https://github.com/JICA98/bachata-s5-core), which is a fork of
[KytyPS5 Plus](https://github.com/erickmendes22/KytyPS5Plus-Android) by
[erickmendes22](https://github.com/erickmendes22) /
[Daedalus Emulator](https://www.youtube.com/@daedalusemulator). It runs the x86-64 code of PS5 games
through FEXCore and translates their GPU commands to Vulkan. Nearly all of the emulator code is the work of
those projects and the ones they are based on; see [Credits](#credits).

What this fork adds to the Android app:

- installs PS5 `.pkg` files to internal storage, an SD card or a USB drive (no keys are included; encrypted
  retail packages are refused);
- debug levels in Settings and control over adb with [`tools/yasmin-adb.sh`](tools/yasmin-adb.sh); see the
  [guide in Turkish](docs/android/HATA_AYIKLAMA_VE_PKG.md);
- extra options for *Astro Bot*, not yet measured on a device;
- a reworked launcher, also in Turkish.

The app is `com.yasmins5.app` and installs next to KytyPS5 Plus. Internal names (the `KYTY_*` variables, the
Kotlin package, the native targets) keep the upstream spelling, so that upstream changes can still be merged.

## Status

Experimental. Expect crashes, wrong pictures and low frame rates. Bachata S5 Core reports *Demon's Souls*
(PPSA01341) playable in the first area at about 2 FPS on a Snapdragon 8 Gen 3 tablet with 12 GB of RAM. The
upstream project lists the games and profiles that it works on in [its README](docs/UPSTREAM_README.md).

## Changes compared with upstream

The branch `main` starts at upstream revision
[`5ba19c200`](https://github.com/erickmendes22/KytyPS5Plus-Android/commit/5ba19c20010efcce0773e43796f4dd9af8406729)
(KytyPS5 Plus 0.2.0, from its development branch). Bachata S5 Core made
these changes on top of it:

- **Use inside another app.** With the CMake option `KYTY_BACHATA_HOST_DIR` the emulator becomes part of a
  host's library instead of an SDL application. The host supplies the window, controller input, game files,
  pause, stop and trophy handling.
- **Less texture memory.** Sampled images get memory only for the array layers and mip levels that the game
  uses, and large streamed arrays are uploaded a few layers at a time. In the first area of Demon's Souls
  this reduced the sampled textures from about 2 GB to about 400 MB.
- **Textures of the last frames stay loaded** when memory is low, instead of being uploaded again in every
  frame.
- **On-screen keyboard.** The focus of the controller stays on the Shift and Symbols keys after a press, and
  a short press does not count twice at a low frame rate.

Without `KYTY_BACHATA_HOST_DIR` the embedding code is not compiled, and the project builds as it does
upstream. The other changes apply to every build.

## Building

Get the sources with their submodules:

```bash
git clone --recurse-submodules https://github.com/kyraxyg/yasmin-s5-core.git
```

**As its own Android app.** Follow the upstream [Android build guide](docs/android/CONTRIBUTING.md). The
result is the YasminS5 launcher.

**As a part of a host app.** Configure this project with the Android NDK and these options:

| Option | Meaning |
| --- | --- |
| `KYTY_BACHATA_HOST_DIR` | Folder with the host's code. It must contain `host.cmake`, which this project includes last, and the headers `ps5_host.h` and `ps5_core.h`. |
| `KYTY_SDL_SOURCE_DIR` | Optional: an SDL 3 checkout to build instead of `3rdparty/SDL3`. |

The host's code belongs to the app and is not in this repository. The calls the core makes to it are all
inside `#if defined(KYTY_BACHATA)`.

FEX is built separately. Its Android patches are in [`src/cpu/patches`](src/cpu/patches).

## Updates from upstream

Changes from upstream come in by merging, so the history and authorship of all upstream commits stay intact.
A problem that also occurs in KytyPS5 Plus is best reported
[there](https://github.com/erickmendes22/KytyPS5Plus-Android/issues).

## Game files

No games, keys, firmware or other Sony software are included, and requests for them will not be answered.
Use only games that you own and have dumped yourself.

## Credits

- [InoriRus / Kyty](https://github.com/InoriRus/Kyty): the original Kyty.
- [KytyPS5](https://github.com/KytyPS5/KytyPS5) and its
  [contributors](https://github.com/KytyPS5/KytyPS5/graphs/contributors): the PS5 core.
- [tarek369 / KytyPS5-Android](https://github.com/tarek369/KytyPS5-Android): the Android port.
- [JICA98 / Bachata S5 Core](https://github.com/JICA98/bachata-s5-core): the fork that this one continues.
- [erickmendes22 / KytyPS5 Plus](https://github.com/erickmendes22/KytyPS5Plus-Android): the fork that this one
  S5 Core follows, with its game-specific work, diagnostics and launcher.
- [FEX-Emu](https://github.com/FEX-Emu/FEX): x86-64 to ARM64 translation.

Many more projects and people contributed code, fixes and ideas. The
[complete upstream credits](docs/UPSTREAM_README.md#credits-and-acknowledgements) name them and remain valid
for this fork.

This project is not affiliated with Sony Interactive Entertainment or PlayStation, and the upstream projects
do not endorse it.

## License

[GNU General Public License version 2](LICENSE) (`GPL-2.0-only`), including the changes made in this fork.
Kyty's original MIT notice is in [LICENSES/Kyty-MIT.txt](LICENSES/Kyty-MIT.txt). Third-party components keep
their own licenses; see [LICENSES](LICENSES) and the submodules in `3rdparty`.
