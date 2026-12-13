<p align="center">
  <img src="docs/assets/logo/mohreloaded.svg" alt="Medal of Honor Reloaded" width="460">
</p>

# MoHAA Reloaded: native Metal for Apple Silicon

**MoHAA Reloaded** brings [OpenMoHAA](https://github.com/openmoh/openmohaa) natively to modern hardware. This is its `metal` branch: a native macOS port for Apple Silicon Macs. It plays Medal of Honor: Allied Assault, Spearhead and Breakthrough with your retail game data, on existing MOHAA and OpenMoHAA servers.

| Branch | Renderer | Status |
|---|---|---|
| **`metal`** (this one) | Metal, macOS on Apple Silicon | [Released](https://github.com/fortemoh/MoHAA-Reloaded/releases) |
| [`vulkan`](https://github.com/fortemoh/MoHAA-Reloaded/tree/vulkan) | Vulkan, Linux and Windows | [Released](https://github.com/fortemoh/MoHAA-Reloaded/releases) |

> [!IMPORTANT]
> **This is a fork, not the upstream project.** Problems with this port belong on [this repository's tracker](https://github.com/fortemoh/MoHAA-Reloaded/issues) (say which branch: `metal` or `vulkan`), not upstream's tracker or Discord.

- **Metal only.** Hand-written Metal shaders, no OpenGL, no translation layers (no MoltenVK, ANGLE or similar).
- **Native macOS.** The window, keyboard and mouse are AppKit and GCMouse (raw mouse input), and the sound is the port's own mixer on Core Audio, playing MOHAA's sound as the PC original did. No SDL, no OpenAL.
- **Low input latency.** About 2 ms from reading the mouse to the screen, and smooth movement at any frame rate (`cl_movefps`, below).
- **Fast.** On the benchmark demo the CPU's work per frame is 0.205 ms against GL1's 0.89–0.95 (4.5× less), the 99th percentile 0.48 ms against ~2.3.
- **Same game online.** The network protocol, the server-side game code and the data formats are upstream's, except that backpedal and strafe move at the original game's speeds, and a server it hosts caps SMGs and rifles at the original's top speeds and readies guns to fire on the original's frames.
- **Leaning in the campaign.** Allied Assault's single-player campaign lets you lean, as multiplayer does (the original game didn't).
- **New menus and HUD.** A new main menu, Options with every setting and the keys, one weapon menu that also picks your side and soldier, an Esc menu over the game (blurred and dimmed), the scoreboard, a load screen with the map's photo (a mission's orders letter in a campaign; no CONTINUE to click, a level starts as soon as it's loaded), a brass cursor sized to the screen, and the HUD in CS:GO's or CS2's layout (`cg_hudstyle`, below). The stock menus, the stock HUD and the intro videos are gone.

Needs an Apple Silicon Mac (M1 or later) with macOS 26 or later. Developed and measured on an M4 Mac mini with a 240 Hz display.

## Install

You need your own copy of the original game: the download doesn't include the game's files. Then it takes a few minutes.

### First, find your game folder

Your **game folder** is the folder that has a folder named `main` in it. Inside `main` are the game's files `Pak0.pk3` to `Pak6.pk3`. If you have the expansions, `mainta` (Spearhead) and `maintt` (Breakthrough) are next to `main`. You don't need them to play Allied Assault.

- **From another computer:** copy its whole game folder to your Mac.
- **With the GOG installer:** unpack it with [innoextract](https://github.com/dscharrer/innoextract). Install it with [Homebrew](https://brew.sh) (`brew install innoextract`), then run it on the installer in Terminal, with your installer's name: `innoextract setup_medal_of_honor_2.0.0.21.exe`. It makes a folder named `app`: that is your game folder.
- **From the CDs:** the game must have its [official patches](docs/markdown/01-intro/01-installation.md#installing-official-patches-cd-only).

### Steps

1. Download `mohreloaded-1.0.0-mac.zip` from [Releases](https://github.com/fortemoh/MoHAA-Reloaded/releases/latest). (`1.0.0` is the version: a newer download has a higher number.)
2. Double-click the zip. You get a folder named `mohreloaded-1.0.0-mac`.
3. **Unblock it, once.** The apps aren't notarized by Apple, so macOS blocks them until you do this. Open **Terminal** (in Applications → Utilities). Type `xattr -dr com.apple.quarantine ` with a space at the end, drag the `mohreloaded-1.0.0-mac` folder onto the Terminal window (that types its path), and press Return. Nothing is shown when it works. The line looks like this:
   ```bash
   xattr -dr com.apple.quarantine ~/Downloads/mohreloaded-1.0.0-mac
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

`mohlauncher.app` starts the game for Allied Assault, Spearhead or Breakthrough, at its main menu (**Single Player**) or onto a server (**Connect**):

- **Servers:** the address, the server's password and the RCON password. **Bookmark** keeps a server in the list, with its passwords (joining one doesn't), four at most with Forte FFA built into Allied Assault's, so it never scrolls: remove one to make room.
- **Settings:** your name, **Discord presence** beside it (what you play on your Discord profile while Discord runs, `cl_discordPresence`), and beside the server list the resolution and the display mode (the fullscreen Space, exclusive or borderless fullscreen, a window), and a small menu beside the resolution for how exclusive fullscreen shows a size other than the screen's (`r_fullscreenStretch`): **Fit** keeps its shape, as large as it fits, **Stretch** fills the screen (1440 × 1080 on a 16:9 screen, say, without black bars), and **1:1** shows it pixel for pixel, centered between black bars (800 × 600 on a 1080p screen stays 800 × 600). Only what you change in the launcher goes to the game, so what you change in the game stays. The crosshair is set in the game (Options' HUD tab, or `crosshair_import` with a CS2 code).
- **Portable:** it writes only into the game folder. `mohlauncher.json` holds the servers and their passwords; the game is started with its home there (`fs_homepath`), so its configs, saves, screenshots, demos, logs and state files go there too. A config kept in Application Support is copied over once.
- It finds the game folder by its `main/Pak0.pk3`, beside it, and asks for it otherwise.

Its source is [`launcher/macos`](launcher/macos) (SwiftUI: `launcher/macos/bundle.sh` makes the app, `swift test` there checks its logic); `port/release.sh` puts it into the zip.

## Settings that matter here

The shortest input-to-screen time on the test Mac (240 Hz):

```
seta cl_movefps 100
seta com_maxfps 480
seta r_fullscreen 1
seta r_noborder 1
seta r_swapInterval 0
seta in_mouseRaw 1
seta m_filter 0
```

Change settings in the console (`seta name value`) or at launch (`--args +set name value`). Display settings take effect after `vid_restart`.

**Added by this port:**

| Setting | Default | What it does |
|---|---|---|
| `cl_movefps` | `100` | **Movement apart from the frame rate.** The commands the server runs come from their own clock, 85–125 a second, and the game renders at whatever `com_maxfps` sets. Every command is exactly 1000 / `cl_movefps` ms of movement (10 ms at 100, 8 at 125; in whole milliseconds, rounded down: 8 at 120) at any frame rate. Your own movement and the world are drawn at each frame's moment, so the picture is smooth at any frame rate and a key shows on screen ~2 ms after the press (uncapped); shots are aimed where your crosshair was at the click. `0` is stock: one command per rendered frame. (The first 1.0.0 zip called it `cl_cmdRate`: change that line in your config.) |
| `cl_movesubgrid` | `1` | **Shots and jumps sooner.** With `cl_movefps` on, a fire click or a jump in the first half of a step gets a command of its own at the half step: at 125, a shot reaches the server in 1.7 ms on average instead of 3.6. `0` puts every command on the grid. |
| `in_mouseRaw` | `1` | `1`: raw mouse deltas through GCMouse, no macOS acceleration. `0`: AppKit's mouse events. |
| `m_dpi`, `m_turn` | `800`, `0` | **Turn distance** (cm/360; Options' Gameplay tab, MOUSE, *Mouse DPI* and *Turn Distance*; the mouse's rows moved there, beside Field of View): the centimetres of mouse travel for a full turn, from `sensitivity`, `m_yaw`, `cg_fov` and your mouse's DPI (`m_dpi`, which its software shows). MOHAA turns a count `sensitivity` x `m_yaw` x fov_y / 75 degrees, fov_y the vertical field of view: a wider Field of View turns faster, unlike CS. Set, `m_turn` is kept: the sensitivity follows when the Field of View or the DPI changes. `0`: not kept, the game's way. Scoped, the turn is the server's zoom's. |
| `m_csmode`, `m_cssens` | `0`, `1.25` | **CS Mode** (Options' Gameplay tab, MOUSE, *CS Mode* and *CS Sensitivity*): your Counter-Strike sensitivity (CS 1.6, CS:GO or CS2: a count turns it x 0.022 degrees at any field of view) at CS's Field of View, 90. On, `cg_fov` is held at 90 and `sensitivity` set so a turn takes the same mouse travel as in CS (x 1.01709: CS 2 is 2.0342); Field of View, Sensitivity and Turn Distance are greyed. Off, your Field of View and sensitivity from before come back. Scoped, the game's own turn. |
| `r_borderlessWindow` | `0` | With `r_fullscreen 1` and `r_noborder 1`: `1` is a borderless window over the screen instead of a fullscreen Space (no slide animation when you switch apps). |
| `r_fullscreenStretch` | `0` | Exclusive fullscreen at a size other than the screen's: `0` keeps its shape, as large as it fits, with black bars at the sides if the shape differs (4:3 on 16:9, say); `1` stretches it to fill the screen (everything wider); `2` doesn't scale it: 1:1 with the screen's own pixels, centered between black bars. Exclusive fullscreen counts a size in the screen's own pixels, on a Retina screen too (800 × 600 renders 800 × 600 pixels, and the display does the scaling), and `r_mode -2` is the whole screen. Takes effect at `vid_restart`. No cost while playing. |
| `r_blackOutDisplays` | `1` | **Smooth fullscreen next to a busy screen.** While the game is fullscreen and in front, your other displays show plain black, as macOS's own fullscreen does when the displays share their Spaces. Otherwise anything moving on another screen (a browser, a video, a chat) makes macOS hold back the game's frames: at 480 fps next to a busy 4K, a fifth of them never showed. The black goes away the moment you Cmd+Tab out or minimize. `0` keeps the other displays visible. Configs saved by 1.0.0 builds from 2026-10-29 hold `0`: set it to `1`. |
| `cg_hudstyle` | `1` | **The HUD.** `1` lays it out as CS:GO's: health and ammo in the bottom corners, the weapon list on the right. `2` as CS2's: health and ammo in one strip along the bottom middle, with your team's badge. `3` Classic: CS:GO's, with the chat along the top beside the radar as in the original game, and the timer and scores alone (no cards) in the top right corner; `cg_hud_classic_kills` (`0`; Options' HUD tab, *Classic Kills*) puts its kills in the chat as the original's red and green lines (`0`), or the kill feed beside (`1`) or under (`2`) the timer. All three have a radar (with `cg_hud_radar 0`, a small tracker in its place shows your teammates as dots, the nearer the middle the nearer they are, your nearest even out of sight), CS2's kill feed, a top bar with the timer and the scores, and drawn scopes and binoculars. A change shows at once; a config's `0` (the stock HUD, gone) becomes `1`. The radar's edge is 38 m away: `cg_hud_radar_zoom` (`0.5`, 0.25 to 1; Options' HUD tab, *Radar Map Zoom*, as CS2's) sets how much of the map it shows, `1` 19 m (before: always), `0.25` 77 m; `cg_hud_radar_centered` (`1`; *Radar Centers The Player*) `0` slides it in from the map's edges, so it shows map rather than what lies past them, your dot off its middle. Zoomed out it shows the same teammates as before, those the server sends you (on Spearhead and Breakthrough servers, one out of sight stays on its edge: the server gives only its way). `cg_hud_scale` (`1`, 0.25 to 2) sizes it, `cg_hud_accent` (`f6f67a`; any `RRGGBB`, or `R G B` from 0 to 1; Options' HUD tab has 39 to pick from) is its color, `cg_hud_font` (`oswald`; also `plex`, `barlow`, `rajdhani`, `saira`, `teko`, `titillium`, `exo`, `oxanium`, `roboto`; Options' HUD tab, *HUD Font*) the font of its small text (the chat, game messages, kill feed, weapon names, grenade counts, names over heads; the big numbers, the scoreboard and the menus stay Oswald), and `0` hides a part: `cg_hud_radar`, `cg_hud_killfeed`, `cg_hud_chat`, `cg_hud_health`, `cg_hud_ammo`, `cg_hud_grenades`, `cg_hud_score`, `cg_hud_timer` and others (all `1`). |
| `cg_hud_csgo_alivecount`, `cg_hud_alivecount` | `1`, `0` | Round-based and objective games: `1` shows how many of each team are still alive beside the score (CS:GO's and CS2's own setting), `0` a card per player. Each HUD style has its own (Options' HUD tab, *Players Alive*, shows the one of the style chosen): on by default in the CS:GO style (`cg_hud_csgo_alivecount`), off in CS2's (`cg_hud_alivecount`); neither in the Classic style. |
| `cg_crosshair_alpha`, `cg_crosshair_outline`, `cg_crosshair_outline_color`, `cg_crosshair_outline_alpha`, `cg_crosshair_dot`, `cg_crosshair_t` | `255`, `0`, `000000`, `255`, `0`, `0` | CS2's other crosshair settings (the sizes and color are `ui_crosshair`'s, below): opacity (0 to 255), the outline (`1` around every arm, `2` CS2's half outline: above and left only; a pixel at 1080 lines) with its color and opacity, the center dot (as wide as the arms are thick) and the T style (no top arm). **`crosshair_import`** takes a CS2 crosshair code (`CS` and 44 characters; with nothing after it, the clipboard's) and sets them all; **`crosshair_export`** prints the crosshair's code and copies it, the very code imported while nothing changed. MOHAA has no weapon spread for the client, so every CS2 style draws as a static cross (Dot Only as the dot). Old `CSGO-` codes are refused, as CS2 refuses them. |
| `cg_hitmarker`, `cg_hitmarker_sound` | `0`, `none` | **A hitmarker** (Project: Omaha's; Options' HUD tab, *Hitmarker*, and AUDIO tab, *Hit Sound*): when the server says you hit or killed someone, a white X round the crosshair fades out in a quarter second, sized and centered as the crosshair is (`cg_hitmarker`), and a sound plays (`cg_hitmarker_sound`), each on its own, both off by default: `thump` (a deep double thump with a crack), Omaha's `classic` (a short tick) or `beep` (a short low tone), or `none`. A config that saved a sound keeps it. The sound plays at the stock hit sounds' volume (`2`), held like every game sound at the voice ceiling (127/84). A config's `1`, `2` or `3` (the three sounds before) plays `thump`, and Options shows it as THUMP. The stock hit and kill sounds are silent in all three games' data, so the original game has no hit sound. Nothing is sent: it works on any server that sends the notices (15 of 19 public servers' demos had them, most for kills only). |
| `cg_viewmodel_movedrop` | `1` | **Weapon Dip** in Options: how far the gun dips and pulls back while you run, `1` the game's own, `0` not at all (as CS2), or anything between. The gun sits where the game puts it and keeps a field of view of 80 whatever `cg_fov` is (65 to 120), so a wider view doesn't shrink it; zoomed in, it follows the view. |
| `cg_righthand` | `1` | `0` holds the gun in your left hand, its flash and casings too. |
| `useprimary` | (a command) | **Your main weapon in one key** (JayRewd's): bound to a key (`bind 1 useprimary`), it takes out the rifle, SMG, MG or heavy weapon you carry, whatever you hold (with several, as in single player, the one it took last). `useweaponclass primary` does the same. |
| `cl_scoreboardcursor` | `0` | **The scoreboard's cursor** (Options' Gameplay tab, *Scoreboard Cursor*; CS2's), off by default. On: a right click while TAB holds the scoreboard puts a cursor on it (the view stays, nothing fires, the keys still move you), and a column's name sorts the board by it, again the other way, a third time the server's order. Off: the right button is the game's, as before. |
| `cg_tauntsounds` | `1` | `0` mutes other players' taunts (the chat text stays, your own still play). |
| `r_depthClamp` | `2` | **No seeing through walls you lean into.** The game cuts away whatever is nearer the eye than 4 units, so leaning into a wall or a window opened it up; now its surface stays whole. `1` the map's own surfaces only, `2` also doors, props and models, `0` stock. Effects and smoke are still cut. A cheat setting, as on the `vulkan` branch: it stays `2` online. |
| `r_fatpvs` | `32` | **No walls missing at some spots**: the world is drawn from the map's visibility data (PVS) of the cells within this many units of your eye, not only of the one it is in (`0`: that one alone). The map's data can leave out what a view right at a cell's edge sees: on obj_team4, leaning left by the alley door with it open, a crack by the frame showed the trees behind the alley's end wall, which wasn't drawn. Players there aren't sent by other servers (their own visibility test); a server this build hosts sends them (`sv_fatpvs`). |
| `sv_fatpvs` | `32` | **No invisible players at those spots**, on a server this build hosts (dedicated, or started from the game): it sends you the players in the map's visibility data (PVS) of the cells within this many units of your eye, as `r_fatpvs` draws the world (`0`: the one your eye is in alone, as other servers do; `64` at most). On obj_team4, leaning left by the alley door with it open, an enemy at the alley's far end, 1000 units off and in plain sight through the crack, wasn't sent, so he wasn't drawn; now he is. The cost, on dm/mohdm6 with 24 bots: 4 more entities a snapshot (0.9 of them a player, behind a wall: nobody in sight was missing there), 36 bytes more (about 10 %), which a wallhack shows too. |
| `r_contrast` | `1` | **Contrast** of the whole picture (the 3D view, the HUD and the menus) around mid grey, `0.5` to `2` (Options' Video tab, PICTURE, *Contrast*; Project: Omaha's, as on the `vulkan` branch). Applied in the final pass every frame already has, after `r_gamma`, so it adds no pass of its own. Live, no restart. Screenshots are taken before it, without it. |
| `r_vibrance` | `1` | **Colour**: the colour saturation of the whole picture (the 3D view, the HUD and the menus), as a graphics driver's Digital Vibrance or Saturation does it: above `1` stronger colours, below paler, `0` grey, up to `2` (Options' Video tab, PICTURE, *Colour*; as on the `vulkan` branch). In the same final pass as `r_contrast`, after it; works without Enhanced Rendering. Live, no restart. Screenshots are taken before it, without it. |
| `r_temporal`, `r_taa` | `0`, `0` | **Anti-aliasing** (Options' Video tab, ENHANCED RENDERING, *Enhanced Rendering* and *Anti-Aliasing (TAA)*; JayRewd's Vulkan renderer's idea, written again for Metal): both on, every frame's 3D view is drawn a fraction of a pixel off from the last one's and blended with the frames before it, so edges and thin bars stop stair-stepping and shimmering. The picture is a little softer (`r_taaSharpen`, `0.8`, sharpens it back; `r_taaFeedback`, `0.75`, is how much of the earlier frames it keeps). Off (the default) none of it exists: no memory, no extra work, the frame as before. On, it costs the GPU about half a millisecond a frame at 1920x1080 on an M4 (which is also how much later the frame is done) and adds no frame of delay; the HUD is never blurred. No restart needed. |
| `r_ao`, `r_aoQuality` | `0`, `2` | **Ambient occlusion** (Options' Video tab, ENHANCED RENDERING, *Ambient Occlusion*: OFF, LOW, MEDIUM, HIGH, ULTRA; with *Enhanced Rendering* on; JayRewd's Vulkan renderer's idea, written again for Metal): soft contact shadows where surfaces meet, in corners, under desks and crates, along the foot of a wall. Smoke, fire and other see-through effects in front aren't darkened. `r_aoRadius` (`48`), `r_aoStrength` (`1.5`), `r_aoFalloff`, `r_aoThickness`, `r_aoTemporal` and `r_aoMultiBounce` tune it. Off (the default) none of it exists: no memory, no extra work, the frame as before. On, it costs the GPU about 0.9 ms a frame at 1920x1080 on an M4 at HIGH (0.6 at LOW), which is also how much later the frame is done; it adds no frame of delay. Works with or without the anti-aliasing. No restart needed. |
| `r_motionBlur`, `r_motionBlurQuality` | `0`, `1` | **Motion blur** (Options' Video tab, ENHANCED RENDERING, *Motion Blur*: OFF, LOW, MEDIUM, HIGH; with *Enhanced Rendering* on; JayRewd's Vulkan renderer's idea, written again for Metal): the 3D view smeared along each pixel's motion, your own turning and moving included, as a camera's shutter would. The gun stays sharp (only its own sway blurs it) and the HUD is never blurred. `r_motionBlurShutter` (`0.5`) and `r_motionBlurFps` (`60`) set the exposure: half a frame at 60 frames a second, 1/120 s, the same at any frame rate, so at a high frame rate each streak covers several frames' motion (`r_motionBlurFps 0`: half of each frame's own motion, shorter the faster the game runs); `r_motionBlurCamera 0` blurs only what moves, not your own turning. Off (the default) none of it exists: no memory, no extra work, the frame as before. On, it costs the GPU about 0.9 ms a frame at 1920x1080 on an M4 at MEDIUM (0.75 at LOW, 1.0 at HIGH), which is also how much later the frame is done; it adds no frame of delay. Competitive players usually leave it off: it blurs exactly what you are looking for while turning. No restart needed. |
| `r_dof`, `r_dofQuality` | `0`, `1` | **Depth of field** (Options' Video tab, ENHANCED RENDERING, *Depth of Field*: OFF, LOW, MEDIUM, HIGH; with *Enhanced Rendering* on; JayRewd's Vulkan renderer's idea, written again for Metal): the 3D view in focus where the crosshair is and soft in front of it and behind it, as a camera lens would; the focus follows what you aim at over a quarter of a second (`r_dofFocusSpeed`, `0.25`; `0` at once), or stays at `r_dofFocus` units (`0`, the default: on what is under the crosshair). `r_dofAperture` (`0.5`) sets how soft: at the default, focused 3 m away, the far distance is blurred by half a percent of the screen's height, more through a scope. The gun and the HUD are never blurred. Off (the default) none of it exists: no memory, no extra work, the frame as before. On, it costs the GPU about 1 ms a frame at 1920x1080 on an M4 at MEDIUM (0.9 at LOW, 1.25 at HIGH; more with a stronger `r_dofAperture`), which is also how much later the frame is done; it adds no frame of delay. Works with or without the other effects (with the motion blur, the blur smears the depth of field's picture). No restart needed. |
| `cl_nullbinds` | `0` | `1`: **the newest key wins** for forward and back, the two strafes and the two leans. Holding both no longer stops you: the key pressed last counts, and letting it go hands the move back to the one still held. Some communities count this as an unfair advantage (like Snap Tap keyboards): it's off unless you turn it on. |
| `cg_remotePrediction` | `1` | **Other players drawn where your shot will find them** (Project: Omaha's; Options' Gameplay tab, *Remote Prediction*). Stock servers have no lag compensation: a shot is traced against where everyone is when your command arrives, so a moving player had to be led by about your ping. With it on (the default; `0` turns it off), the client measures that delay from the snapshots that acknowledge its commands and draws each player that far ahead, their keys worked out from their velocity and run forward under the game's movement physics (along walls, up stairs). With a player strafing and juking at 50, 100 and 150 ms ping, a shot at the middle of the drawn player landed within 12 units 94, 87 and 76 % of the time instead of 63, 18 and 15 %; right after a sudden turn the drawn player overshoots for a moment. Collision and your own movement keep the server's positions, and nothing sent changes. Off in demos, single player, while spectating, and for players dead, on ladders, turrets or in water. With the lagometer up, its graph shows the lead (a white line) and the misses of enemies in view (12 units or more, in violet, with *PRED. ERROR*). `cg_remotePredictionMaxLead` (`0`: all the ping made up for, or the most in ms), `cg_remotePredictionPush` (`1`: a player whose commands reach the server late runs further ahead, by half their backlog, so they keep moving instead of freezing; Options' Gameplay tab, *Smooth Lagging Players*, as in Project: Omaha, greyed while Remote Prediction is off) and `cg_remotePredictionSmooth` (`15`: a new snapshot's correction fades out, a third left after that many ms; `0` none). |
| `cg_spectatefirstperson` | `0` | **The player you follow, through their eyes** (Options' Gameplay tab, SPECTATING, *First-Person Spectating*; the *Spectator View* key on the Controls tab, F by default, switches it). On any server: every server sends a follower a camera behind the player, aimed where they aim, and the client works their eye, crouch and lean back from it and draws their gun, its firing, reloads and scope, and the crosshair. Not sent to spectators, so not shown: their ammo and weapon list, the red flash and the shake when they are hit. On a server of this code with `g_spectatefollow_firstperson 1`, the server is asked for the setting instead (`spectatemode`), and its view has the ammo too. F is given once to a config where neither F nor the action is bound already (`cl_reloadedbinds`). |
| `cl_latencyStats` | `0` | `1` prints input-to-screen times while you play. |

**Upstream's, with new behavior or defaults:**

| Setting | Default | What it does here |
|---|---|---|
| `com_maxfps` | `125` (upstream `85`) | The render cap, exact now (240 is 240, not 250). With `cl_movefps` on, any value; `0` is uncapped. On a 240 Hz display **480** showed input ~1 ms sooner than 250. With `cl_movefps 0` it is also the command rate: stay at 250 or below. |
| `r_fullscreen`, `r_noborder` | `1`, `0` | `1` and `1`: the **fullscreen Space**, the cleanest mode (the other displays go black: macOS blanks them when the displays share their Spaces, `r_blackOutDisplays` covers them when each has its own). `1` and `0`: exclusive fullscreen; at another `r_mode` size than the screen's the game renders at that size and the display hardware scales it up (smooth, as a PC's GPU scaling, at no cost), while the screen keeps its own resolution and refresh rate: no mode switch, no 60 or 75 Hz sizes, Cmd+Tab as usual. `0`: a window, which macOS composites (more latency). Every fullscreen mode goes direct to the display. |
| `r_swapInterval` | `0` | `0` shows each frame at once (it can tear). `1` is vsync: tear-free, about two refreshes later. |
| `m_filter` | `0` (upstream `1` on macOS) | `1` averages each frame's mouse movement with the frame before's: half of every movement shows a frame later. Configs saved by earlier builds hold `1`: set it to `0`. |
| `cl_ctrlbindings` | `0` | A setting of its own now: `1` turns on the Ctrl and Del key bindings (`ctrlbind`), `cl_altbindings 1` only the Alt and Ins ones (`altbind`). Upstream's `cl_altbindings 1` turned on both: if you use Ctrl bindings, set `cl_ctrlbindings 1` too. |
| `ui_crosshair` | `1` | The crosshair is drawn as boxes, by default CS2's default crosshair without its outline, white (arms two pixels thick, eight long, a gap of four): `cg_crosshair_length` (`8`), `cg_crosshair_gap` (`4`, from the center) and `cg_crosshair_thickness` (`2`) in pixels at 1080 lines, scaled with the screen's height as CS2 does it, and `cg_crosshair_color` (`RRGGBB`, `FFFFFF`); a change shows at once. Length `0`: no arms; gap `0`: the arms touch the center. Centered to the pixel at any size, one draw a frame (two with an outline). Configs saved by earlier builds hold `4`, `3`, `1` (the stock image's shape): set the sizes for this one. `0` (the Options' Crosshair box) hides it. The teammate crosshair and `cg_crosshair`'s image are gone. |
| `cg_scope_t` | `1` | **Kar98 T-Style** (Options → HUD → SCOPE). The Kar98 omits the upper arm. Set to `0` for the Springfield cross. Both use a fixed one-pixel line, even while moving. The scope has a clear interior and a soft rim. Its diameter at half opacity is 82.2% of the shorter side of the 3D view. |
| `com_busyWait` | `0` | `1` spins the CPU through the frame wait: ~0.05–0.1 ms sooner, for a full core. |
| `cl_maxpackets` | `125` (upstream `30`) | Every command in its own packet. |
| `s_speaker_type` | `0` | `1` is **headphone 3D** (Apple's HRTF): sounds behind, above or below you sound there. `0` is stereo, as the original pans. |
| `s_ambientvolume` | `1` | The soundtrack's volume (the console's; Options has *Cinematic* instead). `0` turns the soundtrack off entirely: no song is opened or played. The sounds *Cinematic* mutes (`s_cinematic`) play at this volume too, and at `0` not at all. |
| `s_cinematic` | `0` | **Cinematic** (Options: Audio, *Cinematic*), what players typed the stock `cinematic` command for (gone with the video player): `1` mutes the soundtrack's background ambience (the stereo loop most maps play all round, what that command stopped: every song of a map's soundtrack not in `sound/music/`) and the maps' scripted set pieces and loudest background loops, none a player makes, so steps and shots are clearer: the planes flying over (V2 Rocket Facility's at each round's start, Breakthrough's Castello, Monte Cassino and Monte Battaglia), Kasserine's bridge blast, and the river and basement water on The Bridge and The Crossroads and the waves on Omaha (Allied Assault's servers; Spearhead's and Breakthrough's place none). Music (the win music of Spearhead's and Breakthrough's Tug of War maps too) and voices ("Good job team", the announcer) are never among them, nor gunfire, steps, hits or explosions a player causes. They play at the soundtrack's volume (`s_ambientvolume`). Muted (or at `s_ambientvolume 0`) they aren't started, nor read or decoded at a map's load (read as they first play when let back); the ambience playing stops when it's turned on, and starts again when it's turned off. Picked on the client by the file a server's alias plays, so it works on any server, 1.11, Spearhead and Breakthrough's too. |
| `r_uselod` | `0` (upstream `1`) | `0`: soldiers and weapons at full detail at any distance. Not saved in configs: set it at launch or in `autoexec.cfg`. |
| `ui_console` | `1` (upstream `0`) | The console key works; the game still starts at the main menu. |

In exclusive fullscreen, anything animating on another display costs frames (about a fifth at 480 a second): keep other displays still, or use the Space.

## Online

- The server side is upstream's: this client plays on stock MOHAA and OpenMoHAA servers.
- Backpedal and strafe move at the original game's speeds (upstream OpenMoHAA's are 25% and 18% faster), in this client's prediction and on a server it hosts. Your movement then matches stock MOHAA servers and servers with the same fix ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)); on an upstream OpenMoHAA server, the server corrects you slightly while you backpedal or strafe, until upstream changes too.
- A player's top speed is truncated as MOHAA 1.11 does it, on a server this build hosts: at the default `sv_dmspeedmult 1.1` an SMG runs at 262 (upstream OpenMoHAA: 264) and a rifle at 257 (258); other weapons are unchanged. It isn't a setting. On other servers your speed is theirs.
- Fire delays are rounded as MOHAA 1.11 does it, on a server this build hosts: a gun whose delay is a whole number of server frames is ready on the earlier frame as often as in stock (at `sv_fps 20` the Garand about 54% of shots, upstream OpenMoHAA 20%), and in Allied Assault a pistol whip right after a shot waits the 0.1 s delay, as in stock. It isn't a setting. On other servers the timing is theirs.
- A bullet reaches a player's head or arms where they sit outside the player's box, on a server this build hosts: MOHAA 1.11 looks for players by their box alone, so a shot straight along a compass direction (down most corridors) passes through a leaning head, or the arms of a player seen from the side. This one departs from the original on purpose ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-101); on other servers hits are theirs.
- A death plays one of several animations for where the last hit landed, by the chances the game's own files give them, on a server this build hosts: MOHAA 1.11 reads those chances wrongly, so every one passes and a death always plays the first animation listed, and five of its death animations never show. This one departs from the original on purpose ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-102); on other servers deaths are theirs.
- A respawn is allowed as soon as the death animation ends, on a server this build hosts: MOHAA 1.11 waits a second more. This one departs from the original on purpose ([openmohaa-server](https://github.com/fortemoh/openmohaa-server)'s SD-103); on other servers the wait is theirs.
- With `cl_movefps` on, a server receives one command per step, each exactly one step long: the steps a stock client at that rate sends on average. A shot or jump with `cl_movesubgrid` splits one step in two (4 + 4 ms at 125, as a stock client at 250 frames a second sends all the time).
- No GUID: this client sends no `cl_guid`, as the original game's clients don't. Servers that track players by GUID see you without one.
- **A dedicated server** comes as its own download, `mohreloaded-server-<version>-mac.zip`: `mohreloaded-server` and `game.dylib`, to copy into the game folder next to `main/` (clear the download's quarantine first, as in step 2). Its `INSTALL.txt` has the commands; the settings are in upstream's [server guide](docs/markdown/02-running/02-running-server.md). CI builds it (`-DBUILD_SERVER=ON`); it hasn't been played on a Mac yet.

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

The install signs `install/lib/mohreloaded/mohreloaded.app` ad hoc (the game libraries are inside it); don't change files inside the app afterwards. If CMake doesn't find Homebrew's Bison, add `-DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison"`; if the build says "Metal shader compiler not found", add `-DMETAL_TOOLCHAIN_BIN="$(dirname "$(xcrun -f metallib)")"`. CI builds exactly this on every push (`.github/workflows/macos-metal.yml`). The version is set in `cmake/identity.cmake` (1.0.0, shared with the `vulkan` branch); a build says `1.0.0+0.<commit>`. The scripts in `port/` are the developer's benchmark, screenshot and latency tools for one machine.

## Looks and limits

- **Looks like GL1**, except on purpose: foliage drawn after walls (a few tie pixels), all of 32+ dynamic lights lighting the world (MOHAA lit nothing on arm64), doors and lifts lit by every dynamic light, models at full detail, walls and windows you lean into kept whole (`r_depthClamp`), the chat and game messages kept clear of the compass at every resolution, the name of whoever hits you kept in its place beside the health bar at every resolution, no team icon beside the health bar in team games, and `r_gamma` applied in the final pass instead of the display's gamma table.
- **Tested on one Mac.** Reports from other Macs and ProMotion displays are welcome.
- **Not notarized**, hence the quarantine step.
- **At low frame caps** (about 60 or less) with `cl_movefps` on, the game keeps a CPU core busy between frames to send each command on time.
- **Removed:** gamepads and joysticks, the `openmohaa://` link handler, the update checker; Windows, Linux and Intel Macs.

## More

- The full record of the port (every decision, measurement and session): [`docs/METAL_PORT_PLAN.md`](docs/METAL_PORT_PLAN.md).
- Upstream, its documentation and community: [openmoh/openmohaa](https://github.com/openmoh/openmohaa). Its guides in [`docs/markdown`](docs/markdown) apply here except for Windows, Linux, the launchers, where configs go (above) and building.
- Thanks to the OpenMoHAA team for the engine (built on [ioquake3](https://github.com/ioquake/ioq3) and the F.A.K.K SDK), to JayRewd, whose ideas were measured and re-implemented here, and to notuern for the sub-grid.
- OpenMoHAA is GPL-2.0 ([`COPYING.txt`](COPYING.txt)). It is an independent project, not affiliated with or endorsed by Electronic Arts.
