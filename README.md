<p align="center">
  <img src="docs/assets/logo/mohreloaded.svg" alt="Medal of Honor Reloaded" width="460">
</p>

# MoHAA Reloaded: native Vulkan

**MoHAA Reloaded** brings [OpenMoHAA](https://github.com/openmoh/openmohaa) natively to modern hardware. This is its `vulkan` branch: OpenMoHAA with a Vulkan renderer of its own, for 64-bit Linux and Windows. It plays Medal of Honor: Allied Assault, Spearhead and Breakthrough with your retail game data, on existing MOHAA and OpenMoHAA servers.

| Branch | Renderer | Status |
|---|---|---|
| `metal` | Metal, macOS on Apple Silicon | [Released](https://github.com/fortemoh/MoHAA-Reloaded/releases) |
| **`vulkan`** (this one) | Vulkan, Linux and Windows | [Released](https://github.com/fortemoh/MoHAA-Reloaded/releases/tag/v1.0.0) |

> [!IMPORTANT]
> **This is a fork, not the upstream project.** Problems with this port belong on [this repository's tracker](https://github.com/fortemoh/MoHAA-Reloaded/issues) (say which branch: `metal` or `vulkan`), not upstream's tracker or Discord.

- **Vulkan, drawn its own way.** `renderer_vulkan` starts from upstream's GL1 renderer with every OpenGL call replaced, then redesigned: the world and the static models are uploaded once per map and drawn from GPU memory, soldiers are skinned and lit in the vertex shader, dynamic lights are per pixel, and a map's pipelines are built while it loads, so nothing stalls the first time it is drawn. Vulkan is loaded at run time, and no OpenGL is left: upstream's GL1 and GL2 renderers are gone from the code, the build and the downloads.
- **Low input latency.** Frames are drawn straight into the swapchain image, with at most two frames in flight and nothing drawn from older input: from reading the input to the present takes 0.47 and 0.83 ms (medians) in two real matches at 1920x1080 uncapped, against 0.66 and 1.31 with upstream's GL1 renderer.
- **Movement apart from the frame rate.** The commands the server runs come from their own clock (`cl_movefps`, below), each exactly as long at any frame rate, and the view turns with every frame.
- **Smooth matches.** What used to load in the middle of a match (models announced late, a sound's first play, the soundtrack at a round restart) now happens while the map loads.
- **Fast.** In two real matches played back at 1920x1080 on an AMD Radeon 780M (an integrated GPU), the renderer's CPU time per frame is about half of upstream's GL1 renderer's (0.35 ms against 0.65, 0.68 against 1.26), frames take 35 to 40 % less time, and the 99th percentile is 1.2 ms against 1.9 and 1.4 against 2.4.
- **The Omaha sound mixer** (JayRewd's) instead of OpenAL: miniaudio for the device, gains per kind of sound, ducking, sounds behind walls muffled, and HRTF for headphones.
- **Same game online.** The network protocol, the server-side game code and the data formats are upstream's, except that backpedal and strafe move at the original game's speeds, and a server it hosts caps SMGs and rifles at the original's top speeds and readies guns to fire on the original's frames.

Needs a GPU with a Vulkan 1.1 driver (on Linux Mesa's RADV, ANV or NVK, or NVIDIA's driver; on Windows any current AMD, NVIDIA or Intel driver). The Linux build needs glibc 2.34 or later (Ubuntu 22.04, Debian 12, Fedora 35 or later), the Windows build the [Microsoft Visual C++ 2015–2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe), which most PCs with games already have; SDL 3 comes with both (the Linux build uses the SDL 3 next to it, so distributions without one, like Ubuntu 22.04 and 24.04, need nothing). On a Wayland desktop the game is a native Wayland client (`SDL_VIDEODRIVER=x11` runs it under Xwayland). Developed and measured on an AMD Radeon 780M with Mesa's RADV driver under KDE Plasma (Wayland); also played on an NVIDIA RTX 4070 Ti.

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

1. Download `mohreloaded-1.0.0-windows.zip` from [Releases](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest). (`1.0.0` is the version: a newer download has a higher number.)
2. Right-click the zip, choose **Extract All**, then click **Extract**.
3. Open the extracted folders until you see `mohlauncher.exe` and `mohreloaded.exe`. They are in a folder named `mohreloaded-1.0.0-windows`.
4. Select everything there (**Ctrl+A**) and copy it (**Ctrl+C**).
5. Open your game folder and paste (**Ctrl+V**). The files go next to `main`, not inside it. The download's own small `main` folder (sounds for headphones and hit markers) merges with yours. If Windows asks about files that are already there, replace them.
6. Install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe). Most PCs with games already have it; installing it again does no harm.
7. Double-click `mohlauncher.exe` in your game folder. This is [MoHAA Launcher](#mohaa-launcher). If Windows says **Windows protected your PC**, click **More info**, then **Run anyway**.
8. Pick the game: **AA** (Allied Assault), **SH** (Spearhead) or **BT** (Breakthrough).
9. Click **Single player** to start at the game's main menu, or type a server's address and click **Connect**.

### Linux

You need a 64-bit PC with Ubuntu 22.04, Debian 12, Fedora 36 or newer, and a Vulkan driver (Mesa's, or NVIDIA's).

1. Download `mohreloaded-1.0.0-linux.tar.gz` from [Releases](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest). (`1.0.0` is the version: a newer download has a higher number.)
2. Extract it: right-click it in your file manager and extract it there, or type `tar xf mohreloaded-1.0.0-linux.tar.gz` in a terminal. You get a folder named `mohreloaded-1.0.0-linux`.
3. Copy everything inside `mohreloaded-1.0.0-linux` into your game folder, next to `main`. The download's own small `main` folder (sounds for headphones and hit markers) merges with yours: if asked, merge the folders and replace the files. In a terminal: `cp -r mohreloaded-1.0.0-linux/. /path/to/your/game/folder/`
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
| MoHAA Launcher never offers updates | Your download is from before the rename (files named `openmohaa-…`, or `…-linux-amd64` and `…-windows-x64`). Download the new one by hand once and copy it over the old one. You can delete the old `openmohaa` program. Your settings stay. |

### Good to know

- **Next time,** start `mohlauncher` again. Each time it checks for a newer build and offers it: click **Update**. Your settings stay.
- **A desktop shortcut on Windows:** right-click `mohlauncher.exe`, then **Send to** → **Desktop (create shortcut)** (on Windows 11, click **Show more options** first).
- **Where things are saved:** started from MoHAA Launcher, the game keeps its settings, saves, screenshots, demos and logs in the game folder, and the launcher keeps your servers and their passwords there too (`mohlauncher.json`). Started otherwise, settings go to `~/.config/openmohaa/` and saves and screenshots to `~/.local/share/openmohaa/` on Linux, all of them to `%APPDATA%\openmohaa\` on Windows, as with upstream's OpenMoHAA.
- **Without the launcher:** `mohreloaded` (`mohreloaded.exe`) starts Allied Assault; add `+set com_target_game 1` for Spearhead or `+set com_target_game 2` for Breakthrough. On Linux you can also leave the game folder as it is and start the game from the extracted folder: `./mohreloaded +set fs_basepath /path/to/your/game/folder`.
- **A dedicated server** is its own download, `mohreloaded-server-1.0.0-linux.tar.gz` or `mohreloaded-server-1.0.0-windows.zip`: `mohreloaded-server` and `game.so` (`game.dll`), to copy into the game folder next to `main`. Its `INSTALL.txt` has the commands; the settings are in upstream's [server guide](docs/markdown/02-running/02-running-server.md).
- `INSTALL.txt` in the download has these steps too.

### MoHAA Launcher

`mohlauncher` (`mohlauncher.exe` on Windows) starts the game for Allied Assault, Spearhead or Breakthrough, at its main menu (**Single player**) or onto a server (**Connect**):

- **Servers:** the address, the server's password and the RCON password. **Bookmark** keeps a server in the list, with its passwords (joining one doesn't), four at most with Forte FFA built into Allied Assault's, so it never scrolls: remove one to make room.
- **Settings:** your name, **Discord presence** beside it (what you play on your Discord profile while Discord runs, `cl_discordPresence`, off unless you turn it on), and beside the server list the resolution and the display mode. Only what you change in the launcher goes to the game, so what you change in the game stays. The crosshair is set in the game (Options' HUD tab, or `crosshair_import` with a CS2 code).
- **Updates:** at each start it asks GitHub whether [the release](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest) has a newer build than the game beside it (by the commit in the game's version). If so, it offers to update: **Update** downloads it, checks its SHA-256, and puts the files that changed in place of the old ones, putting the old ones back if one can't be replaced; your settings, configs and saves aren't in the download, so they stay. It waits while the game is running, and starts again if the update replaced it. A build of your own (a commit GitHub doesn't have, or one with changes the release lacks) is never offered one.
- **Portable:** it writes only into the game folder. `mohlauncher.json` holds the servers and their passwords; the game is started with its home there (`fs_homepath`), so its configs, saves, screenshots, demos and logs go there too. A config an earlier start kept in `~/.config/openmohaa/` or `%APPDATA%\openmohaa\` is copied over once.
- It finds the game folder by its `main/Pak0.pk3`, beside it or in the current folder, and asks for it otherwise. It needs nothing installed (on Linux, fontconfig and X11 or Wayland, as any desktop has).

Its source is [`launcher/desktop`](launcher/desktop) (Rust and Slint: `cargo build --release` there); CI builds it with the game.

Builds of newer commits come from [CI on this branch](https://github.com/fortemoh/MoHAA-Reloaded/actions/workflows/branches-build.yml?query=branch%3Avulkan) (`out-linux-amd64`, `out-windows-x64`; needs a GitHub login, kept for a few days), or build it yourself (below).

## Settings that matter here

Low input-to-screen time with even frames, as played on a 240 Hz display (tearing allowed):

```
seta com_maxfps 250
seta r_fullscreen 1
```

Change settings in the console (`seta name value`) or at launch (`+set name value`). Latched settings take effect after `vid_restart` (sound settings after `snd_restart`). Both ports' settings side by side: [the settings guide](https://github.com/fortemoh/MoHAA-Reloaded#settings-guide).

**Added by this port:**

| Setting | Default | What it does |
|---|---|---|
| `cl_movefps` | `100` | **Movement apart from the frame rate.** The client makes the server's commands at this rate, 85 to 125 a second, each exactly 1000 / `cl_movefps` whole ms of movement (10 at 100, 8 at 125), at any `com_maxfps`; the view turns with every frame's mouse look. Buttons and keys go with the next command (5 ms after the frame on average at 100). `0` is stock, as on `metal`: one command per frame, each as long as its frame, and at most 1000 frames a second (a higher `com_maxfps` or `0` runs at 1000). |
| `cl_movesubgrid` | `1` | **Shots and jumps sooner**, with `cl_movefps` on, as on `metal` (notuern's idea). A fire click (primary or secondary) or a jump in the first half of a command's step gets a command of its own at the half step (5 ms after the one before at 100, 4 at 125), sent at once, and the commands after it stay where they were: that one step is split in two. At 250 frames a second and `cl_movefps 100` a shot reached a local server 2.6 ms after the click on average instead of 5.8 (at most 7.4 instead of 11.9), a jump 2.9 instead of 4.7. The cost: MOHAA's movement catches on small bumps more often in short steps, so a run whose two short steps land on a bump's lip stops there more often (10 to 14 points at that moment, at `dm/mohdm2`'s bumps); a shot or a jump at a random moment of a run stops it about as often as without (0 to 3 points more). Use and the movement keys stay on the grid. `0`: every command on the grid. |
| `m_dpi`, `m_turn` | `800`, `0` | **Turn distance** (cm/360; Options: Gameplay, MOUSE, *Mouse DPI* and *Turn Distance*, where the mouse's rows are now, beside Field of View): the centimetres of mouse travel for a full turn, worked out from `sensitivity`, `m_yaw`, `cg_fov` and the mouse's DPI (`m_dpi`, which its software shows). MOHAA turns a count `sensitivity` x `m_yaw` x fov_y / 75 degrees, fov_y the vertical field of view (2 atan(3/4 tan(`cg_fov` / 2))): a wider Field of View turns faster (80: 0.86 of `sensitivity` x `m_yaw`, 90: 0.98, 120: 1.40), unlike CS. `m_turn` set (the row, or the console) keeps the distance: the sensitivity follows when the Field of View or the DPI changes, and a sensitivity set moves `m_turn` with it. `0`: not kept, the game's way. Scoped, the turn is the server's zoom's, as before. |
| `m_csmode`, `m_cssens` | `0`, `1.25` | **CS Mode** (Options: Gameplay, MOUSE, *CS Mode* and *CS Sensitivity*): your Counter-Strike sensitivity (`m_cssens`, as in CS 1.6, CS:GO or CS2: a count turns it x 0.022 degrees at any field of view) at CS's Field of View, 90 (the horizontal one of a 4:3 screen in both games). On, `cg_fov` is held at 90 and `sensitivity` set to turn as CS does: at 90 MOHAA's is CS's x 1.01709 (CS 2 is 2.0342: 44.0 degrees a 1000 counts in both). Field of View, Sensitivity and Turn Distance are greyed while it is on; a sensitivity set from the console moves `m_cssens` with it. Off, the Field of View and the sensitivity from before come back (kept in `m_csmode_fov`, `m_csmode_sens`). Scoped, the game's own turn: CS's rule (zoom FOV / 90) would turn the Springfield's scope about 9% faster. |
| `cg_crosshair_length`, `cg_crosshair_gap`, `cg_crosshair_thickness`, `cg_crosshair_color` | `8`, `4`, `2`, `FFFFFF` | The crosshair, as on `metal`: drawn as boxes, by default CS2's default crosshair without its outline, white (arms two pixels thick and eight long, a gap of four from the center). Sizes in pixels at 1080 lines, scaled with the screen's height as CS2 does it, the color as `RRGGBB`; a change shows at once. Length `0`: no arms; gap `0`: the arms touch the center. Centered to the pixel at any size. Configs saved by earlier builds hold `4`, `3`, `1` (the stock image's shape): set the sizes for this one. The teammate crosshair of Spearhead and Breakthrough and `cg_crosshair`'s image are gone. |
| `cg_crosshair_alpha`, `cg_crosshair_outline`, `cg_crosshair_outline_color`, `cg_crosshair_outline_alpha`, `cg_crosshair_dot`, `cg_crosshair_t` | `255`, `0`, `000000`, `255`, `0`, `0` | CS2's other crosshair settings: opacity (0 to 255), the outline (`1` around every arm, `2` CS2's half outline: above and left only; a pixel at 1080 lines) with its color and opacity, the center dot (as wide as the arms are thick) and the T style (no top arm). **`crosshair_import`** takes a CS2 crosshair code (`CS` and 44 characters; with nothing after it, the clipboard's) and sets them all; **`crosshair_export`** prints the crosshair's code and copies it, the very code imported while nothing changed. MOHAA has no weapon spread for the client, so every CS2 style draws as a static cross (Dot Only as the dot). Old `CSGO-` codes are refused, as CS2 refuses them. |
| `cg_scope_t` | `1` | **Kar98 T-Style** (Options → HUD → SCOPE). The Kar98 omits the upper arm. Set to `0` for the Springfield cross. Both use a fixed one-pixel line, even while moving. The scope has a clear interior and a soft rim. Its diameter at half opacity is 82.2% of the shorter side of the 3D view. |
| `cg_hitmarker`, `cg_hitmarker_sound` | `0`, `none` | **The hitmarker**, Project: Omaha's (Options: HUD, *Hitmarker*; Audio, *Hit Sound*): when the server says you hit someone (its hit and kill notifications), a white X round the crosshair fades out in a quarter second (`cg_hitmarker`), and a sound plays in place of the stock one (`cg_hitmarker_sound`), each on its own, both off by default: `thump` (a deep double thump with a crack), Omaha's `classic` (a short tick) and `beep` (a short low tone), or `none` (the files of `main/sound/prom/hitmarkers/`; a name not there plays `thump`). The sound plays at the stock hit sounds' volume (`2`), held like every game sound at the mixer's ceiling (127/84), as in Omaha's mixer. The stock hit and kill sounds are silent in all three games (Spearhead has none), so stock MOHAA makes no hit sound; a server's mod may add one, played with both off. Sized as the crosshair, in pixels at 1080 lines, centred on it to the pixel. Nothing is sent, so it works on any server that sends the notifications: in a set of 19 public servers' demos, 15 sent them, most for kills only. |
| `cg_hud_radar_zoom`, `cg_hud_radar_centered` | `0.5`, `1` | **The radar's zoom**, as on `metal` (Options: HUD, *Radar Map Zoom* and *Radar Centers The Player*, CS2's): how much of the map the Competitive HUD's radar shows, `1` 19 m around you (before: always), `0.5` 38 m, `0.25` 77 m. `cg_hud_radar_centered 0` slides the view in from the map's edges, so it shows map rather than what lies past them, your dot off its middle. Zoomed out, a teammate known only from the server's radar (Spearhead and Breakthrough) stays on the rim. |
| `cg_hud_csgo_alivecount`, `cg_hud_alivecount` | `1`, `0` | **Players alive** (Options: HUD, *Players Alive*, the row of the HUD Style chosen), as CS:GO's and CS2's own setting: in round modes, one box either side of the score with how many of that team are alive, in place of a card for each player. Each style has its own: on by default in the CS:GO style (`cg_hud_csgo_alivecount`), off in CS2's (`cg_hud_alivecount`, a card each as before); Classic has neither. |
| `cg_remotePrediction`, `cg_remotePredictionMaxLead`, `cg_remotePredictionPush`, `cg_remotePredictionSmooth` | `1`, `0`, `1`, `15` | **Remote prediction**, Project: Omaha's, on by default (Options: Gameplay, *Remote Prediction*; `0` turns it off): other players are drawn where your shot will find them. Stock servers have no lag compensation: a shot is traced on the server frame after your command arrives, against where everyone is then. The client measures when its commands arrive from the snapshots that acknowledge them and draws each player that far ahead: the keys they hold are worked out from their velocity and run forward under the game's movement physics, sliding along walls and stepping up stairs. With a player strafing and juking at 50, 100 and 150 ms ping, a shot aimed at the middle of the drawn player landed within 12 units 94, 87 and 76 % of the time, against 63, 18 and 15 % without; right after a sudden change of direction the drawn player overshoots for a moment. Collision and your own movement keep the server's positions. Off in demos, single player, while spectating, and for players dead, on ladders, turrets or in water. With the lagometer up its graph shows the lead (a white line on the ping's scale) and the prediction's misses of enemies in view (12 units or more: violet). `cg_remotePredictionMaxLead`: the most ping made up for, in ms (`0`: all of it). `cg_remotePredictionPush`: a player whose commands reach the server late is run further ahead, by half their backlog, so they keep moving instead of freezing (`0`: the lead only; Options: Gameplay, *Smooth Lagging Players*, as in Project: Omaha, greyed while Remote Prediction is off). `cg_remotePredictionSmooth`: a new snapshot's correction fades out, a third of it left after that many ms (`0`: none). |
| `r_temporal`; `r_taa`; `r_ao`, `r_aoQuality`; `r_motionBlur`, `r_motionBlurQuality`; `r_dof`, `r_dofQuality` | `0`; `0`; `0`, `2`; `0`, `1`; `0`, `1` | **Enhanced Rendering**, Project: Omaha's (Options: Video, ENHANCED RENDERING): the renderer's temporal path (`r_temporal`, latched) and the effects it draws: temporal anti-aliasing, ambient occlusion (soft contact shadows where things meet; LOW to ULTRA), motion blur and depth of field (what the crosshair isn't on goes soft; LOW to HIGH). It is the master switch: in Options the effects' rows are off until it is on, and turning it off turns them off (from the console or a config an effect turned on turns it on too); it starts with the next `vid_restart` (APPLY), the effects switch live while it runs. Not with multisampling. On with no effect it costs nothing (the frames are those without it, to the bit); while an effect runs the 3D view's colors are 10 % richer (`r_saturation 1.1`). Frame time uncapped on a Radeon 780M (integrated) in a `dm/mohdm6` room, off / on with no effect / anti-aliasing / ambient occlusion HIGH / motion blur (still) / depth of field / the first three together: 1920x1080 0.38 / 0.40 / 2.08 / 2.48 / 1.41 / 2.36 / 3.93 ms; 2560x1440 0.61 / 0.63 / 3.64 / 4.33 / 2.39 / 3.86 / 6.89; 3840x2160 1.27 / 1.27 / 8.30 / 9.58 / 5.62 / 9.21 / 16.07. (Omaha's, and this build's first version: 1.02, 1.70 and 3.59 ms on with no effect.) |
| `r_hdrOutput` | `0` | **HDR** (Options: Video, ENHANCED RENDERING): `1` HDR output where the display is in HDR, `2` the HDR look on any display (it needs Enhanced Rendering, which HDR doesn't turn on); latched (APPLY). *Calibrate HDR* opens the black level and peak screens (`r_hdrOutputTest 1`) while one of them runs. |
| `r_vibrance` | `1` | **Colour**: the colour saturation of the whole picture (the 3D view, the HUD and the menus), as a graphics driver's Digital Vibrance or Saturation does it: above `1` stronger colours, below paler, `0` grey, up to `2`; live, without Enhanced Rendering (Options: Video, *Colour*). In the same pass as `r_contrast`: while either isn't `1` each frame goes through it (0.38 to 0.56 ms a frame on a Radeon 780M at 1920x1080 for one or both; at `1` nothing); screenshots are taken before it, without it. Omaha has no such setting (its `r_saturation` is the 3D view's, with Enhanced Rendering, as here). |
| `r_contrast` | `1` | **Contrast** of the whole picture (the 3D view, the HUD and the menus) around mid grey, `0.5` to `2`, live; Project: Omaha's (Options: Video, *Contrast*). While it isn't `1` each frame goes through one more full-screen pass (0.38 to 0.56 ms a frame on a Radeon 780M at 1920x1080; at `1` nothing); screenshots are taken before it, without it. |
| `cl_scoreboardcursor` | `0` | **The scoreboard's cursor** (Options: Gameplay, *Scoreboard Cursor*), CS2's, off by default: with it on, a right click while TAB holds the scoreboard puts a cursor on it (the mouse moves it and clicks, the view stays, nothing fires; the keys still play) and a column's name sorts the board by it: the most first (the ping the least, bots last), again the other way, a third time the server's order; free-for-all's `#` keeps each player's rank and goes back to the server's order. Off with another right click or when the scoreboard closes; the order chosen stays while the game runs. Off: the right button is the game's, the board in the server's order. |
| `cg_tauntsounds` | `1` | `0` turns other players' taunts off: they aren't played at all (their chat line and radar icon stay). Your own still play. |
| `r_fastSync` | `0` | `1`: **no tearing**, without tying the frame rate to the display (the mailbox present mode, like NVIDIA's Fast Sync): each refresh shows the newest finished frame. It costs input-to-screen time: fullscreen on a 60 Hz display here 5.5 to 6.5 ms instead of 1.5 uncapped, 6.6 to 8.0 instead of 1.9 at 250 (a faster display waits less). Its author added it for Wayland with NVIDIA, where the tearing mode stalled 0.2 ms a frame. Nothing changes where the driver has no mailbox. Latched. |
| `r_maxDlights` | `4` | Dynamic lights a scene keeps, the nearest the view, 0 to 64 (latched). Real matches have 4 at most at once. |
| `r_fatpvs` | `32` | **No walls missing at some spots**: the world is drawn from the map's visibility data (PVS) of the cells within this many units of your eye, not only of the one it is in (`0`: that one alone). The map's data can leave out what a view right at a cell's edge sees: on obj_team4, leaning left by the alley door with it open, a crack by the frame showed the trees behind the alley's end wall, which wasn't drawn. Same frame times on a real match replayed. Players there aren't sent by other servers (their own visibility test); a server this build hosts sends them (`sv_fatpvs`). |
| `sv_fatpvs` | `32` | **No invisible players at those spots**, on a server this build hosts (dedicated, or started from the game): it sends you the players in the map's visibility data (PVS) of the cells within this many units of your eye, as `r_fatpvs` draws the world (`0`: the one your eye is in alone, as other servers do; `64` at most). On obj_team4, leaning left by the alley door with it open, an enemy at the alley's far end, 1000 units off and in plain sight through the crack, wasn't sent, so he wasn't drawn; now he is. The cost, on dm/mohdm6 with 24 bots: 4 more entities a snapshot (0.9 of them a player, behind a wall: nobody in sight was missing there), 36 bytes more (about 10 %), which a wallhack shows too. |
| `r_vkSubmitThread` | `0` | `1`: a thread of its own submits and presents the frames, so the main thread never waits in the driver's present or acquire (which stalled up to 1.8 ms here, 1.3 ms every 341 frames on NVIDIA). Uncapped, 3 to 21 % more frames a second; at 250 the same frames, input to present 0.01 to 0.02 ms longer. 5 swapchain images (3 with vsync); latched. |

**Upstream's, with new behavior or defaults:**

| Setting | Default | What it does here |
|---|---|---|
| `com_maxfps` | `125` (upstream `85`) | The render cap, exact now (144, 165 and 240 ran at 167, 167 and 250 before); above 1000 and `0` (uncapped) work too (1000 at `cl_movefps 0`). Movement doesn't depend on it (`cl_movefps`) unless `cl_movefps` is `0`. |
| `r_ext_multisample` | `0` | `2` to `16`: multisampling (latched). |
| `r_gamma` | `1` | Brightness. On Linux it now works: it brightens the textures, so a change shows after `vid_restart` (SDL 3 has no hardware gamma, and under Xwayland the old one did nothing). Windows keeps the hardware ramp. |
| `s_ambientvolume` | `1` | The soundtrack's volume (the console's; Options has *Cinematic* instead). `0` turns the soundtrack off entirely: no song is opened, decoded or played (the music that scripts trigger, `s_musicvolume`, plays on). Raised again, the song starts where it stopped. The sounds *Cinematic* mutes (`s_cinematic`) play at this volume too, and at `0` not at all. |
| `s_cinematic` | `0` | **Cinematic** (Options: Audio, *Cinematic*), what players typed the stock `cinematic` command for (gone with the video player): `1` mutes the soundtrack's background ambience (the stereo loop most maps play all round, what that command stopped: every song of a map's soundtrack not in `sound/music/`) and the maps' scripted set pieces and loudest background loops, none a player makes, so steps and shots are clearer: the planes flying over (V2 Rocket Facility's at each round's start, Breakthrough's Castello, Monte Cassino and Monte Battaglia), Kasserine's bridge blast, and the river and basement water on The Bridge and The Crossroads and the waves on Omaha (Allied Assault's servers; Spearhead's and Breakthrough's place none). Music (the win music of Spearhead's and Breakthrough's Tug of War maps too) and voices ("Good job team", the announcer) are never among them, nor gunfire, steps, hits or explosions a player causes. They play at the soundtrack's volume (`s_ambientvolume`). Muted (or at `s_ambientvolume 0`) they aren't started, nor read or decoded at a map's load (read as they first play when let back); the ambience playing stops when it's turned on, and starts again when it's turned off. Picked on the client by the file a server's alias plays, so it works on any server, 1.11, Spearhead and Breakthrough's too. |
| `s_speaker_type` | `0` | `1` is **headphones** (HRTF, mixed at 48 kHz): sounds behind, above or below you sound there. Set it at launch. |
| `cl_maxpackets` | `125` (upstream `30`) | Every command in its own packet, sent by the frame that makes it (with `cl_movefps` on the rate counts the commands' own time; counted in real time, half of them waited a frame at 144 frames a second). |
| `r_uselod` | `0` (upstream `1`) | `0`: soldiers and weapons at full detail at any distance. Not saved in configs: set it at launch or in `autoexec.cfg`. |
| `ui_console` | `1` (upstream `0`) | The console key works; the game still starts at the main menu. |
| `cl_playintro` | `0` (upstream `1`) | `1` plays the intro videos at startup. |
| `cl_ctrlbindings` | `0` | A setting of its own now: `1` turns on the Ctrl and Del key bindings (`ctrlbind`), `cl_altbindings 1` only the Alt and Ins ones (`altbind`). Upstream's `cl_altbindings 1` turned on both: if you use Ctrl bindings, set `cl_ctrlbindings 1` too. `ctrlbindlist` lists the Ctrl bindings (it listed the Alt ones). |

Configs saved by earlier builds keep the values they hold: a saved `com_maxfps 85`, `cl_maxpackets 30` or `ui_console 0` stays until you change it. `cl_cmdfps` of earlier builds is `cl_movefps` now, as on `metal`: set it again if you had changed it.

## Online

- The server side is upstream's: this client plays on stock MOHAA and OpenMoHAA servers.
- Backpedal and strafe move at the original game's speeds (upstream OpenMoHAA's are 25% and 18% faster), in this client's prediction and on a server it hosts. Your movement then matches stock MOHAA servers and servers with the same fix ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)); on an upstream OpenMoHAA server, the server corrects you slightly while you backpedal or strafe, until upstream changes too.
- A player's top speed is truncated as MOHAA 1.11 does it, on a server this build hosts: at the default `sv_dmspeedmult 1.1` an SMG runs at 262 (upstream OpenMoHAA: 264) and a rifle at 257 (258); other weapons are unchanged. It isn't a setting. On other servers your speed is theirs.
- Fire delays are rounded as MOHAA 1.11 does it, on a server this build hosts: a gun whose delay is a whole number of server frames is ready on the earlier frame as often as in stock (at `sv_fps 20` the Garand about 54% of shots, upstream OpenMoHAA 20%), and in Allied Assault a pistol whip right after a shot waits the 0.1 s delay, as in stock. It isn't a setting. On other servers the timing is theirs.
- A bullet reaches a player's head or arms where they sit outside the player's box, on a server this build hosts: MOHAA 1.11 looks for players by their box alone, so a shot straight along a compass direction (down most corridors) passes through a leaning head, or the arms of a player seen from the side. This one departs from the original on purpose ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-101); on other servers hits are theirs.
- A death plays one of several animations for where the last hit landed, by the chances the game's own files give them, on a server this build hosts: MOHAA 1.11 reads those chances wrongly, so every one passes and a death always plays the first animation listed, and five of its death animations never show. This one departs from the original on purpose ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-102); on other servers deaths are theirs.
- A respawn is allowed as soon as the death animation ends, on a server this build hosts: MOHAA 1.11 waits a second more. This one departs from the original on purpose ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-103); on other servers the wait is theirs.
- A server receives `cl_movefps` commands a second (100 by default), each exactly one step long, as from a stock client at that frame rate (at `cl_movefps 0`, one per frame). A shot or a jump in the first half of a step splits that step in two (`cl_movesubgrid`: 5 + 5 ms at 100, the steps of a stock client at 200 frames a second), one more command and packet for it.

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

Run it from `build/Release` with your game data: `./mohreloaded +set fs_basepath /path/to/mohaa`, or install it into the game folder (`-DCMAKE_INSTALL_PREFIX=/path/to/mohaa`, then `cmake --install build`; the installed game looks for `libSDL3.so.0` in its own folder first, so with an SDL 3 built as above copy it there: `cp -L sdl3/lib/libSDL3.so.0 /path/to/mohaa/`). `glslc` is only needed to change the shaders, the Vulkan validation layers only for `r_vkValidation`. CI builds Linux and Windows on every push (`.github/workflows/branches-build.yml`). The version is set in `cmake/identity.cmake` (1.0.0); a build says `1.0.0+<CI run>.<commit>`. Pushing a version tag (`v1.0.1`, once the code says 1.0.1) builds a release and makes a draft of it on GitHub (`.github/workflows/tags-publish-release.yml`), to be published by hand. This branch has no macOS build (the `metal` branch is the macOS port).

## Looks and limits

- **Looks like upstream's GL1 renderer**, except where a change bought speed: dynamic lights per pixel (a smoother falloff than GL1's lightmap texels), up to 64 of them and on doors and lifts too, and a few pixels where the drivers rasterize differently.
- **Measured on Linux**, on AMD (Mesa) and NVIDIA. Reports are welcome. On macOS, play the `metal` branch.

## More

- The full record of the port (the plan, every measurement, how each part works, the tests): [`code/renderervk/README.md`](code/renderervk/README.md).
- Upstream, its documentation and community: [openmoh/openmohaa](https://github.com/openmoh/openmohaa). Its guides in [`docs/markdown`](docs/markdown) apply here except for the renderer, the sound system and building.
- Thanks to the OpenMoHAA team for the engine (built on [ioquake3](https://github.com/ioquake/ioq3) and the F.A.K.K SDK), to JayRewd for the Omaha sound mixer and the renderer work merged here and the ideas re-implemented, and to notuern for testing on NVIDIA.
- OpenMoHAA is GPL-2.0 ([`COPYING.txt`](COPYING.txt)). It is an independent project, not affiliated with or endorsed by Electronic Arts.
