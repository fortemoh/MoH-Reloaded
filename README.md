<p align="center">
  <img src="docs/assets/logo/mohreloaded.svg" alt="Medal of Honor Reloaded" width="460">
</p>

# MoH Reloaded: native Metal for Apple Silicon

**MoH Reloaded** (Medal of Honor Reloaded) brings [OpenMoHAA](https://github.com/openmoh/openmohaa) natively to modern hardware. This is its `metal` branch: a native macOS port for Apple Silicon Macs. It plays Medal of Honor: Allied Assault (MoHAA), Spearhead and Breakthrough with your retail game data, on existing MOHAA and OpenMoHAA servers.

| Branch | Renderer |
|---|---|
| **`metal`** (this one) | Metal, macOS on Apple Silicon |
| [`vulkan`](https://github.com/fortemoh/MoH-Reloaded/tree/vulkan) | Vulkan, Linux and Windows |

> [!IMPORTANT]
> **This is a fork, not the upstream project.** Report problems on [this repository's tracker](https://github.com/fortemoh/MoH-Reloaded/issues) (say which branch: `metal` or `vulkan`), not on upstream's tracker or Discord.

- **Metal only.** Hand-written Metal shaders: no OpenGL, no translation layers (no MoltenVK, ANGLE or similar).
- **Native macOS.** AppKit and GCMouse (raw mouse input) for the window, keyboard and mouse, and the port's own sound mixer on Core Audio. No SDL, no OpenAL.
- **Low input latency, and fast.** The test Mac measured about 2 ms from reading mouse input to reported presentation. The benchmark demo used about 4.5× less CPU time per frame than GL1.
- **Same game online** ([below](#online)).
- **Leaning in the campaign**, as in multiplayer (the original game didn't allow it).
- **New menus and HUD.** A new main menu, Options with every setting and the keys, one weapon menu that also picks your side and soldier, an Esc menu over the game, a load screen with the map's photo, and the HUD in CS:GO's or CS2's layout (`cg_hudstyle`). The stock menus, the stock HUD and the intro videos are gone.

Needs an Apple Silicon Mac (M1 or later) with macOS 26 or later. Developed and measured on an M4 Mac mini with a 240 Hz display.

## Install

You need your own copy of the original game: the download doesn't include the game's files. Then it takes a few minutes.

### First, find your game folder

Your **game folder** is the folder that has a folder named `main` in it. Inside `main` are the game's files `Pak0.pk3` to `Pak6.pk3`. If you have the expansions, `mainta` (Spearhead) and `maintt` (Breakthrough) are next to `main`. You don't need them to play Allied Assault.

- **From another computer:** copy its whole game folder to your Mac.
- **With the GOG installer:** unpack it with [innoextract](https://github.com/dscharrer/innoextract). Install it with [Homebrew](https://brew.sh) (`brew install innoextract`), then run it on the installer in Terminal, with your installer's name: `innoextract setup_medal_of_honor_2.0.0.21.exe`. It makes a folder named `app`: that is your game folder.
- **From the CDs:** the game must have its [official patches](docs/markdown/01-intro/01-installation.md#installing-official-patches-cd-only).

### Steps

1. Download `mohreloaded-1.0.1-mac.zip` from [Releases](https://github.com/fortemoh/MoH-Reloaded/releases/latest). (`1.0.1` is the version: a newer download has a higher number.)
2. Double-click the zip. You get a folder named `mohreloaded-1.0.1-mac`.
3. **Unblock it, once.** The apps aren't notarized by Apple, so macOS blocks them until you do this. Open **Terminal** (in Applications → Utilities). Type `xattr -dr com.apple.quarantine ` with a space at the end, drag the `mohreloaded-1.0.1-mac` folder onto the Terminal window (that types its path), and press Return. Nothing is shown when it works. The line looks like this:
   ```bash
   xattr -dr com.apple.quarantine ~/Downloads/mohreloaded-1.0.1-mac
   ```
4. Copy `mohreloaded.app` and `mohlauncher.app` from that folder into your game folder, next to `main`.
5. Double-click `mohlauncher.app` in your game folder. This is [MoHAA Launcher](#mohaa-launcher). If macOS asks whether it may access files, click **Allow**.
6. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
7. Click **Single Player** to start at the game's main menu, or type a server's address and click **Connect**.

**Rather not use Terminal?** Skip step 3. After step 4, double-click `mohlauncher.app`: macOS refuses to open it. Open **System Settings** → **Privacy & Security**, scroll down, and click **Open Anyway**. MoHAA Launcher then unblocks both apps itself and restarts. This works for `mohlauncher.app` only: after **Open Anyway** on `mohreloaded.app`, the game can't find your game files.

### It doesn't work

| What you see | What to do |
|---|---|
| macOS won't open `mohlauncher.app` or `mohreloaded.app` | Step 3 was skipped. Do it now, but drag your game folder onto Terminal instead of the download's folder. |
| The game says **The download is still quarantined** | Click **Copy Line and Quit**, open Terminal, paste the line (**Cmd+V**), press Return, and start again. |
| MoHAA Launcher says **No game found: choose your MOHAA folder.** | The launcher isn't in your game folder. Copy both apps into the folder that has `main` in it, next to `main`, and start the launcher from there. |
| **No mohreloaded.app beside the launcher or in …** | Only the launcher was copied. Copy `mohreloaded.app` too. |
| **Can't write to the game folder** | The game folder is on a drive or in a folder you can't write to. Copy the whole game folder somewhere of your own, such as your home folder, and copy the two apps into that copy. |
| **SH** or **BT** can't be picked | Your game folder has no `mainta` (Spearhead) or `maintt` (Breakthrough). |
| MoHAA Launcher never offers updates | Your download is from before the rename (`openmohaa-metal-1.0.0-…`, or `mohreloaded-1.0.0-macos-arm64.zip`). Download the new one by hand once, do step 3 on it, copy its two apps into the game folder, and delete the old `openmohaa.app`. Your settings stay. |

### Good to know

- **Next time,** start `mohlauncher.app` again. Each time it checks for a newer build and offers it: click **Update**. Your settings stay. macOS may ask for access to the game folder again after an update (the permission belongs to that exact build): click **Allow**. A new download you get by hand needs step 3 again.
- **Where things are saved:** settings, saves, screenshots, demos and logs go into the game folder (`main/configs/omconfig.cfg`, `main/screenshots/`, …), as in the original game, or into `~/Library/Application Support/openmohaa/` if the game folder isn't writable. An older `main/configs/omconfig.cfg` in the game folder wins over the settings in Application Support: delete it to keep those. Started from MoHAA Launcher, everything goes into the game folder, with your servers and their passwords (`mohlauncher.json`).
- **Without the launcher:** `mohreloaded.app` starts Allied Assault. For Spearhead or Breakthrough, open Terminal in the game folder and type `open mohreloaded.app --args +set com_target_game 1` (or `2`).
- `INSTALL.txt` in the download has these steps too.

### MoHAA Launcher

`mohlauncher.app` starts Allied Assault, Spearhead or Breakthrough at its main menu (**Single Player**) or on a server (**Connect**).

- **Servers:** the address, the server's password and the RCON password. **Bookmark** keeps a server in the list with its passwords, four at most (Allied Assault's has MoH Reloaded FFA built in).
- **Settings:** your name, **Discord presence**, the resolution and the display mode (the fullscreen Space, exclusive or borderless fullscreen, a window). For exclusive fullscreen at another size than the screen's: **Fit**, **Stretch** or **1:1** (`r_fullscreenStretch`). Only what you change in the launcher goes to the game.
- **Updates:** at each start it offers a newer build, and replaces the apps safely: if anything goes wrong, your files stay as they were. The line at the bottom says whether you're up to date.
- **Join links:** `https://join.mohreloaded.com/#ffa.mohreloaded.com` starts Allied Assault on that server, `https://join.mohreloaded.com/#151.80.234.90:12204/sh` Spearhead, and `https://join.mohreloaded.com/#151.80.234.90:12204/sh/k3Xp9q` joins with the password `k3Xp9q`, which is used for that one join and never saved. The game is `aa`, `sh` or `bt`; without one it is Allied Assault. Links work when the launcher is in the game folder with the game beside it and has been started once. The launcher writes nothing for them: macOS records the link type from the app itself, and forgets it when you delete the app.
- **Portable:** it writes only into the game folder: `mohlauncher.json` (your servers and their passwords), and the game's configs, saves, screenshots, demos, logs and state files. A config kept in Application Support is copied over once.

Its source is [`launcher/macos`](launcher/macos) (SwiftUI: `launcher/macos/bundle.sh` makes the app, `swift test` there checks its logic); `port/release.sh` puts it into the zip.

## Settings that matter here

This low-latency example was tested on a 240 Hz display. For uncapped rendering, change `com_maxfps` to `0` and keep `cl_movefps` enabled. See the [frame cap comparison](docs/settings.md#settings).

```
seta cl_movefps 100
seta com_maxfps 480
seta r_fullscreen 1
seta r_noborder 1
seta r_swapInterval 0
seta in_mouseRaw 1
seta m_filter 0
```

Change settings in the console (`seta name value`) or at launch (`open mohreloaded.app --args +set name value`); display settings apply after `vid_restart`. A config saved by an older build keeps its old values (`m_filter 1`, the crosshair's `4 3 1`, `r_blackOutDisplays 0`; `cl_cmdRate` is `cl_movefps` now): set the new ones yourself. Every setting in full, with how it was measured: [`docs/settings.md`](docs/settings.md). Upstream's default is in brackets.

| Setting | Default | What it does |
|---|---|---|
| `cl_movefps` | `100` | Movement apart from the frame rate: commands at this rate (85 to 125 a second), each as long at any frame rate. `0`: stock, one per frame. |
| `cl_movesubgrid` | `1` | A shot or jump in the first half of a step gets a command of its own at the half step, so it reaches the server sooner. |
| `com_maxfps` | `125` (`85`) | The frame cap, exact. `0`: uncapped. With `cl_movefps 0` it is also the command rate: stay at 250 or below. |
| `cl_maxpackets` | `125` (`30`) | Every command in its own packet. |
| `in_mouseRaw` | `1` | Raw mouse input, no macOS acceleration. `0`: AppKit's mouse events. |
| `m_filter` | `0` (`1`) | `1` averages each frame's mouse movement with the last frame's. |
| `m_dpi`, `m_turn` | `800`, `0` | Turn distance (cm/360) from your mouse's DPI. With `m_turn` set, it stays the same when the field of view or the DPI changes. |
| `m_csmode`, `m_cssens` | `0`, `1.25` | CS Mode: your Counter-Strike sensitivity, at CS's field of view (90). |
| `cl_nullbinds` | `0` | `1`: of two opposite keys, the newest press wins (like Snap Tap; some communities count it as unfair). |
| `cl_ctrlbindings` | `0` | `1` turns on the Ctrl and Del bindings (`ctrlbind`); `cl_altbindings` is now only the Alt and Ins ones. |
| `useprimary` | (a command) | Bound to a key, it takes out your rifle, SMG, MG or heavy weapon. |
| `r_fullscreen`, `r_noborder` | `1`, `0` | `1` `1`: the fullscreen Space, the cleanest mode. `1` `0`: exclusive fullscreen. `0`: a window (more latency). |
| `r_borderlessWindow` | `0` | With `r_fullscreen 1` and `r_noborder 1`: a borderless window instead of a fullscreen Space. |
| `r_fullscreenStretch` | `0` | Exclusive fullscreen at another size than the screen's: `0` fits it, `1` stretches it, `2` shows it 1:1. |
| `r_blackOutDisplays` | `1` | Other displays go black while the game is fullscreen, so they can't hold back its frames. |
| `r_swapInterval` | `0` | `0` allows tearing. `1` enables VSync, which prevents tearing and can add latency. |
| `r_uselod` | `0` (`1`) | Soldiers and weapons at full detail at any distance. Not saved in configs: set it at launch or in `autoexec.cfg`. |
| `r_depthClamp` | `2` | Walls you lean into stay whole instead of opening up. `1`: the map's own surfaces only; `0`: stock. It stays `2` online. |
| `r_fatpvs`, `sv_fatpvs` | `32`, `32` | No walls (and, on a server this build hosts, no players) missing at the few spots where the map's visibility data falls short. |
| `r_temporal` | `0` | Enhanced Rendering: the four effects below need it. |
| `r_taa`, `r_ao`, `r_motionBlur`, `r_dof` | `0` | Anti-aliasing, ambient occlusion (soft shadows where surfaces meet), motion blur and depth of field (focused on what you aim at). |
| `r_aoQuality`, `r_motionBlurQuality`, `r_dofQuality` | `2`, `1`, `1` | Their quality: `0` to `3` for ambient occlusion, `0` to `2` for the other two. |
| `r_vibrance`, `r_contrast` | `1`, `1` | The whole picture's colour (`0` grey to `2`) and contrast (`0.5` to `2`). |
| `cg_hudstyle` | `1` | The HUD's layout: `1` CS:GO's, `2` CS2's, `3` Classic. |
| `cg_hud_csgo_alivecount`, `cg_hud_alivecount` | `1`, `0` | In round-based modes, players alive beside the score instead of a card for each player, in the CS:GO and CS2 styles. |
| `cg_hud_radar_zoom`, `cg_hud_radar_centered` | `0.5`, `1` | The radar's zoom. `cg_hud_radar_centered 0`: the radar doesn't show past the map's edges (your dot leaves its middle). |
| `cg_crosshair_length`, `cg_crosshair_gap`, `cg_crosshair_thickness`, `cg_crosshair_color` | `8`, `4`, `2`, `FFFFFF` | The crosshair, by default CS2's, in pixels at 1080 lines. `ui_crosshair 0` hides it. |
| `cg_crosshair_alpha`, `cg_crosshair_outline`, `cg_crosshair_dot`, `cg_crosshair_t` | `255`, `0`, `0`, `0` | CS2's other crosshair settings. `crosshair_import` sets them all from a CS2 crosshair code, `crosshair_export` gives yours. |
| `cg_scope_t`, `cg_scope_width` | `1`, `2` | The Kar98's scope as a T (no top arm). `0`: the Springfield's cross. The scope lines' thickness, in pixels at 1080 lines. |
| `cg_hitmarker`, `cg_hitmarker_sound` | `0`, `none` | A hitmarker, and a hit sound (`thump`, `classic` or `beep`), when the server reports a hit. |
| `cg_viewmodel_movedrop` | `1` | How far the gun dips while you run, `0` to `1`. |
| `cg_righthand` | `1` | `0`: the gun in your left hand. |
| `cl_scoreboardcursor` | `0` | `1`: a right click with the scoreboard open gives a cursor that sorts its columns. |
| `cg_spectatefirstperson` | `0` | Spectate through the followed player's eyes (**F** switches it). |
| `s_speaker_type` | `0` | `1`: 3D sound for headphones (Apple's HRTF). |
| `s_ambientvolume` | `1` | `0` turns the soundtrack off entirely. |
| `s_cinematic` | `0` | `1` mutes the maps' background ambience and loudest set pieces, so steps and shots are clearer. |
| `cg_tauntsounds` | `1` | `0` mutes other players' taunts. |
| `cg_remotePrediction` | `1` | Other players drawn where your shot will find them (stock servers have no lag compensation). |
| `cg_viewkickPrediction` | `0` | `1`: learns view kick timing from multiplayer snapshots. New input can change the kick sent to the server before the next frame is drawn. At high ping the view can kick before the sound and flash. `0`: stock timing, also used in single player, demos and while spectating. |
| `cl_discordPresence` | `0` | `1`: your Discord profile shows what you're playing. |
| `toggleconsole` | | The console key is the key left of `1` on every keyboard layout, as stock, and always works (`ui_console` and `cl_consoleKeys` are gone). For a second key: *Console* in Options: Keys, or `bind F10 toggleconsole`. |
| `cl_latencyStats` | `0` | `1` summarizes mouse timing through presentation when available. `2` also logs individual frames. |

## Online

- It plays on stock MOHAA and OpenMoHAA servers: the network protocol and the server's game code are upstream's.
- Backpedal and strafe move at the original game's speeds (upstream OpenMoHAA's are 25% and 18% faster). On an upstream OpenMoHAA server, the server corrects you slightly while you do.
- On a server this build hosts, SMGs and rifles have the original's top speeds and guns are ready to fire on the original's frames. On purpose unlike the original, bullets also reach heads and arms outside a player's box, and a respawn is allowed as soon as the death animation ends ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-101 and SD-103). Deaths play as the original's unless the server sets `g_deathanims 1`, which plays the mix of death animations the game's files write (SD-102).
- On purpose unlike the original, players meet terrain where they touch it and grenades don't go through it on a server this build hosts; other grenade bounces are the original's, so lineups work ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-107). Your movement is predicted the same way: on a stock or upstream OpenMoHAA server, the server corrects you slightly now and then on terrain.
- On purpose unlike the original, whose arrow points the wrong way, the damage arrow points at who hits the vehicle you drive, on a server this build hosts.
- A server receives one command per `cl_movefps` step, as from a stock client at that frame rate.
- No GUID: this client sends no `cl_guid`, as the original game's clients don't.
- **A dedicated server** is its own download, `mohreloaded-server-1.0.1-mac.zip`: `mohreloaded-server` and `game.v16.dylib`, to copy into the game folder next to `main` (clear the download's quarantine first, as in step 3). Its `INSTALL.txt` has the commands; the settings are in upstream's [server guide](docs/markdown/02-running/02-running-server.md). It hasn't been played on a Mac yet.

In full: [`docs/settings.md`](docs/settings.md#online).

## Building

You need macOS 26, Xcode with the macOS 26 SDK and its **Metal Toolchain** component (Xcode → Settings → Components, or `xcodebuild -downloadComponent MetalToolchain`), and CMake, Ninja and Bison 3:

```bash
brew install cmake ninja bison
```

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PWD/install"
```

```bash
cmake --build build
```

```bash
cmake --install build
```

The install signs `install/lib/mohreloaded/mohreloaded.app` ad hoc (the game libraries are inside it): don't change files inside the app afterwards. If CMake doesn't find Homebrew's Bison, add `-DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison"`; if the build says "Metal shader compiler not found", add `-DMETAL_TOOLCHAIN_BIN="$(dirname "$(xcrun -f metallib)")"`. CI builds exactly this on every push (`.github/workflows/macos-metal.yml`). The version is in `cmake/identity.cmake`, shared with the `vulkan` branch. The scripts in `port/` are the developer's benchmark, screenshot and latency tools for one machine.

Apple Clang release builds use [compiler profiles](port/profiles/README.md) for the client and its gameplay module. To build without them, add `-DMETAL_PGO=OFF` to the configure command.

## Looks and limits

- **Looks like GL1**, except on purpose: every dynamic light lights the world (MOHAA lit nothing on arm64) and doors and lifts, models are at full detail, walls you lean into stay whole (`r_depthClamp`), the HUD's text keeps its place at every resolution, and `r_gamma` is applied in the final pass.
- **Tested on one Mac.** Reports from other Macs and ProMotion displays are welcome.
- **Not notarized**, hence the quarantine step.
- **At low frame caps** (about 60 or less) with `cl_movefps` on, the game keeps a CPU core busy between frames to send each command on time.
- **Removed:** gamepads and joysticks, the `openmohaa://` link handler, the update checker; Windows, Linux and Intel Macs.

## More

- The full record of the port (every decision, measurement and session): [`docs/METAL_PORT_PLAN.md`](docs/METAL_PORT_PLAN.md).
- Upstream, its documentation and community: [openmoh/openmohaa](https://github.com/openmoh/openmohaa). Its guides in [`docs/markdown`](docs/markdown) apply here except for Windows, Linux, the launchers, where configs go (in Install, above) and building.
- Thanks to the OpenMoHAA team for the engine (built on [ioquake3](https://github.com/ioquake/ioq3) and the F.A.K.K SDK), to JayRewd, whose ideas were measured and re-implemented here, and to notuern for the sub-grid.
- OpenMoHAA is GPL-2.0 ([`COPYING.txt`](COPYING.txt)). It is an independent project, not affiliated with or endorsed by Electronic Arts.
