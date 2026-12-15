#!/usr/bin/env python3
"""Run two HUD scale sweeps and restart under both frame completion paths.
Requires port/build.sh metal and OMM_GAME_DIR. Use MTL_DEBUG_LAYER=1 to check resource lifetime.
"""
from pathlib import Path
import re
import subprocess
import tempfile


def config():
    yield "wait 6000\nfinishloadingscreen\nwait 1000"
    for sweep in range(2):
        for step in range(5, 41):
            # Apply in gameplay, with several draws before each renderer snapshot.
            yield f"echo SWEEP_{sweep}_{step}\nset cg_hud_scale {step / 20:g}\nwait 100\nimagelist"
    yield "echo SWEEPS_DONE"
    # Retire the old layer with and without the diagnostic completion handler.
    for stats in (1, 0, 1):
        yield f"set r_metalPresentStats {stats}\nwait 200\nvid_restart\nwait 1200"
        yield "set cg_hud_scale 1\nwait 200\nimagelist\necho RESTART_DONE"
    yield "wait 100\nquit"


def verify(log):
    before, _, after = log.partition("SWEEPS_DONE")
    steps = re.split(r"(?m)^SWEEP_\d_\d+\s*$", before)[1:]
    restarts = after.split("RESTART_DONE")[:-1]
    if len(steps) != 72 or len(restarts) != 3 or any("total images" not in step for step in restarts):
        raise RuntimeError("Game did not complete both sweeps and all renderer restarts")
    slots, totals, sizes = [], [], []
    for i, step in enumerate(steps):
        if step.count("Competitive HUD: baked") != 1:
            raise RuntimeError(f"Expected one HUD bake at step {i}")
        rows = re.findall(r"(?m)^\s*\d+:\s+(\d+)\s+(\d+).*?ui_bake/(\d+)\.tga", step)
        if not rows or len({row[2] for row in rows}) != len(rows):
            raise RuntimeError(f"Missing or duplicate shape slots at step {i}")
        slots.append(len(rows))
        sizes.append(sum(int(w) * int(h) * 4 for w, h, _ in rows))
        totals.append(int(re.search(r"(\d+) total images", step)[1]))
    # The first sweep may warm additional font sizes. Revisiting the scales
    # should not grow the image table, and the shapes must actually resize.
    if len(set(slots)) != 1 or len(set(totals[36:])) != 1 or sizes[:36] != sizes[36:] or len(set(sizes)) < 2:
        raise RuntimeError(f"Image table grew or sizes did not repeat: {totals}, {sizes}")
    print(f"72 scale changes and three restarts passed. Peak {max(slots)} shape slots, {max(totals)} total images.")


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    scratch = root / "home.noindex"
    scratch.mkdir(exist_ok=True)
    log = root / "build.noindex/hudtest.log"
    log.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=scratch) as tmp:
        main = Path(tmp) / "main"
        main.mkdir()
        (main / "hudtest.cfg").write_text("\n".join(config()) + "\n")
        args = [root / "port/run.sh", "metal", "+set", "fs_homepath", tmp]
        for setting in ("r_mode -1", "r_customwidth 1920", "r_customheight 1080", "r_fullscreen 0",
                        "in_mouse 0", "in_mouseRaw 0", "in_nograb 1", "sv_gamespy 0", "net_enabled 0",
                        "cl_discordPresence 0", "s_initsound 0", "ui_holdload 1", "g_gametype 0",
                        "thereisnomonkey 1", "cg_drawviewmodel 0", "developer 1", "r_metalPresentStats 1",
                        "com_maxfps 125", "com_maxfpsUnfocused 0"):
            args += ["+set", *setting.split()]
        args += ["+devmap", "dm/mohdm6", "+set", "fixedtime", "10", "+exec", "hudtest.cfg"]
        print(f"Running windowed HUD check. Game log in {log}", flush=True)
        with log.open("wb") as output:
            subprocess.run(args, cwd=root, stdout=output, stderr=subprocess.STDOUT, timeout=180, check=True)
        verify(log.read_text(errors="replace"))
