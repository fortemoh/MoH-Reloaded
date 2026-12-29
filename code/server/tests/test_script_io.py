"""Offline, opt-in server tests. Configure CMake with -DTEST_GAME_DATA=/path/to/MoHAA."""

import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest
import zipfile


SERVER = DATA = None
MIB = 1024 * 1024


def limit_file_size():
    # Fail buffered writes at a predictable boundary in the child process only.
    import resource
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (MIB, MIB))


class ScriptIO(unittest.TestCase):
    def setUp(self):
        if not SERVER or not DATA:
            self.skipTest("Run through CTest with TEST_GAME_DATA configured")
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        self.main = self.home / "main"
        self.script = self.main / "maps/dm/mohdm1.scr"
        self.script.parent.mkdir(parents=True)

    def run_map(self, script, *commands, limit=False, server=None, base=None, extra_paths=None, exit_code=0, gametype=2):
        server = server or SERVER
        if script is not None:
            self.script.write_text("main:\n" + script + "\nend\n")
        env = dict(os.environ, HOME=str(self.home), XDG_CONFIG_HOME=str(self.home),
                   XDG_DATA_HOME=str(self.home), XDG_STATE_HOME=str(self.home))
        args = [str(server), "+set", "fs_basepath", str(base or DATA)]
        paths = {k: str(self.home) for k in ("fs_homepath", "fs_homeconfigpath", "fs_homedatapath", "fs_homestatepath")}
        if extra_paths:
            paths.update({k: str(v) for k, v in extra_paths.items()})
        for key, value in paths.items():
            args += ["+set", key, value]
        args += ["+set", "net_enabled", "0", "+set", "sv_gamespy", "0", "+set", "dedicated", "1",
                 "+set", "com_target_game", "0", "+set", "g_gametype", str(gametype), "+map", "dm/mohdm1"]
        result = subprocess.run([*args, *commands, "+wait", "+quit"], cwd=server.parent, env=env,
                                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                preexec_fn=limit_file_size if limit else None, timeout=45)
        log = result.stdout.decode(errors="replace")
        self.assertEqual(result.returncode, exit_code, log)
        if not exit_code:
            self.assertIn("ShutdownGame", log)
        return log

    @unittest.skipUnless(os.name == "posix", "Windows displays a modal error dialog")
    def test_missing_module(self):
        # Isolate both library search paths, even if DATA is a complete installation.
        server = self.home / SERVER.name
        shutil.copy2(SERVER, server)
        base = self.home / "base"
        base.mkdir()
        (base / "main").symlink_to(DATA / "main", target_is_directory=True)
        log = self.run_map(None, server=server, base=base, exit_code=3)
        self.assertIn("Install the matching game library", log)

    def test_stock_map_startup(self):
        # Stock map initialization exercises event setters in optimized builds.
        self.assertIn("Server Initialization Complete", self.run_map(None))

    def test_copy_flush_config_and_shutdown(self):
        data = b"some data\n" * 9000
        (self.main / "data.txt").write_bytes(data)
        (self.main / "backup.txt").write_bytes(b"previous backup")
        for name, length in [("limit.txt", 64 * MIB), ("large.txt", 64 * MIB + 1)]:
            with (self.main / name).open("wb") as stream:
                stream.truncate(length)
        (self.main / "result.txt").write_text("replace me")
        log = self.run_map("""
local.f = fopen "main/log.txt" "w"
local.put = fputs local.f "saved"
local.fl = fflush local.f
local.data = fs_read_content "log.txt"
fs_write_content "flush.txt" ("flush=" + local.fl + " data=" + local.data)
fclose local.f
local.same = fcopy "main/data.txt" "data.txt"
local.large = fcopy "main/large.txt" "main/backup.txt"
local.ok = fcopy "main/limit.txt" "main/result.txt"
fs_write_content "status.txt" ("copy=" + local.ok)
stuffcmd "echo before-stop; wait; echo stale-command"
""", "+set", "config", "auto.blue.cfg", "+seta", "savedtest", "1",
                           "+writeconfig", "team.blue.cfg", "+set", "savedtest", "99",
                           "+exec", "configs/team.blue.cfg", "+savedtest",
                           "+writeconfig", "my team.cfg",
                           "+writeconfig", "plain", "+writeconfig", "x" * 256, "+wait", "+killserver", "+wait", "+echo", "after-stop")
        self.assertEqual((self.main / "flush.txt").read_text(), "flush=0 data=saved")
        self.assertEqual((self.main / "data.txt").read_bytes(), data)
        self.assertEqual((self.main / "backup.txt").read_bytes(), b"previous backup")
        self.assertEqual((self.main / "status.txt").read_text(), "copy=0")
        self.assertEqual((self.main / "result.txt").stat().st_size, 64 * MIB)
        self.assertIn("before-stop", log)
        self.assertIn("after-stop", log)
        self.assertNotIn("stale-command", log)
        self.assertIn("execing configs/team.blue.cfg", log)
        self.assertIn('"savedtest" is:"1"', log)
        configs = self.main / "configs"
        for name in ("team.blue.cfg", "auto.blue.cfg", "my team.cfg", "plain.cfg"):
            self.assertIn("savedtest", (configs / name).read_text())
        self.assertFalse((configs / "team.blue").exists())
        self.assertFalse(list(configs.glob("xxxx*")))

        # Startup execution of a config filename containing spaces must work and restore saved values.
        spaced_log = self.run_map(None, "+set", "config", "my team.cfg", "+savedtest")
        self.assertIn("execing configs/my team.cfg", spaced_log)
        self.assertIn('"savedtest" is:"1"', spaced_log)

    @unittest.skipUnless(os.name == "posix", "requires a per-process file size limit")
    def test_write_failure(self):
        for name, size in [("full.txt", MIB), ("source.txt", MIB + 1)]:
            with (self.main / name).open("wb") as stream:
                stream.truncate(size)
        (self.main / "backup.txt").write_text("backup")
        self.run_map("""
local.f = fopen "main/full.txt" "a"
local.put = fputs local.f "test"
local.fl = fflush local.f
fclose local.f
local.c = fcopy "main/source.txt" "main/backup.txt"
fs_write_content "flush.txt" ("put=" + local.put + " flush=" + local.fl)
""", limit=True)
        self.assertEqual((self.main / "flush.txt").read_text(), "put=0 flush=-1")
        self.assertEqual((self.main / "backup.txt").read_text(), "backup")
        self.assertFalse(list(self.main.glob("backup.txt.*")))

    def test_shared_limit_and_restart(self):
        lines = ['local.pre = getcvar "sv_scriptfiles"']
        lines += [f'local.f{i} = fopen "main/old{i}.txt" "w"' for i in range(17)]
        lines += [f'local.n{i} = fs_open_write "new{i}.txt"' for i in range(16)]
        # Leave the remaining files open for level cleanup on both runs.
        lines += ['local.count = getcvar "sv_scriptfiles"', 'fclose local.f0',
                  'local.extra = fs_open_write "reopened.txt"', 'local.post = getcvar "sv_scriptfiles"',
                  'local.n0 close', 'local.log = fopen "main/counts.txt" "a"',
                  'local.put = fputs local.log (local.pre + "/" + local.count + "/" + local.post + " ")',
                  'stuffcmd "echo fresh-command; wait; wait; echo resumed-command"']
        log = self.run_map("\n".join(lines), "+wait", "+wait", "+restart", "+wait", "+wait")
        self.assertFalse((self.main / "new15.txt").exists())
        self.assertTrue((self.main / "reopened.txt").exists())
        self.assertEqual((self.main / "counts.txt").read_text(), "0/32/32 0/32/32 ")
        self.assertEqual(log.count("fresh-command"), 2)
        self.assertEqual(log.count("resumed-command"), 1)

    def test_sandbox_containment_zip_and_cvars(self):
        outside = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, outside, True)
        (outside / "secret.txt").write_text("TOP_SECRET_VALUE")

        alt_root = self.home / "altroot"
        alt_main = alt_root / "main"
        alt_main.mkdir(parents=True)
        (alt_main / "alt_ok.txt").write_text("alt_content")

        (self.main / "realdir").mkdir()
        (self.main / "realdir" / "inside.txt").write_text("ok")
        (self.main / "blocker").write_text("not a directory")
        (self.main / "serverbans.dat").write_text("0 127.0.0.1 32\n")
        (self.main / "custombans.txt").write_text("0 10.0.0.1 32\n")
        with (self.main / "over_limit.txt").open("wb") as stream:
            stream.truncate(16 * MIB + 1)

        # Build a test pk3 with one valid entry and one entry with a corrupted deflate payload / CRC.
        pk3_path = self.main / "z_sandbox_test.pk3"
        with zipfile.ZipFile(pk3_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("pk3ok.txt", "0123456789abcdef")
            zf.writestr("pk3bad.txt", "this payload will be corrupted " * 16)
        raw = bytearray(pk3_path.read_bytes())
        bad_hdr = raw.find(b"pk3bad.txt")
        self.assertGreater(bad_hdr, 0)
        # Flip bytes inside the local compressed data for pk3bad.txt (immediately after local header + filename)
        data_off = bad_hdr + len(b"pk3bad.txt")
        raw[data_off] ^= 0xFF
        raw[data_off + 1] ^= 0xFF
        pk3_path.write_bytes(raw)

        has_symlinks = False
        if os.name == "posix":
            has_symlinks = True
            (self.main / "link_file.txt").symlink_to(outside / "secret.txt")
            (self.main / "LINK_DIR").symlink_to(outside, target_is_directory=True)
            (self.main / "realdir" / "nested_link").symlink_to(outside, target_is_directory=True)
            (alt_main / "alt_link.txt").symlink_to(outside / "secret.txt")

        script = """
thread try_ban_read
thread try_custom_ban_write
thread try_dir_remove
thread try_dir_rename
thread try_symlink_file
thread try_symlink_dir_case
thread try_symlink_flist
thread try_alt_symlink
waitframe

local.mk = fnewdir "main/blocker/child"
local.alt = fs_read_content "alt_ok.txt"
local.big = fs_read_content "over_limit.txt"
local.is_big_nil = 0
if (local.big == NIL) { local.is_big_nil = 1 }

local.fok = fopen "main/pk3ok.txt" "rb"
local.sk_bad = fseek local.fok 2147483640 2
local.sk_ok = fseek local.fok 4 0
local.ok_tail = freadall local.fok
fclose local.fok

local.fwo = fopen "main/wo_err.txt" "wb"
local.wo_c = fgetc local.fwo
local.wo_s = fgets local.fwo 16
local.wo_eof = feof local.fwo
fclose local.fwo

local.fbad = fopen "main/pk3bad.txt" "rb"
local.bad_data = freadall local.fbad
local.bad_all_nil = 0
if (local.bad_data == NIL) { local.bad_all_nil = 1 }
fclose local.fbad
local.fbad2 = fs_open_read "pk3bad.txt"
local.bad_read = local.fbad2 read 64
local.fbad2 close
local.bad_pak = fs_read_content "pk3bad.txt"
local.bad_pak_nil = 0
if (local.bad_pak == NIL) { local.bad_pak_nil = 1 }

local.fl = flist "realdir" ".txt" 1
local.fl_out = ""
if (local.fl != NIL) {
    for (local.i = 0; local.i < local.fl.size; local.i++) {
        local.fl_out = local.fl_out + local.fl[local.i] + ","
    }
}

local.rootlist = flist "" "" 0
local.saw_ban = 0
if (local.rootlist != NIL) {
    for (local.i = 0; local.i < local.rootlist.size; local.i++) {
        if (local.rootlist[local.i] == "serverbans.dat" || local.rootlist[local.i] == "custombans.txt" || local.rootlist[local.i] == "link_file.txt") {
            local.saw_ban = 1
        }
    }
}

setcvar "sv_maxclients" "64"
setcvar "config" "pwned.cfg"
local.mc = getcvar "sv_maxclients"
local.cfg = getcvar "config"

fs_write_content "audit_out.txt" ("mk=" + local.mk + "|alt=" + local.alt + "|bignil=" + local.is_big_nil + "|skbad=" + local.sk_bad + "|skok=" + local.sk_ok + "|tail=" + local.ok_tail + "|wo=" + local.wo_c + "," + local.wo_s.size + "," + local.wo_eof + "|badallnil=" + local.bad_all_nil + "|badread=" + local.bad_read.size + "|badpaknil=" + local.bad_pak_nil + "|fl=" + local.fl_out + "|sawban=" + local.saw_ban + "|mc=" + local.mc + "|cfg=" + local.cfg)
end

try_ban_read:
    local.x = fs_read_content "serverbans.dat"
    if (local.x != NIL) { fs_write_content "leak_ban.txt" local.x }
end

try_custom_ban_write:
    fs_write_content "custombans.txt" "wiped"
end

try_dir_remove:
    local.r = fremove "main/realdir"
    if (local.r != NIL) { fs_write_content "removed_dir.txt" ("" + local.r) }
end

try_dir_rename:
    local.r = frename "main/realdir" "main/moveddir"
    if (local.r != NIL) { fs_write_content "renamed_dir.txt" ("" + local.r) }
end

try_symlink_file:
    local.x = fs_read_content "link_file.txt"
    if (local.x != NIL) { fs_write_content "leak_link.txt" local.x }
end

try_symlink_dir_case:
    local.x = fs_read_content "link_dir/secret.txt"
    if (local.x != NIL) { fs_write_content "leak_dir.txt" local.x }
end

try_symlink_flist:
    local.l = flist "link_dir" "" 0
    if (local.l != NIL) { fs_write_content "leak_flist.txt" "unexpected" }
end

try_alt_symlink:
    local.x = fs_read_content "alt_link.txt"
    if (local.x != NIL) { fs_write_content "leak_alt.txt" local.x }
end
"""
        self.script.write_text("main:\n" + script)
        log = self.run_map(None, "+set", "sv_banFile", "custombans.txt", "+set", "sv_maxclients", "8",
                           extra_paths={"fs_homestatepath": alt_root})

        out = (self.main / "audit_out.txt").read_text()
        self.assertIn("mk=-1", out)
        self.assertIn("alt=alt_content", out)
        self.assertIn("bignil=1", out)
        self.assertIn("skbad=-1", out)
        self.assertIn("skok=0", out)
        self.assertIn("tail=456789abcdef", out)
        self.assertIn("wo=-1,0,0", out)
        self.assertIn("badallnil=1", out)
        self.assertIn("badread=0", out)
        self.assertIn("badpaknil=1", out)
        self.assertIn("fl=inside.txt,", out)
        self.assertNotIn("secret.txt", out)
        self.assertIn("sawban=0", out)
        self.assertIn("mc=8", out)
        self.assertIn("cfg=|", out + "|")  # protected config cvar returns empty to scripts
        self.assertEqual((self.main / "custombans.txt").read_text(), "0 10.0.0.1 32\n")
        self.assertTrue((self.main / "realdir" / "inside.txt").exists())
        self.assertFalse((self.main / "moveddir").exists())
        for unexpected in ("leak_ban.txt", "removed_dir.txt", "renamed_dir.txt"):
            self.assertFalse((self.main / unexpected).exists(), f"{unexpected} should not exist")
        if has_symlinks:
            for unexpected in ("leak_link.txt", "leak_dir.txt", "leak_flist.txt", "leak_alt.txt"):
                self.assertFalse((self.main / unexpected).exists(), f"{unexpected} should not exist")
            self.assertIn('WARNING: script file read refused for "link_file.txt"', log)
            self.assertIn('WARNING: script file read refused for "link_dir/secret.txt"', log)
            self.assertIn('WARNING: script flist refused for "link_dir"', log)
            self.assertIn('WARNING: script file read refused for "alt_link.txt"', log)
        self.assertIn('WARNING: script file read refused for "serverbans.dat"', log)
        self.assertIn('WARNING: script file write refused for "custombans.txt"', log)
        self.assertIn('WARNING: script fremove refused for "main/realdir"', log)
        self.assertIn('WARNING: script frename refused for "main/realdir" -> "main/moveddir"', log)
        self.assertNotIn("TOP_SECRET_VALUE", log)

    @unittest.skipUnless(os.name == "posix", "requires POSIX symlinks")
    def test_symlinked_gamedir_blocked(self):
        outside = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, outside, True)
        (outside / "gd_secret.txt").write_text("GAMEDIR_SECRET")

        alt_root = self.home / "symlinked_gd_root"
        alt_root.mkdir()
        (alt_root / "main").symlink_to(outside, target_is_directory=True)

        self.script.write_text("""main:
thread try_gd_read
thread try_gd_flist
waitframe
fs_write_content "gd_done.txt" "ok"
end

try_gd_read:
    local.x = fs_read_content "gd_secret.txt"
    if (local.x != NIL) { fs_write_content "gd_leak.txt" local.x }
end

try_gd_flist:
    local.l = flist "" "" 0
    if (local.l != NIL) { fs_write_content "gd_flist_leak.txt" "unexpected" }
end
""")
        log = self.run_map(None, extra_paths={"fs_homestatepath": alt_root})
        self.assertEqual((self.main / "gd_done.txt").read_text(), "ok")
        self.assertFalse((self.main / "gd_leak.txt").exists())
        self.assertFalse((self.main / "gd_flist_leak.txt").exists())
        self.assertIn('WARNING: script file read refused for "gd_secret.txt"', log)
        self.assertIn('WARNING: script flist refused for ""', log)
        self.assertNotIn("GAMEDIR_SECRET", log)

    def test_fresh_homedata_and_transition_hardening(self):
        # Fresh nonexistent fs_homedatapath leaf dir must still allow script writes,
        # while fs_filedir/sv_dlURL, unregistered-cvar quotes, and unsafe map transitions are refused.
        fresh_home = self.home / "fresh_homedata"
        self.assertFalse(fresh_home.exists())
        log = self.run_map("""
fs_write_content "fresh.txt" "created"
local.fd = getcvar "fs_filedir"
setcvar "sv_dlURL" "http://evil.invalid"
setcvar "fresh_unreg" "bad\\"quote"
map "dm/mohdm1\\"; quit; //"
bsptransition "   vstr evil"
leveltransition "dm/mohdm1; quit"
missiontransition "dm/mohdm1\\nquit"
$world nextmap "vstr evil; quit"
fs_write_content "check.txt" ("fd=" + local.fd + "|unreg=" + (getcvar "fresh_unreg"))
""", extra_paths={"fs_homedatapath": fresh_home}, gametype=0)
        self.assertEqual((fresh_home / "main" / "fresh.txt").read_text(), "created")
        self.assertEqual((fresh_home / "main" / "check.txt").read_text(), "fd=|unreg=")
        self.assertIn('WARNING: script setcvar refused for protected cvar "sv_dlURL"', log)
        self.assertIn('WARNING: script setcvar refused quote in unregistered cvar "fresh_unreg"', log)
        self.assertIn("WARNING: script map refused invalid map name", log)
        self.assertIn("WARNING: map transition refused invalid map name", log)
        self.assertIn("WARNING: world nextmap refused invalid map name", log)


if __name__ == "__main__":
    SERVER, DATA = (Path(arg).resolve() for arg in sys.argv[1:3])
    unittest.main(argv=sys.argv[:1])
