# KytyPS5 Android: roadmap / what's next

_Last updated: 2026-10-23._ Items are ordered by expected gain per effort. Anyone can pick one up; open an issue
saying which so work isn't duplicated.

## Done recently

- **GPU front-end threads:** spin handoffs plus prime-core placement give Astro Bot Performance mode +34%
  (15.2 → 20.4 fps). The sustained thermals of the prime-core placement over long sessions are still to be checked.

## Next

1. **Walk-worker memory lock.** The SRT walk workers spend about 10% of their time in futex calls inside
   `WorkerWalk::Read`, on the backing store's `std::shared_mutex` in `memoryAddressSpace.inc`. A read-mostly
   lock, or lock-free reads, is the next front-end win.
2. **Performance mode toggle in the in-game menu.** Switch presets without going back to the launcher.
   Small and self-contained (Kotlin, `android/app/.../presets`).
3. **Zero-copy guest memory → Vulkan (Commandos / UE5).** UE5 spends its frame copying large guest buffers.
   - `VK_EXT_external_memory_host` is not in Turnip, and soft-dirty is not in the 6.6 kernel, so this needs
     either a Turnip patch or an import path via AHardwareBuffer/dma-buf.
   - Estimate 1.5–2 weeks. Without it UE5 games stay unplayable.
4. **Upstream round 2.** These upstream KytyPS5 commits conflict with our front-end, caches and shader changes and need porting:
   - **a358b847:** the flip-wait stall moves into the command processor.
   - **b5405794 and 4059179e:** colour-clear selection on the GPU and proven compute fills, which cut GPU→CPU readbacks.
   - **More shader work:** the remaining DPP/ALU instruction cuts and the DPP crash fix 9dcff95e.
   - **Later:** the bindless image-heap series and the shader "Profile" refactor.
   - **Note:** upstream 66f488a1 makes boolean options value-less, so the app's launch arguments must change with it.
5. **More games.** Each new title shows which fixes generalise. Please report the title ID, how far it gets,
   fps, and a log (`--printf-direction File`, `files/_kyty.txt`).
6. **Resolution patches for more titles.** This follows the Astro `perf720` method: find the render-size tables
   in rodata, ship a `--game-patch` JSON in a preset. See `android/app/src/main/assets/presets/PPSA21567/perf720/`.

## Known problems

- Astro Bot: blocky edges in Performance mode (half-rate RT edges); a sky stripe with the `kyty-a830 v4` driver
  (use mainline v32).
- **Handheld gyro: code written, not tested on a device** (seen missing on versionCode 119, AYN Odin 3, 2026-12-26).
  Astro Bot steers the ship by tilting the pad, and that did nothing: the Odin 3 has its gyroscope and accelerometer
  (qmi8658) as Android device sensors, not on the pad. `WindowCreate` now sets `SDL_HINT_GAMECONTROLLER_SENSOR_FUSION`,
  so SDL gives the device sensors, turned for the landscape screen, to pads that have none
  (`src/graphics/presentation/window/window.cpp`, `src/libs/controller.cpp`). To check on the device: tilt directions,
  the emulated tilt still working, and a pad with its own gyroscope. `SDL_GAMECONTROLLER_SENSOR_FUSION=0` turns it off.
- **The Odin 3's burn-in protection covers the game** (same run). `com.odin.settings` draws "Anti-image-retention pixel
  refresh" over the game about every 25 s for up to 10 s. `GameActivity` already sets `FLAG_KEEP_SCREEN_ON`, and it
  also came up while the scene moved and injected pad buttons were pressed; a tap closes it. The trigger is not known
  yet. To do: find out what the service watches (touch only, or the low frame rate) and whether an app can opt out.
- Delivery Service: shadows look like simple blobs. That seems to be the game's own low-spec choice; an HLE trace
  showed no under-reporting.
- The tablet throttles after a few minutes of heavy load. Any A/B must compare runs at the same GPU clock step
  (the `[perf-probe]` line).

## Tried and ruled out (don't redo without new evidence)

- **Submit and barriers:** submit coalescing (Turnip v32 `vkQueueSubmit` blocks on the GPU), barrier narrowing,
  label forwarding.
- **Guest memory tracking:** fault windows > 64 KiB, ordered drains, "hot page" tracking (−17%), soft-dirty page
  tracking (not in the kernel).
- **Drivers and scaling:** the `kyty-a830 v4` driver (slower), `--render-scale` for UE5 (UE renders its own size),
  reporting 1080p VideoOut to UE.
- **Memo:** the SRT memo while walk fan-out is on (−27% on Astro, hence `auto`).
- **Dead ends:** BVH emulation variants; skipping RT entirely (+1.9 fps at most).
