<p align="center">
  <img src="docs/assets/logo/mohreloaded.svg" alt="Medal of Honor Reloaded" width="460">
</p>

# MoH Reloaded: native Vulkan

**MoH Reloaded** (Medal of Honor Reloaded) brings [OpenMoHAA](https://github.com/openmoh/openmohaa) natively to modern hardware. This is its `vulkan` branch: OpenMoHAA with a Vulkan renderer of its own, for 64-bit Linux and Windows. It plays Medal of Honor: Allied Assault (MoHAA), Spearhead and Breakthrough with your retail game data, on existing MOHAA and OpenMoHAA servers.

| Branch | Renderer |
|---|---|
| [`metal`](https://github.com/fortemoh/MoH-Reloaded/tree/metal) | Metal, macOS on Apple Silicon |
| **`vulkan`** (this one) | Vulkan, Linux and Windows |

> [!IMPORTANT]
> **This is a fork, not the upstream project.** Report problems on [this repository's tracker](https://github.com/fortemoh/MoH-Reloaded/issues) (say which branch: `metal` or `vulkan`), not on upstream's tracker or Discord.

- **Vulkan, drawn its own way.** Upstream's GL1 renderer with every OpenGL call replaced, then redesigned: the world is uploaded once per map, and a map's pipelines are built while it loads, so nothing stalls. No OpenGL is left.
- **Low input latency, and fast.** Less time from input to screen than upstream's GL1 renderer, and about half its CPU time per frame, in real matches.
- **Movement apart from the frame rate** (`cl_movefps`, below).
- **Smooth matches.** What used to load in the middle of a match now loads with the map.
- **The Omaha sound mixer** (JayRewd's) instead of OpenAL, with HRTF for headphones.
- **Same game online** ([below](#online)).

## Install

You need your own copy of the original game: the download doesn't include the game's files. Then it takes a few minutes.

### First, find your game folder

Your **game folder** is the folder that has a folder named `main` in it. Inside `main` are the game's files `Pak0.pk3` to `Pak6.pk3`. If you have the expansions, `mainta` (Spearhead) and `maintt` (Breakthrough) are next to `main`. You don't need them to play Allied Assault.

- **On Windows, with the game installed:** right-click the game's shortcut on the desktop, choose **Properties**, and look at **Start in**. That is your game folder. It is often `C:\GOG Games\Medal of Honor - Allied Assault War Chest` or `C:\Program Files (x86)\EA Games\MOHAA`.
- **On Linux, with the GOG installer:** unpack it with [innoextract](https://github.com/dscharrer/innoextract). Install it (`sudo apt install innoextract` on Ubuntu or Debian), then run it on the installer in a terminal, with your installer's name: `innoextract setup_medal_of_honor_2.0.0.21.exe`. It makes a folder named `app`: that is your game folder.
- **From the CDs:** install the game and its [official patches](docs/markdown/01-intro/01-installation.md#installing-official-patches-cd-only) first.
- **From another computer:** copy its whole game folder.

> [!IMPORTANT]
> **Windows:** if your game folder is inside `C:\Program Files` or `C:\Program Files (x86)`, copy the whole folder somewhere else first, for example to `C:\Games\MOHAA`, and use that copy. Windows doesn't let the game save anything inside Program Files.

### Windows

You need 64-bit Windows 10 or 11 and a graphics driver with Vulkan (any current AMD, NVIDIA or Intel driver has it).

1. Download `mohreloaded-1.0.1-windows.zip` from [Releases](https://github.com/fortemoh/MoH-Reloaded/releases/latest). (`1.0.1` is the version: a newer download has a higher number.)
2. Right-click the zip, choose **Extract All**, then click **Extract**.
3. Open the extracted folders until you see `mohlauncher.exe` and `mohreloaded.exe`. They are in a folder named `mohreloaded-1.0.1-windows`.
4. Select everything there (**Ctrl+A**) and copy it (**Ctrl+C**).
5. Open your game folder and paste (**Ctrl+V**). The files go next to `main`, not inside it. The download's own small `main` folder (sounds for headphones and hit markers) merges with yours. If Windows asks about files that are already there, replace them.
6. Install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe). Most PCs with games already have it; installing it again does no harm.
7. Double-click `mohlauncher.exe` in your game folder. This is [MoHAA Launcher](#mohaa-launcher). If Windows says **Windows protected your PC**, click **More info**, then **Run anyway**.
8. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
9. Click **Single player** to start at the game's main menu, or type a server's address and click **Connect**.

### Linux

You need a 64-bit PC with Ubuntu 22.04, Debian 12, Fedora 36 or newer, and a Vulkan driver (Mesa's, or NVIDIA's).

1. Download `mohreloaded-1.0.1-linux.tar.gz` from [Releases](https://github.com/fortemoh/MoH-Reloaded/releases/latest). (`1.0.1` is the version: a newer download has a higher number.)
2. Extract it: right-click it in your file manager and extract it there, or type `tar xf mohreloaded-1.0.1-linux.tar.gz` in a terminal. You get a folder named `mohreloaded-1.0.1-linux`.
3. Copy everything inside `mohreloaded-1.0.1-linux` into your game folder, next to `main`. The download's own small `main` folder (sounds for headphones and hit markers) merges with yours: if asked, merge the folders and replace the files. In a terminal: `cp -r mohreloaded-1.0.1-linux/. /path/to/your/game/folder/`
4. Start `mohlauncher` in your game folder: double-click it, or open a terminal in the game folder and type `./mohlauncher`. This is [MoHAA Launcher](#mohaa-launcher).
5. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
6. Click **Single player** to start at the game's main menu, or type a server's address and click **Connect**.

### It doesn't work

| What you see | What to do |
|---|---|
| MoHAA Launcher says **No game found: choose your MOHAA folder.** | The launcher isn't in your game folder, or you started it from inside the zip. Copy all the download's files into the folder that has `main` in it, next to `main`, and start the launcher from there. |
| **No mohreloaded.exe beside the launcher or in …** (`mohreloaded` on Linux) | Only the launcher was copied. Copy all the download's files. |
| **Can't write to the game folder** | The game folder is protected: on Windows it is inside Program Files, on Linux it belongs to the system (such as `/usr/games`). Copy the whole game folder somewhere of your own (`C:\Games\MOHAA`, your home folder) and install into that copy. |
| **SH** or **BT** can't be picked | Your game folder has no `mainta` (Spearhead) or `maintt` (Breakthrough). |
| Windows says `VCRUNTIME140.dll` or `MSVCP140.dll` was not found | Install the Microsoft Visual C++ Redistributable (Windows step 6). |
| The game stops with a message that starts with **Vulkan:** | Your graphics driver has no Vulkan. On Windows, install the newest driver from AMD, NVIDIA or Intel. On Linux, install Mesa's Vulkan driver (`mesa-vulkan-drivers` on Ubuntu, Debian and Fedora) or NVIDIA's driver. |
| The launcher asks you to check an unfinished update | Close the game and all launchers. Copy `mohlauncher-recovery` to a safe place. Its `old` folder may contain the only remaining copies of replaced files. Restore those files to their original paths or reinstall a complete download by hand. Once you have checked the installation, move `mohlauncher-recovery` out of the game folder and restart the launcher. |
| MoHAA Launcher never offers updates | If you have a download from before the rename (`openmohaa-…`, `…-linux-amd64` or `…-windows-x64`), copy the new download over it by hand once. For current builds, the launcher needs a network connection and a release checksum: without them it says "Couldn't check for updates" at the bottom, and tries again every 5 minutes. |

### Good to know

- **Next time,** start `mohlauncher` again. Each time it checks for a newer build and offers it: click **Update**. Your settings stay.
- **A desktop shortcut on Windows:** right-click `mohlauncher.exe`, then **Send to** → **Desktop (create shortcut)** (on Windows 11, click **Show more options** first).
- **Where things are saved:** started from MoHAA Launcher, the game keeps its settings, saves, screenshots, demos and logs in the game folder, and the launcher keeps your servers and their passwords there too (`mohlauncher.json`). Started otherwise, settings go to `~/.config/openmohaa/` and saves and screenshots to `~/.local/share/openmohaa/` on Linux, all of them to `%APPDATA%\openmohaa\` on Windows, as with upstream's OpenMoHAA.
- **Without the launcher:** `mohreloaded` (`mohreloaded.exe`) starts Allied Assault; add `+set com_target_game 1` for Spearhead or `+set com_target_game 2` for Breakthrough. On Linux you can also leave the game folder as it is and start the game from the extracted folder: `./mohreloaded +set fs_basepath /path/to/your/game/folder`.
- **A dedicated server** is its own download, `mohreloaded-server-1.0.1-linux.tar.gz` or `mohreloaded-server-1.0.1-windows.zip`: `mohreloaded-server` and `game.v16.so` (`game.v16.dll`), to copy into the game folder next to `main`. Its `INSTALL.txt` has the commands; the settings are in upstream's [server guide](docs/markdown/02-running/02-running-server.md).
- `INSTALL.txt` in the download has these steps too.

### MoHAA Launcher

`mohlauncher` (`mohlauncher.exe` on Windows) starts Allied Assault, Spearhead or Breakthrough at its main menu (**Single player**) or on a server (**Connect**).

- **Servers:** the address, the server's password and the RCON password. **Bookmark** keeps a server in the list with its passwords, four at most (Allied Assault's has MoH Reloaded FFA built in).
- **Settings:** your name, **Discord presence** (off unless you turn it on), the resolution and the display mode. Only what you change in the launcher goes to the game.
- **Updates** are offered when your game isn't the build of [the release](https://github.com/fortemoh/MoH-Reloaded/releases/latest), and the release has a SHA-256 checksum for your download. The launcher checks the size and checksum before installing changed files. If it can't finish, it tries to restore the originals. See [troubleshooting](#it-doesnt-work) if it asks you to check the installation.
- **Join links:** a link such as `https://join.mohreloaded.com/#ffa.mohreloaded.com`, `https://join.mohreloaded.com/#151.80.234.90:12204/sh` or `https://join.mohreloaded.com/#151.80.234.90:12204/sh/k3Xp9q` starts the game on that server: the server, the game (`aa`, `sh` or `bt`; without one it is Allied Assault) and, if the server has one, its password, which is used for that one start and never saved. Links work once the launcher has been started from the game folder with the game beside it.
- **Portable:** it writes only into the game folder: `mohlauncher.json` (your servers and their passwords), and the game's configs, saves, screenshots, demos and logs. The one exception makes it the program for join links: on Windows the registry key `HKEY_CURRENT_USER\Software\Classes\mohreloaded`, on Linux the file `~/.local/share/applications/mohreloaded-links.desktop` and two lines in `~/.config/mimeapps.list`. To undo it, delete the key, or the file and the lines.

Its source is [`launcher/desktop`](launcher/desktop) (Rust and Slint). Builds of newer commits: [CI on this branch](https://github.com/fortemoh/MoH-Reloaded/actions/workflows/branches-build.yml?query=branch%3Avulkan) (`out-linux-amd64`, `out-windows-x64`; needs a GitHub login, kept for a few days).

## Settings that matter here

Lowest input latency, as played on a 240 Hz display (tearing allowed):

```
seta com_maxfps 250
seta r_fullscreen 1
```

Change settings in the console (`seta name value`) or at launch (`+set name value`); display settings apply after `vid_restart`, sound settings after `snd_restart`. A config saved by an older build keeps its old values (`com_maxfps 85`, `cl_maxpackets 30`, the crosshair's `4 3 1`; `cl_cmdfps` is `cl_movefps` now): set the new ones yourself. Every setting in full, with how it was measured: [`docs/settings.md`](docs/settings.md). Upstream's default is in brackets.

| Setting | Default | What it does |
|---|---|---|
| `cl_movefps` | `100` | Movement apart from the frame rate: commands at this rate (85 to 125 a second), each as long at any frame rate. `0`: stock, one per frame. |
| `cl_movesubgrid` | `1` | A shot or jump in the first half of a step gets a command of its own at the half step, so it reaches the server sooner. |
| `com_maxfps` | `125` (`85`) | The frame cap, exact. `0`: uncapped. |
| `cl_maxpackets` | `125` (`30`) | Every command in its own packet. |
| `m_dpi`, `m_turn` | `800`, `0` | Turn distance (cm/360) from your mouse's DPI. With `m_turn` set, it stays the same when the field of view or the DPI changes. |
| `m_csmode`, `m_cssens` | `0`, `1.25` | CS Mode: your Counter-Strike sensitivity, at CS's field of view (90). |
| `cl_nullbinds` | `0` | `1`: of two opposite keys, the newest press wins (like Snap Tap; some communities count it as unfair). |
| `cl_ctrlbindings` | `0` | `1` turns on the Ctrl and Del bindings (`ctrlbind`); `cl_altbindings` is now only the Alt and Ins ones. |
| `useprimary` | (a command) | Bound to a key, it takes out your rifle, SMG, MG or heavy weapon. |
| `r_fullscreen`, `r_noborder` | `1`, `0` | Fullscreen. `r_fullscreen 0` with `r_noborder 1`: a borderless window; `0` `0`: a window (more latency). |
| `r_fastSync` | `0` | `1`: no tearing, without tying the frame rate to the display's (it costs some latency). |
| `r_vkSubmitThread` | `0` | `1`: a thread of its own presents the frames, for drivers that stall there. |
| `r_maxDlights` | `4` | Dynamic lights kept at once, 0 to 64. |
| `r_gamma` | `1` | Brightness; on Linux it now works, after `vid_restart`. |
| `r_uselod` | `0` (`1`) | Soldiers and weapons at full detail at any distance. Not saved in configs: set it at launch or in `autoexec.cfg`. |
| `r_depthClamp` | `2` | Walls you lean into stay whole instead of opening up. `1`: the map's own surfaces only; `0`: stock. It stays `2` online. |
| `r_fatpvs`, `sv_fatpvs` | `32`, `32` | No walls (and, on a server this build hosts, no players) missing at the few spots where the map's visibility data falls short. |
| `r_temporal` | `0` | Enhanced Rendering, after `vid_restart`: the four effects below need it. |
| `r_taa`, `r_ao`, `r_motionBlur`, `r_dof` | `0` | Anti-aliasing, ambient occlusion (soft shadows where surfaces meet), motion blur and depth of field (focused on what you aim at). |
| `r_aoQuality`, `r_motionBlurQuality`, `r_dofQuality` | `2`, `1`, `1` | Their quality: `0` to `3` for ambient occlusion, `0` to `2` for the other two. |
| `r_hdrOutput` | `0` | `1`: HDR output on a display in HDR mode; `2`: the HDR look on any display. |
| `r_saturation` | `1.1` | The 3D view's saturation with Enhanced Rendering. |
| `r_vibrance`, `r_contrast` | `1`, `1` | The whole picture's colour (`0` grey to `2`) and contrast (`0.5` to `2`). |
| `cg_hudstyle` | `1` | The HUD's layout: `1` CS:GO's, `2` CS2's, `3` Classic. |
| `cg_hud_csgo_alivecount`, `cg_hud_alivecount` | `1`, `0` | In round-based modes, players alive beside the score instead of a card for each player, in the CS:GO and CS2 styles. |
| `cg_hud_radar_zoom`, `cg_hud_radar_centered` | `0.5`, `1` | The radar's zoom. `cg_hud_radar_centered 0`: the radar doesn't show past the map's edges (your dot leaves its middle). |
| `cg_crosshair_length`, `cg_crosshair_gap`, `cg_crosshair_thickness`, `cg_crosshair_color` | `8`, `4`, `2`, `FFFFFF` | The crosshair, by default CS2's, in pixels at 1080 lines. |
| `cg_crosshair_alpha`, `cg_crosshair_outline`, `cg_crosshair_dot`, `cg_crosshair_t` | `255`, `0`, `0`, `0` | CS2's other crosshair settings. `crosshair_import` sets them all from a CS2 crosshair code, `crosshair_export` gives yours. |
| `cg_scope_t`, `cg_scope_width` | `1`, `2` | The Kar98's scope as a T (no top arm). `0`: the Springfield's cross. The scope lines' thickness, in pixels at 1080 lines. |
| `cg_hitmarker`, `cg_hitmarker_sound` | `0`, `none` | A hitmarker, and a hit sound (`thump`, `classic` or `beep`), when the server reports a hit. |
| `cg_viewmodel_movedrop` | `1` | How far the gun dips while you run, `0` to `1`. |
| `cg_righthand` | `1` | `0`: the gun in your left hand. |
| `cl_scoreboardcursor` | `0` | `1`: a right click with the scoreboard open gives a cursor that sorts its columns. |
| `cg_spectatefirstperson` | `0` | Spectate through the followed player's eyes (**F** switches it). |
| `s_speaker_type` | `0` | `1`: 3D sound for headphones (HRTF). Set it at launch. |
| `s_ambientvolume` | `1` | `0` turns the soundtrack off entirely. |
| `s_cinematic` | `0` | `1` mutes the maps' background ambience and loudest set pieces, so steps and shots are clearer. |
| `cg_tauntsounds` | `1` | `0` mutes other players' taunts. |
| `cg_remotePrediction` | `1` | Other players drawn where your shot will find them (stock servers have no lag compensation). `cg_remotePredictionMaxLead`, `cg_remotePredictionPush` and `cg_remotePredictionSmooth` tune it. |
| `cg_viewkickPrediction` | `0` | `1`: learns view kick timing from multiplayer snapshots. New input can change the kick sent to the server before the next frame is drawn. At high ping the view can kick before the sound and flash. `0`: stock timing, also used in single player, demos and while spectating. |
| `cl_discordPresence` | `0` | `1`: your Discord profile shows what you're playing. |
| `toggleconsole` | | The console key is the key left of `1` on every keyboard layout, as stock, and always works (`ui_console` and `cl_consoleKeys` are gone). For a second key: *Console* in Options: Keys, or `bind F10 toggleconsole`. |

## Online

- It plays on stock MOHAA and OpenMoHAA servers: the network protocol and the server's game code are upstream's.
- Backpedal and strafe move at the original game's speeds (upstream OpenMoHAA's are 25% and 18% faster). On an upstream OpenMoHAA server, the server corrects you slightly while you do.
- On a server this build hosts, SMGs and rifles have the original's top speeds and guns are ready to fire on the original's frames. On purpose unlike the original, bullets also reach heads and arms outside a player's box, and a respawn is allowed as soon as the death animation ends ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-101 and SD-103). Deaths play as the original's unless the server sets `g_deathanims 1`, which plays the mix of death animations the game's files write (SD-102).
- On purpose unlike the original, players meet terrain where they touch it and grenades don't go through it on a server this build hosts; other grenade bounces are the original's, so lineups work ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-107). Your movement is predicted the same way: on a stock or upstream OpenMoHAA server, the server corrects you slightly now and then on terrain.
- On purpose unlike the original, whose arrow points the wrong way, the damage arrow points at who hits the vehicle you drive, on a server this build hosts.
- A server receives one command per `cl_movefps` step, as from a stock client at that frame rate.

In full: [`docs/settings.md`](docs/settings.md#online).

## Building

Linux needs CMake 3.25 or later, Ninja, Clang or GCC, Flex, Bison, SDL 3 (3.2.0 or later; the downloads and CI use 3.4.18) and the Vulkan headers 1.4 (Khronos' Vulkan-Headers; distributions' packages may be too old: Ubuntu 22.04's are):

```bash
sudo apt-get install -y cmake ninja-build clang lld flex bison
```

SDL 3 is `libsdl3-dev` on Ubuntu 25.04 and later and Debian 13 (`SDL3-devel` on Fedora). Ubuntu 22.04 and 24.04 have none: build SDL 3.4.18 as CI does, with the X11 and Wayland development files (without them SDL can't open a window):

```bash
sudo apt-get install -y libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libdecor-0-dev libegl1-mesa-dev libdrm-dev libgbm-dev libudev-dev libpulse-dev libasound2-dev
git clone --depth 1 -b release-3.4.18 https://github.com/libsdl-org/SDL.git
cmake -S SDL -B SDL/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDL_TESTS=OFF -DCMAKE_INSTALL_PREFIX="$PWD/sdl3"
cmake --build SDL/build && cmake --install SDL/build
```

and add `-DSDL3_DIR="$PWD/sdl3/lib/cmake/SDL3"` to the configure line below.

```bash
git clone --depth 1 -b v1.4.341 https://github.com/KhronosGroup/Vulkan-Headers.git
cmake -S Vulkan-Headers -B Vulkan-Headers/build -DCMAKE_INSTALL_PREFIX="$PWD/vulkan-headers"
cmake --install Vulkan-Headers/build
```

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVulkanHeaders_DIR="$PWD/vulkan-headers/share/cmake/VulkanHeaders"
cmake --build build
```

Run it from `build/Release` with your game data: `./mohreloaded +set fs_basepath /path/to/mohaa`. Or install it into the game folder (`-DCMAKE_INSTALL_PREFIX=/path/to/mohaa`, then `cmake --install build`), and with an SDL 3 built as above copy it there too: `cp -L sdl3/lib/libSDL3.so.0 /path/to/mohaa/`. `glslc` is only needed to change the shaders, the Vulkan validation layers only for `r_vkValidation`. CI builds Linux and Windows on every push (`.github/workflows/branches-build.yml`). The version is in `cmake/identity.cmake`; a version tag (`v1.0.1`, once the code says 1.0.1) makes a draft release (`.github/workflows/tags-publish-release.yml`), published by hand.

## Looks and limits

- **Looks like upstream's GL1 renderer**, except dynamic lights: per pixel, up to 64, on doors and lifts too.
- **Measured on Linux**, on an AMD Radeon 780M (Mesa's RADV, KDE Plasma on Wayland), and played on an NVIDIA RTX 4070 Ti. Reports are welcome. On a Wayland desktop the game is a native Wayland client (`SDL_VIDEODRIVER=x11` runs it under Xwayland).
- **No macOS build:** on a Mac, play the `metal` branch.

## More

- The full record of the port (the plan, every measurement, how each part works, the tests): [`code/renderervk/README.md`](code/renderervk/README.md).
- Upstream, its documentation and community: [openmoh/openmohaa](https://github.com/openmoh/openmohaa). Its guides in [`docs/markdown`](docs/markdown) apply here except for the renderer, the sound system and building.
- Thanks to the OpenMoHAA team for the engine (built on [ioquake3](https://github.com/ioquake/ioq3) and the F.A.K.K SDK), to JayRewd for the Omaha sound mixer, the renderer work merged here and the ideas re-implemented, and to notuern for testing on NVIDIA.
- OpenMoHAA is GPL-2.0 ([`COPYING.txt`](COPYING.txt)). It is an independent project, not affiliated with or endorsed by Electronic Arts.
