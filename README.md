# MoHAA Reloaded

<p align="center">
  <img src="https://github.com/fortemoh/moh-icons/raw/main/logo/lockup/mohaa-lockup-garamond-reloaded.svg" alt="Medal of Honor Reloaded, with the Allied Assault, Spearhead and Breakthrough icons" width="800">
</p>

**MoHAA Reloaded** brings [OpenMoHAA](https://github.com/openmoh/openmohaa) natively to modern hardware, with renderers of its own instead of OpenGL. It plays Medal of Honor: Allied Assault, Spearhead and Breakthrough with your retail game data, on existing MOHAA and OpenMoHAA servers.

There are two ports, each on its own branch. This branch, `main`, holds only this page and its icons.

| Branch | For | Renderer | Status |
|---|---|---|---|
| [**`metal`**](https://github.com/fortemoh/MoHAA-Reloaded/tree/metal) | macOS on Apple Silicon | Metal | [Released](https://github.com/fortemoh/MoHAA-Reloaded/releases) |
| [**`vulkan`**](https://github.com/fortemoh/MoHAA-Reloaded/tree/vulkan) | 64-bit Linux and Windows | Vulkan | [Released](https://github.com/fortemoh/MoHAA-Reloaded/releases) |

How to install is [below](#install). Each branch's README has its settings and limits: [`metal`](https://github.com/fortemoh/MoHAA-Reloaded/blob/metal/README.md), [`vulkan`](https://github.com/fortemoh/MoHAA-Reloaded/blob/vulkan/README.md).

> [!IMPORTANT]
> **This is a fork, not the upstream project.** Problems with these ports belong on [this repository's tracker](https://github.com/fortemoh/MoHAA-Reloaded/issues), with the branch you play (`metal` or `vulkan`), not upstream's tracker or Discord.

## Install

You need your own copy of the original game: the download doesn't include the game's files. Then it takes a few minutes. The download for your computer is on [Releases](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest):

| Your computer | Download | Steps |
|---|---|---|
| Windows 10 or 11, 64-bit | [`mohreloaded-1.0.0-windows.zip`](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest/download/mohreloaded-1.0.0-windows.zip) | [Windows](#windows) |
| Linux, 64-bit PC | [`mohreloaded-1.0.0-linux.tar.gz`](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest/download/mohreloaded-1.0.0-linux.tar.gz) | [Linux](#linux) |
| Mac with Apple Silicon (M1 or later) | [`mohreloaded-1.0.0-mac.zip`](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest/download/mohreloaded-1.0.0-mac.zip) | [Mac](#mac) |

`1.0.0` is the version: a newer download has a higher number. The `mohreloaded-server-…` downloads are only for running a server.

### First, find your game folder

Your **game folder** is the folder that has a folder named `main` in it. Inside `main` are the game's files `Pak0.pk3` to `Pak6.pk3`. If you have the expansions, `mainta` (Spearhead) and `maintt` (Breakthrough) are next to `main`. You don't need them to play Allied Assault.

- **With the game installed on Windows:** right-click the game's shortcut on the desktop, choose **Properties**, and look at **Start in**. That is your game folder. It is often `C:\GOG Games\Medal of Honor - Allied Assault War Chest` or `C:\Program Files (x86)\EA Games\MOHAA`.
- **With only the GOG installer** (on Linux or a Mac): unpack it with [innoextract](https://github.com/dscharrer/innoextract). Install it (`sudo apt install innoextract` on Ubuntu or Debian, `brew install innoextract` on a Mac with [Homebrew](https://brew.sh)), then run it on the installer in a terminal, with your installer's name: `innoextract setup_medal_of_honor_2.0.0.21.exe`. It makes a folder named `app`: that is your game folder.
- **From the CDs:** install the game and its [official patches](https://github.com/fortemoh/MoHAA-Reloaded/blob/vulkan/docs/markdown/01-intro/01-installation.md#installing-official-patches-cd-only) first.
- **From another computer:** copy its whole game folder.

> [!IMPORTANT]
> If your game folder is inside `C:\Program Files` or `C:\Program Files (x86)` on Windows, copy the whole folder somewhere else first, for example to `C:\Games\MOHAA`, and use that copy. Windows doesn't let the game save anything inside Program Files.

### Windows

You need a graphics driver with Vulkan (any current AMD, NVIDIA or Intel driver has it).

1. Download `mohreloaded-1.0.0-windows.zip` from [Releases](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest).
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

1. Download `mohreloaded-1.0.0-linux.tar.gz` from [Releases](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest).
2. Extract it: right-click it in your file manager and extract it there, or type `tar xf mohreloaded-1.0.0-linux.tar.gz` in a terminal. You get a folder named `mohreloaded-1.0.0-linux`.
3. Copy everything inside `mohreloaded-1.0.0-linux` into your game folder, next to `main`. The download's own small `main` folder (sounds for headphones and hit markers) merges with yours: if asked, merge the folders and replace the files. In a terminal: `cp -r mohreloaded-1.0.0-linux/. /path/to/your/game/folder/`
4. Start `mohlauncher` in your game folder: double-click it, or open a terminal in the game folder and type `./mohlauncher`. This is MoHAA Launcher.
5. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
6. Click **Single player** to start at the game's main menu, or type a server's address and click **Connect**.

### Mac

You need macOS 26 or later.

1. Download `mohreloaded-1.0.0-mac.zip` from [Releases](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest).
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
- Each download has an `INSTALL.txt` with its steps, and each branch's README says more about MoHAA Launcher and where the game saves things: [`metal`](https://github.com/fortemoh/MoHAA-Reloaded/blob/metal/README.md#install), [`vulkan`](https://github.com/fortemoh/MoHAA-Reloaded/blob/vulkan/README.md#install).

## What the two share

Both ports are built for low input latency and even frame times, measured at every step:

- **The same game online.** The network protocol, the server-side game code and the data formats are upstream's: both play on stock MOHAA and OpenMoHAA servers.
- **Movement apart from the frame rate.** The commands the server runs come from their own clock, 85 to 125 a second, and every one is the same length at any frame rate (`cl_movefps`); a shot or a jump gets a command of its own at the half step (`cl_movesubgrid`).
- **Exact frame caps.** `com_maxfps 240` runs at 240 frames a second, not 250.
- **Their own sound mixers, no OpenAL.** `metal` mixes on Core Audio, with Apple's HRTF for headphones; `vulkan` has the Omaha mixer (miniaudio, with HRTF for headphones).

Both also show what you're playing on your Discord profile while Discord is running (`cl_discordPresence 0` turns it off).

They differ in much else (the window and input layers, the defaults, the sound mixers): see each README.

## Settings guide

Both ports keep upstream's settings and add a few of their own. Type them in the console (the `~` key, under Esc): `seta name value` changes a setting and saves it in your config, `set name value` only until you quit. At launch, `+set name value` does the same: on macOS `open openmohaa.app --args +set name value`, on Linux `./openmohaa +set name value` (or after a launcher's name), on Windows at the end of a shortcut's target. Display settings take effect after `vid_restart`, sound settings after `snd_restart`.

Your config keeps what it holds: one saved by an earlier build (of these ports or upstream's) may still say `com_maxfps 85`, `cl_maxpackets 30` or `ui_console 0`. Set the new values yourself (on `vulkan`, `cl_cmdfps` of earlier builds is `cl_movefps` now). Configs live in the game folder's `main/configs/` on `metal` (or `~/Library/Application Support/openmohaa/` if the folder isn't writable), in `~/.config/openmohaa/` on Linux and `%APPDATA%\openmohaa\` on Windows.

### For the lowest input latency

`metal`, measured on an M4 Mac mini with a 240 Hz display:

```
seta cl_movefps 100
seta com_maxfps 480
seta r_fullscreen 1
seta r_noborder 1
seta in_mouseRaw 1
```

`vulkan`, as played on a 240 Hz display:

```
seta cl_movefps 100
seta com_maxfps 250
seta r_fullscreen 1
```

### Settings both ports have

| Setting | Default (upstream's) | What it does |
|---|---|---|
| `cl_movefps` | `100` (new) | **Movement apart from the frame rate.** The commands the server runs come from their own clock, 85 to 125 a second, each exactly 1000 / this many ms of movement (10 at 100, 8 at 125) at any frame rate; the view turns with every frame. `0` is stock: one command per rendered frame, and at most 1000 frames a second. |
| `cl_movesubgrid` | `1` (new) | With `cl_movefps` on, a fire click or a jump in the first half of a step gets a command of its own at the half step: shots and jumps reach the server sooner. `0` keeps every command on the grid. |
| `com_maxfps` | `125` (`85`) | The frame cap, exact (240 is 240, not 250); `0` is uncapped. With the movement clock on, movement doesn't depend on it. |
| `cl_maxpackets` | `125` (`30`) | Every command goes out in its own packet. |
| `r_fullscreen`, `r_noborder` | `1`, `0` | Fullscreen at `r_mode`'s size. On `metal`, `1` and `1` is the fullscreen Space (the cleanest mode); on `vulkan`, `r_fullscreen 0` with `r_noborder 1` is a borderless window. `0`, `0` is a window (more latency on both). |
| `r_uselod` | `0` (`1`) | `0`: soldiers and weapons at full detail at any distance. Not saved in configs: set it at launch or in `autoexec.cfg`. |
| `s_speaker_type` | `0` | `1` is **headphone 3D**: sounds behind, above or below you sound there (`metal`: Apple's HRTF, your personalized one when macOS has it; `vulkan`: the SADIE KU100 set, mixed at 48 kHz; set it at launch). `0` is stereo. |
| `s_ambientvolume` | `1` | `0` turns the soundtrack off entirely: no song is opened or played. |
| `cg_tauntsounds` | `1` (new) | `0` turns other players' taunts off: they aren't played at all (the chat text stays); your own still play. |
| `cg_crosshair_length`, `cg_crosshair_gap`, `cg_crosshair_thickness`, `cg_crosshair_color` | `4`, `3`, `1`, `FFFFFF` (new) | The crosshair, drawn as boxes in HUD pixels: by default the stock image's shape, in one draw. |
| `r_depthClamp` | `2` (new) | **No seeing through walls you lean into.** The game cut away whatever was nearer the eye than 4 units, so leaning into a wall or a window opened it up; now its surface stays whole. `1` only the map's own surfaces, `0` stock. A cheat setting: it stays `2` online. |
| `cl_nullbinds` | `0` (new) | `1`: opposing keys (forward and back, left and right, lean left and lean right) never cancel out: the newest press wins, and releasing it hands control back to the other. Some communities count this as an unfair advantage (like Snap Tap keyboards). |
| `cl_discordPresence` | `1` (new) | With the Discord app running, your profile shows "Playing Medal of Honor: Reloaded", what you're doing ("Team-Match on mohdm6", "In the menus") and for how long. `0` turns it off. |
| `ui_console` | `1` (`0`) | The console key works; the game still starts at the main menu. |
| `cl_playintro` | `0` (`1`) | `1` plays the intro videos at startup. |

### Only on `metal`

| Setting | Default | What it does |
|---|---|---|
| `in_mouseRaw` | `1` | Raw mouse deltas through GCMouse, no macOS acceleration; `0` uses AppKit's mouse events. |
| `r_borderlessWindow` | `0` | With `r_fullscreen 1` and `r_noborder 1`: a borderless window over the screen instead of a fullscreen Space. |
| `com_busyWait` | `0` | `1` spins the CPU through the frame wait: about 0.05 to 0.1 ms sooner, for a full core. |

### Only on `vulkan`

| Setting | Default | What it does |
|---|---|---|
| `r_vkSubmitThread` | `0` | `1`: a thread of its own submits and presents the frames, for drivers that stall there (5 swapchain images, 3 with vsync). |
| `r_maxDlights` | `4` | Dynamic lights a scene keeps, the nearest the view, 0 to 64. |
| `r_ext_multisample` | `0` | `2` to `16`: multisampling. |
| `r_temporal` | `0` | `1` is required for anti-aliasing (`r_taa`), ambient occlusion (`r_ao`), motion blur (`r_motionBlur`), depth of field (`r_dof`) and the HDR look (`r_hdrOutput`). It draws the 3D view with motion vectors, normals and the last frame's color, which those build on. Takes effect after `vid_restart`. With it and them off, the frames are the same as before. |
| `r_taa` | `0` | With `r_temporal 1`: temporal anti-aliasing. |
| `r_ao` | `0` | With `r_temporal 1`: ground truth ambient occlusion (GTAO), darkening corners and contact on solid surfaces only; smoke, flashes and glows keep their brightness. |
| `r_aoQuality` | `2` | With `r_ao 1`: how many directions and samples the occlusion takes at each pixel: `0` low, `1` medium, `2` high, `3` ultra. Lower is faster with a little more noise; at 2560x1440, `1` saves about 0.1 ms a frame over `2`, and `3` is much slower. Takes effect at once. |
| `r_motionBlur` | `0` | With `r_temporal 1`: motion blur along each pixel's motion, the same at any frame rate. `r_motionBlurQuality` `0` to `2`. The weapon in your hands and the HUD stay sharp. |
| `r_dof` | `0` | With `r_temporal 1`: depth of field, focused on what the crosshair is on: what is nearer or farther blurs like a camera lens, more through a scope. `r_dofAperture` (`0.5`) sets how much, `r_dofFocus` a fixed distance instead, `r_dofQuality` `0` to `2`. The weapon in your hands and the HUD stay sharp. |
| `r_hdrOutput` | `0` | `1`: **HDR output** (HDR10 or scRGB) when the display is in HDR mode; with `r_temporal 1` the 3D view's bright parts reach toward `r_hdrPeak` (`1000` nits). `2`: the same look on an SDR display. `r_hdrPaperWhite` and `r_hdrBlack` set white and black; takes effect after `vid_restart`. |
| `r_hdrOutputTest` | `0` | `1` opens the HDR calibration screens: a slider for the black level, then one for the peak. |
| `r_saturation` | `1.1` | The 3D view's saturation with `r_temporal 1`; `1` is unchanged. |
| `g_splean` | `0` | `1` allows leaning in the Allied Assault single-player campaign, 40 degrees as in multiplayer. Nothing else changes. (On `metal` the campaign always allows it, with no setting.) |

### Commands

| Command | What it does |
|---|---|
| `vid_restart`, `snd_restart` | Restart the renderer or the sound with the settings you changed. |
| `connect <address>`, `reconnect`, `disconnect` | Join a server, join the last one again, leave. |
| `record <name>`, `stoprecord`, `demo <name>` | Record a demo, stop, play one back (`main/demos/`). |
| `screenshot`, `screenshotJPEG` (`vulkan` also `screenshotPNG`) | Save a screenshot to `main/screenshots/`. |
| `bind <key> <command>`, `unbind <key>`, `bindlist` | Key bindings. |
| `altbind`, `ctrlbind`, `altbindlist`, `ctrlbindlist` | Bindings for Alt and Ctrl combinations. |
| `exec <file>`, `writeconfig <file>` | Run a config file, save your settings to one. |
| `cvarlist [text]`, `cmdlist` | List the settings (those that start with `text`) and commands. |

## Getting the code

```bash
git clone -b metal https://github.com/fortemoh/MoHAA-Reloaded.git mohaa-reloaded-metal
```

```bash
git clone -b vulkan https://github.com/fortemoh/MoHAA-Reloaded.git mohaa-reloaded-vulkan
```

A plain clone gives only `main`: this page.

## Contributing

Pull requests go to `metal` or `vulkan`, not to `main`. Say which branch an issue is about.

## Credits and license

- The [OpenMoHAA](https://github.com/openmoh/openmohaa) team, for the engine (built on [ioquake3](https://github.com/ioquake/ioq3) and the F.A.K.K SDK).
- JayRewd, for the Omaha sound mixer and renderer work merged into `vulkan`, and the ideas measured and re-implemented in both ports; notuern, for testing on NVIDIA and the sub-grid of `metal`'s movement.
- OpenMoHAA is GPL-2.0 ([`COPYING.txt`](COPYING.txt)), and so are these ports. They are independent projects, not affiliated with or endorsed by Electronic Arts.
