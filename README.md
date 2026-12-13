# MoH Reloaded

<p align="center">
  <img src="https://github.com/fortemoh/moh-icons/raw/main/logo/lockup/mohaa-lockup-garamond-reloaded.svg" alt="Medal of Honor Reloaded, with the Allied Assault, Spearhead and Breakthrough icons" width="800">
</p>

<p align="center"><a href="https://mohreloaded.com"><b>mohreloaded.com</b></a></p>

**MoH Reloaded** (Medal of Honor Reloaded, formerly MoHAA Reloaded) brings [OpenMoHAA](https://github.com/openmoh/openmohaa) natively to modern hardware, with renderers of its own instead of OpenGL. It plays Medal of Honor: Allied Assault (MoHAA), Spearhead and Breakthrough with your retail game data, on existing MOHAA and OpenMoHAA servers.

| Branch | For | Renderer |
|---|---|---|
| [**`metal`**](https://github.com/fortemoh/MoH-Reloaded/tree/metal) | macOS on Apple Silicon | Metal |
| [**`vulkan`**](https://github.com/fortemoh/MoH-Reloaded/tree/vulkan) | 64-bit Linux and Windows | Vulkan |

This branch, `main`, holds only this page: [Install](#install) · [What's new](#whats-new) · [Settings guide](#settings-guide).

> [!IMPORTANT]
> **This is a fork, not the upstream project.** Report problems on [this repository's tracker](https://github.com/fortemoh/MoH-Reloaded/issues), with the branch you play, not on upstream's tracker or Discord.

## Install

You need your own copy of the original game: the download doesn't include the game's files. Then it takes a few minutes. The download for your computer is on [Releases](https://github.com/fortemoh/MoH-Reloaded/releases/latest):

| Your computer | Download | Steps |
|---|---|---|
| Windows 10 or 11, 64-bit | [`mohreloaded-1.0.0-windows.zip`](https://github.com/fortemoh/MoH-Reloaded/releases/latest/download/mohreloaded-1.0.0-windows.zip) | [Windows](#windows) |
| Linux, 64-bit PC | [`mohreloaded-1.0.0-linux.tar.gz`](https://github.com/fortemoh/MoH-Reloaded/releases/latest/download/mohreloaded-1.0.0-linux.tar.gz) | [Linux](#linux) |
| Mac with Apple Silicon (M1 or later) | [`mohreloaded-1.0.0-mac.zip`](https://github.com/fortemoh/MoH-Reloaded/releases/latest/download/mohreloaded-1.0.0-mac.zip) | [Mac](#mac) |

`1.0.0` is the version: a newer download has a higher number. The `mohreloaded-server-…` downloads are only for running a server.

### First, find your game folder

Your **game folder** is the folder that has a folder named `main` in it. Inside `main` are the game's files `Pak0.pk3` to `Pak6.pk3`. If you have the expansions, `mainta` (Spearhead) and `maintt` (Breakthrough) are next to `main`. You don't need them to play Allied Assault.

- **With the game installed on Windows:** right-click the game's shortcut on the desktop, choose **Properties**, and look at **Start in**. That is your game folder. It is often `C:\GOG Games\Medal of Honor - Allied Assault War Chest` or `C:\Program Files (x86)\EA Games\MOHAA`.
- **With only the GOG installer** (on Linux or a Mac): unpack it with [innoextract](https://github.com/dscharrer/innoextract). Install it (`sudo apt install innoextract` on Ubuntu or Debian, `brew install innoextract` on a Mac with [Homebrew](https://brew.sh)), then run it on the installer in a terminal, with your installer's name: `innoextract setup_medal_of_honor_2.0.0.21.exe`. It makes a folder named `app`: that is your game folder.
- **From the CDs:** install the game and its [official patches](https://github.com/fortemoh/MoH-Reloaded/blob/vulkan/docs/markdown/01-intro/01-installation.md#installing-official-patches-cd-only) first.
- **From another computer:** copy its whole game folder.

> [!IMPORTANT]
> If your game folder is inside `C:\Program Files` or `C:\Program Files (x86)` on Windows, copy the whole folder somewhere else first, for example to `C:\Games\MOHAA`, and use that copy. Windows doesn't let the game save anything inside Program Files.

### Windows

You need a graphics driver with Vulkan (any current AMD, NVIDIA or Intel driver has it).

1. Download `mohreloaded-1.0.0-windows.zip` from [Releases](https://github.com/fortemoh/MoH-Reloaded/releases/latest).
2. Right-click the zip, choose **Extract All**, then click **Extract**.
3. Open the extracted folders until you see `mohlauncher.exe` and `mohreloaded.exe`. They are in a folder named `mohreloaded-1.0.0-windows`.
4. Select everything there (**Ctrl+A**) and copy it (**Ctrl+C**).
5. Open your game folder and paste (**Ctrl+V**). The files go next to `main`, not inside it. The download's own small `main` folder (sounds for headphones and hit markers) merges with yours. If Windows asks about files that are already there, replace them.
6. Install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe). Most PCs with games already have it; installing it again does no harm.
7. Double-click `mohlauncher.exe` in your game folder. This is MoHAA Launcher. If Windows says **Windows protected your PC**, click **More info**, then **Run anyway**.
8. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
9. Click **Single player** to start at the game's main menu, or type a server's address and click **Connect**.

Next time, start `mohlauncher.exe` again. For a desktop shortcut, right-click it, then **Send to** → **Desktop (create shortcut)** (on Windows 11, click **Show more options** first).

### Linux

You need Ubuntu 22.04, Debian 12, Fedora 36 or newer, and a Vulkan driver (Mesa's, or NVIDIA's).

1. Download `mohreloaded-1.0.0-linux.tar.gz` from [Releases](https://github.com/fortemoh/MoH-Reloaded/releases/latest).
2. Extract it: right-click it in your file manager and extract it there, or type `tar xf mohreloaded-1.0.0-linux.tar.gz` in a terminal. You get a folder named `mohreloaded-1.0.0-linux`.
3. Copy everything inside `mohreloaded-1.0.0-linux` into your game folder, next to `main`. The download's own small `main` folder (sounds for headphones and hit markers) merges with yours: if asked, merge the folders and replace the files. In a terminal: `cp -r mohreloaded-1.0.0-linux/. /path/to/your/game/folder/`
4. Start `mohlauncher` in your game folder: double-click it, or open a terminal in the game folder and type `./mohlauncher`. This is MoHAA Launcher.
5. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
6. Click **Single player** to start at the game's main menu, or type a server's address and click **Connect**.

### Mac

You need macOS 26 or later.

1. Download `mohreloaded-1.0.0-mac.zip` from [Releases](https://github.com/fortemoh/MoH-Reloaded/releases/latest).
2. Double-click the zip. You get a folder named `mohreloaded-1.0.0-mac`.
3. **Unblock it, once.** The apps aren't notarized by Apple, so macOS blocks them until you do this. Open **Terminal** (in Applications → Utilities). Type `xattr -dr com.apple.quarantine ` with a space at the end, drag the `mohreloaded-1.0.0-mac` folder onto the Terminal window (that types its path), and press Return. Nothing is shown when it works. The line looks like this:
   ```bash
   xattr -dr com.apple.quarantine ~/Downloads/mohreloaded-1.0.0-mac
   ```
4. Copy `mohreloaded.app` and `mohlauncher.app` from that folder into your game folder, next to `main`.
5. Double-click `mohlauncher.app` in your game folder. This is MoHAA Launcher. If macOS asks whether it may access files, click **Allow**.
6. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
7. Click **Single Player** to start at the game's main menu, or type a server's address and click **Connect**.

**Rather not use Terminal?** Skip step 3. After step 4, double-click `mohlauncher.app`: macOS refuses to open it. Open **System Settings** → **Privacy & Security**, scroll down, and click **Open Anyway**. MoHAA Launcher then unblocks both apps itself and restarts. This works for `mohlauncher.app` only: after **Open Anyway** on `mohreloaded.app`, the game can't find your game files.

### It doesn't work

| What you see | What to do |
|---|---|
| MoHAA Launcher says **No game found: choose your MOHAA folder.** | The launcher isn't in your game folder, or you started it from inside the zip. Copy the download's files into the folder that has `main` in it, next to `main`, and start the launcher from there. |
| **No mohreloaded.exe beside the launcher or in …** (`mohreloaded` on Linux, `mohreloaded.app` on a Mac) | Only the launcher was copied. Copy the game too: all the download's files on Windows and Linux, both apps on a Mac. |
| **Can't write to the game folder** | The game folder is protected: on Windows it is inside Program Files, on Linux it belongs to the system (such as `/usr/games`). Copy the whole game folder somewhere of your own (`C:\Games\MOHAA`, your home folder) and install into that copy. |
| **SH** or **BT** can't be picked | Your game folder has no `mainta` (Spearhead) or `maintt` (Breakthrough). |
| Windows says `VCRUNTIME140.dll` or `MSVCP140.dll` was not found | Install the Microsoft Visual C++ Redistributable ([Windows](#windows) step 6). |
| The game stops with a message that starts with **Vulkan:** | Your graphics driver has no Vulkan. On Windows, install the newest driver from AMD, NVIDIA or Intel. On Linux, install Mesa's Vulkan driver (`mesa-vulkan-drivers` on Ubuntu, Debian and Fedora) or NVIDIA's driver. |
| macOS won't open `mohlauncher.app` or `mohreloaded.app` | [Mac](#mac) step 3 was skipped. Do it now, but drag your game folder onto Terminal instead of the download's folder. |
| The game says **The download is still quarantined** | Click **Copy Line and Quit**, open Terminal, paste the line (**Cmd+V**), press Return, and start again. |
| MoHAA Launcher never offers updates | Your download is from before the rename (files named `openmohaa-…`, or `…-linux-amd64`, `…-windows-x64` and `…-macos-arm64`). Download the new one by hand once and copy it over the old one (on a Mac, do step 3 on it first). You can delete the old `openmohaa` program (`openmohaa.app` on a Mac). Your settings stay. |

### Good to know

- **Updates:** each time MoHAA Launcher starts, it checks for a newer build and offers it: click **Update**. Your settings stay. On a Mac, macOS may ask for access to the game folder again after an update: click **Allow**.
- **Without the launcher:** `mohreloaded` (`mohreloaded.exe`, `mohreloaded.app`) starts Allied Assault; `+set com_target_game 1` starts Spearhead and `+set com_target_game 2` Breakthrough (the [Settings guide](#settings-guide) shows how to add them).
- Each download has an `INSTALL.txt` with its steps, and each branch's README says more about MoHAA Launcher and where the game saves things: [`metal`](https://github.com/fortemoh/MoH-Reloaded/blob/metal/README.md#install), [`vulkan`](https://github.com/fortemoh/MoH-Reloaded/blob/vulkan/README.md#install).

## What's new

- **Native graphics, no OpenGL:** Metal on the Mac, Vulkan on Linux and Windows, with low input latency and exact frame caps (`com_maxfps 240` is 240, not 250).
- **Movement apart from the frame rate** (`cl_movefps`), and shots and jumps reach the server sooner (`cl_movesubgrid`).
- **Their own sound mixers, no OpenAL,** with 3D sound for headphones.
- **New menus and HUD**, a CS2-style crosshair, MoHAA Launcher, remote prediction and first-person spectating.
- **The same game online:** it plays on stock MOHAA and OpenMoHAA servers, with backpedal and strafe at the original game's speeds.

## Settings guide

Type a setting in the console (the `~` key, under Esc): `seta name value` changes it and saves it, `set name value` only until you quit. At launch, add `+set name value` (on a Mac: `open mohreloaded.app --args +set name value`). Display settings apply after `vid_restart`, sound settings after `snd_restart`. Many are in Options too. A config saved by an older build keeps its old values (`com_maxfps 85`, `cl_maxpackets 30`, the crosshair's `4 3 1`): set the new ones yourself.

**Lowest input latency** (on a 240 Hz display): `com_maxfps 480` and `r_noborder 1` on `metal`, `com_maxfps 250` on `vulkan`. Everything else for it is the default.

New settings, and upstream's with a new default (upstream's in brackets). Both ports have them unless the row says otherwise.

**Movement and mouse**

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
| `in_mouseRaw` | `1` | Raw mouse input, no macOS acceleration. `metal` only. |
| `m_filter` | `0` (`1` on macOS) | `1` averages each frame's mouse movement with the last frame's. `metal` only. |

**Display**

| Setting | Default | What it does |
|---|---|---|
| `r_fullscreen`, `r_noborder` | `1`, `0` | On `metal`, `1` `1` is the fullscreen Space (the cleanest) and `1` `0` exclusive fullscreen; on `vulkan`, `0` `1` is a borderless window. `0` `0`: a window (more latency). |
| `r_borderlessWindow` | `0` | With `r_fullscreen 1` and `r_noborder 1`: a borderless window instead of a fullscreen Space. `metal` only. |
| `r_fullscreenStretch` | `0` | Exclusive fullscreen at another size than the screen's: `0` fits it, `1` stretches it, `2` shows it 1:1. `metal` only. |
| `r_blackOutDisplays` | `1` | Other displays go black while the game is fullscreen, so they can't hold back its frames. `metal` only. |
| `r_fastSync` | `0` | `1`: no tearing, without tying the frame rate to the display's (it costs some latency). `vulkan` only. |
| `r_vkSubmitThread` | `0` | `1`: a thread of its own presents the frames, for drivers that stall there. `vulkan` only. |
| `r_maxDlights` | `4` | Dynamic lights kept at once, 0 to 64. `vulkan` only. |
| `r_uselod` | `0` (`1`) | Soldiers and weapons at full detail at any distance. Not saved in configs: set it at launch or in `autoexec.cfg`. |
| `r_depthClamp` | `2` | Walls you lean into stay whole instead of opening up. `1`: the map's own surfaces only; `0`: stock. It stays `2` online. |
| `r_fatpvs`, `sv_fatpvs` | `32`, `32` | No walls (and, on a server this build hosts, no players) missing at the few spots where the map's visibility data falls short. |

**Picture** (Options: Video, Enhanced Rendering)

| Setting | Default | What it does |
|---|---|---|
| `r_temporal` | `0` | Enhanced Rendering: the four effects below need it. On `vulkan` it applies after `vid_restart`. |
| `r_taa`, `r_ao`, `r_motionBlur`, `r_dof` | `0` | Anti-aliasing, ambient occlusion (soft shadows where surfaces meet), motion blur and depth of field (focused on what you aim at). |
| `r_aoQuality`, `r_motionBlurQuality`, `r_dofQuality` | `2`, `1`, `1` | Their quality: `0` to `3` for ambient occlusion, `0` to `2` for the other two. |
| `r_hdrOutput` | `0` | `1`: HDR output on a display in HDR mode; `2`: the HDR look on any display. `vulkan` only. |
| `r_saturation` | `1.1` | The 3D view's saturation with Enhanced Rendering. `vulkan` only. |
| `r_vibrance` | `1` | The whole picture's colour, `0` (grey) to `2`. |
| `r_contrast` | `1` | The whole picture's contrast, `0.5` to `2`. |

**HUD and crosshair**

| Setting | Default | What it does |
|---|---|---|
| `cg_hudstyle` | `1` | The HUD's layout: `1` CS:GO's, `2` CS2's, `3` Classic. |
| `cg_hud_csgo_alivecount`, `cg_hud_alivecount` | `1`, `0` | In round-based modes, players alive beside the score instead of a card for each player, in the CS:GO and CS2 styles. |
| `cg_hud_radar_zoom`, `cg_hud_radar_centered` | `0.5`, `1` | The radar's zoom. `cg_hud_radar_centered 0`: the radar doesn't show past the map's edges (your dot leaves its middle). |
| `cg_crosshair_length`, `cg_crosshair_gap`, `cg_crosshair_thickness`, `cg_crosshair_color` | `8`, `4`, `2`, `FFFFFF` | The crosshair, by default CS2's, in pixels at 1080 lines. |
| `cg_crosshair_alpha`, `cg_crosshair_outline`, `cg_crosshair_dot`, `cg_crosshair_t` | `255`, `0`, `0`, `0` | CS2's other crosshair settings. `crosshair_import` sets them all from a CS2 crosshair code, `crosshair_export` gives yours. |
| `cg_scope_t` | `1` | The Kar98's scope as a T (no top arm). `0`: the Springfield's cross. |
| `cg_hitmarker`, `cg_hitmarker_sound` | `0`, `none` | A hitmarker, and a hit sound (`thump`, `classic` or `beep`), when the server reports a hit. |
| `cg_viewmodel_movedrop` | `1` | How far the gun dips while you run, `0` to `1`. |
| `cg_righthand` | `1` | `0`: the gun in your left hand. |
| `cl_scoreboardcursor` | `0` | `1`: a right click with the scoreboard open gives a cursor that sorts its columns. |
| `cg_spectatefirstperson` | `0` | Spectate through the followed player's eyes (**F** switches it). |

**Sound**

| Setting | Default | What it does |
|---|---|---|
| `s_speaker_type` | `0` | `1`: 3D sound for headphones (HRTF). |
| `s_ambientvolume` | `1` | `0` turns the soundtrack off entirely. |
| `s_cinematic` | `0` | `1` mutes the maps' background ambience and loudest set pieces, so steps and shots are clearer. |
| `cg_tauntsounds` | `1` | `0` mutes other players' taunts. |

**Online and the rest**

| Setting | Default | What it does |
|---|---|---|
| `cg_remotePrediction` | `1` | Other players drawn where your shot will find them (stock servers have no lag compensation). `cg_remotePredictionMaxLead`, `cg_remotePredictionPush` and `cg_remotePredictionSmooth` tune it. |
| `cl_discordPresence` | `0` | `1`: your Discord profile shows what you're playing. |
| `ui_console` | `1` (`0`) | The console key works. |
| `g_splean` | `0` | `1`: leaning in the Allied Assault campaign. `vulkan` only (`metal` always allows it). |
| `cl_latencyStats` | `0` | `1` prints input-to-screen times while you play. `metal` only. |

Every setting in full, with how it was measured: [`metal`](https://github.com/fortemoh/MoH-Reloaded/blob/metal/docs/settings.md), [`vulkan`](https://github.com/fortemoh/MoH-Reloaded/blob/vulkan/docs/settings.md).

## Code and contributing

```bash
git clone -b metal https://github.com/fortemoh/MoH-Reloaded.git moh-reloaded-metal
git clone -b vulkan https://github.com/fortemoh/MoH-Reloaded.git moh-reloaded-vulkan
```

A plain clone gives only `main`. Pull requests go to `metal` or `vulkan`; say which branch an issue is about.

## Credits and license

Thanks to the [OpenMoHAA](https://github.com/openmoh/openmohaa) team for the engine (built on [ioquake3](https://github.com/ioquake/ioq3) and the F.A.K.K SDK), to JayRewd for the Omaha sound mixer, renderer work and ideas, and to notuern for testing on NVIDIA and the movement's sub-grid. OpenMoHAA is GPL-2.0 ([`COPYING.txt`](COPYING.txt)), and so are these ports: independent projects, not affiliated with or endorsed by Electronic Arts.
