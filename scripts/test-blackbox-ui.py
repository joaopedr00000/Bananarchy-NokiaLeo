#!/usr/bin/env python3
"""Host and static integration tests for Blackbox UI & lifecycle wiring."""

from __future__ import annotations

import glob
import os
import pathlib
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
DAEMONS = ROOT / "src" / "bananarchy-daemons"
PLUGINS = ROOT / "src" / "dwm-plugins"
LIBLAPSE = ROOT / "src" / "liblapse"
CONF_PATH = ROOT / "overlay" / "rootfs" / "etc" / "bananarchy" / "blackbox.conf"
MODEMDIAL = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "sxmo_modemdial.sh"


def assert_contains(path: pathlib.Path, needles: list[str]) -> None:
    text = path.read_text(encoding="utf-8")
    for needle in needles:
        if needle not in text:
            raise AssertionError(f"{path.relative_to(ROOT)} missing expected pattern: {needle!r}")


def assert_not_contains(path: pathlib.Path, needles: list[str]) -> None:
    text = path.read_text(encoding="utf-8")
    for needle in needles:
        if needle in text:
            raise AssertionError(f"{path.relative_to(ROOT)} unexpectedly contains forbidden pattern: {needle!r}")


def compile_host_blackboxd(tmpdir: pathlib.Path) -> pathlib.Path:
    out_bin = tmpdir / "bananarchy-blackboxd"
    sources = (
        [str(DAEMONS / "bananarchy-blackboxd.c")]
        + sorted(glob.glob(str(LIBLAPSE / "src" / "*.c")))
        + sorted(glob.glob(str(LIBLAPSE / "t2c" / "*.c")))
    )
    cmd = [
        "gcc",
        "-std=c11",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{DAEMONS}",
        f"-I{LIBLAPSE / 'include'}",
        "-o",
        str(out_bin),
        *sources,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(f"host blackboxd build failed:\n{res.stderr}\n{res.stdout}")
    return out_bin


def run_bb(bin_path: pathlib.Path, args: list[str], env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(bin_path), *args], env=env, capture_output=True, text=True, check=False)


def test_config_and_socket_cli(bin_path: pathlib.Path, tmpdir: pathlib.Path) -> None:
    normal_home = tmpdir / "normal_home"
    duress_home = tmpdir / "duress_home"
    normal_home.mkdir()
    duress_home.mkdir()

    env_norm = {
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "HOME": str(normal_home),
        "XDG_RUNTIME_DIR": str(tmpdir / "xdg_norm"),
    }
    os.makedirs(env_norm["XDG_RUNTIME_DIR"], exist_ok=True)

    # Default --config-get returns full config when user file doesn't exist
    res = run_bb(bin_path, ["--config-get"], env_norm)
    assert res.returncode == 0, res.stderr
    assert "mode=smart_auto" in res.stdout, res.stdout
    assert "max_gear=3" in res.stdout, res.stdout
    assert "wideband_t2c=1" in res.stdout, res.stdout

    # Mutate mode and max_gear via --config-set and check 0600 permissions
    res = run_bb(bin_path, ["--config-set", "mode", "strict"], env_norm)
    assert res.returncode == 0, res.stderr
    res = run_bb(bin_path, ["--config-set", "max_gear", "2"], env_norm)
    assert res.returncode == 0, res.stderr

    user_conf = normal_home / ".config" / "bananarchy" / "blackbox.conf"
    assert user_conf.is_file(), f"missing user config {user_conf}"
    mode_bits = stat.S_IMODE(user_conf.stat().st_mode)
    assert mode_bits == 0o600, f"expected 0600 permissions on {user_conf}, got {oct(mode_bits)}"

    res = run_bb(bin_path, ["--config-get", "mode"], env_norm)
    assert res.returncode == 0 and res.stdout.strip() == "strict", repr(res.stdout)
    res = run_bb(bin_path, ["--config-get", "max_gear"], env_norm)
    assert res.returncode == 0 and res.stdout.strip() == "2", repr(res.stdout)

    for g in ("1", "3"):
        res = run_bb(bin_path, ["--config-set", "max_gear", g], env_norm)
        assert res.returncode == 0, res.stderr
        chk = run_bb(bin_path, ["--config-get", "max_gear"], env_norm)
        assert chk.returncode == 0 and chk.stdout.strip() == g, repr(chk.stdout)

    # Legacy 2p and invalid config keys/values must fail cleanly
    for bad_args in (
        ["--config-set", "mode", "invalid_xyz"],
        ["--config-set", "max_gear", "2p"],
        ["--gear=2p", "--selftest"],
    ):
        bad = run_bb(bin_path, bad_args, env_norm)
        assert bad.returncode != 0, f"invalid args unexpectedly accepted: {bad_args!r}"

    # Verify default Gear 3 --selftest succeeds cleanly
    st_res = run_bb(bin_path, ["--selftest", "--gear=3"], env_norm)
    assert st_res.returncode == 0, st_res.stderr
    assert "SELFTEST PASS gear=3" in st_res.stdout, st_res.stdout

    # Duress HOME isolation: duress HOME must not see normal_home's strict override
    env_duress = {
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "HOME": str(duress_home),
        "XDG_RUNTIME_DIR": str(tmpdir / "xdg_duress"),
    }
    os.makedirs(env_duress["XDG_RUNTIME_DIR"], exist_ok=True)
    res = run_bb(bin_path, ["--config-get", "mode"], env_duress)
    assert res.returncode == 0 and res.stdout.strip() == "smart_auto", (
        f"duress HOME leaked normal config: {res.stdout!r}"
    )

    # --forget-peers clears blackbox_peers.tsv
    peers_file = normal_home / ".config" / "bananarchy" / "blackbox_peers.tsv"
    peers_file.write_text("+15551234567\t1\t1700000000\n", encoding="utf-8")
    assert peers_file.is_file()
    res = run_bb(bin_path, ["--forget-peers"], env_norm)
    assert res.returncode == 0, res.stderr
    if peers_file.exists():
        assert peers_file.read_text(encoding="utf-8").strip() == "", "peers file not cleared"

    # Socket resolution via BANANARCHY_BLACKBOX_SOCK and fallback XDG_RUNTIME_DIR
    for sock_case in ("env_override", "xdg_default"):
        received: list[str] = []
        ready = threading.Event()
        if sock_case == "env_override":
            sock_path = tmpdir / "custom.sock"
            env_ctl = dict(env_norm, BANANARCHY_BLACKBOX_SOCK=str(sock_path))
            expected_cmd = "UPGRADE"
            ctl_args = ["--ctl", "UPGRADE"]
        else:
            sock_path = pathlib.Path(env_norm["XDG_RUNTIME_DIR"]) / "bananarchy-blackbox.sock"
            env_ctl = dict(env_norm)
            expected_cmd = "VERIFY"
            ctl_args = ["--ctl", "VERIFY"]

        if sock_path.exists():
            sock_path.unlink()

        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(str(sock_path))
        srv.listen(2)
        srv.settimeout(2.0)

        def accept_one() -> None:
            ready.set()
            conn, _ = srv.accept()
            with conn, conn.makefile('rb') as reader:
                conn.settimeout(3)
                data = reader.readline(256)
                received.append(data.decode("utf-8", errors="replace"))
                conn.sendall(b"OK\n")

        t = threading.Thread(target=accept_one, daemon=True)
        t.start()
        assert ready.wait(timeout=3), f'{sock_case} listener did not start'
        res = run_bb(bin_path, ctl_args, env_ctl)
        t.join(timeout=4.0)
        assert not t.is_alive(), f'{sock_case} listener did not finish'
        srv.close()
        assert res.returncode == 0, f"--ctl failed for {sock_case}: {res.stderr}"
        assert received == [f"{expected_cmd}\n"], f"{sock_case} got {received!r}"


def test_modemdial_blackbox(tmpdir: pathlib.Path) -> None:
    mock_bin = tmpdir / "bin"
    mock_bin.mkdir()
    ctl_log = tmpdir / "imsctl.log"
    fifo_path = tmpdir / "callscreen.fifo"
    os.mkfifo(fifo_path)

    # Mock bananarchy-imsctl
    mock_ctl = mock_bin / "bananarchy-imsctl"
    mock_ctl.write_text(
        f"""#!/bin/sh
printf '%s\\n' "$*" >> {str(ctl_log)!r}
printf 'OK ims:vowifi:101\\n'
exit 0
""",
        encoding="utf-8",
    )
    mock_ctl.chmod(0o755)

    # Minimal mock mmcli/jq/sxmo_* helpers so sxmo_modemdial.sh runs isolated
    (mock_bin / "sxmo_common.sh").write_text(
        "sxmo_log() { :; }\n",
        encoding="utf-8",
    )
    for tool_name, body in [
        ("mmcli", "#!/bin/sh\necho '/org/freedesktop/ModemManager1/Call/7'\n"),
        ("jq", "#!/bin/sh\nexit 0\n"),
        ("sxmo_hook_dial.sh", "#!/bin/sh\nexit 0\n"),
        ("sxmo_modemaudio.sh", "#!/bin/sh\nexit 0\n"),
        ("sxmo_hook_statusbar.sh", "#!/bin/sh\nexit 0\n"),
        ("sxmo_notify_user.sh", "#!/bin/sh\nexit 0\n"),
        ("sxmo_modemcall.sh", "#!/bin/sh\nexit 0\n"),
    ]:
        p = mock_bin / tool_name
        p.write_text(body, encoding="utf-8")
        p.chmod(0o755)

    state_env = tmpdir / "state.env"
    state_env.write_text("VOWIFI_REGISTERED=1\nVOLTE_REGISTERED=0\nNETWORK_4G_ONLY=0\n", encoding="utf-8")
    ims_conf = tmpdir / "ims.conf"
    ims_conf.write_text("wfc_preference=wifi_preferred\n", encoding="utf-8")
    xdg_rt = tmpdir / "xdg_dial"
    (xdg_rt / "sxmo_calls").mkdir(parents=True)

    # The dial script prepends the Sxmo hook directory to PATH. Put mocks
    # there so host ModemManager can never shadow the test doubles.
    cfg = tmpdir / "config"
    (cfg / "sxmo").mkdir(parents=True)
    (cfg / "sxmo" / "hooks").symlink_to(mock_bin, target_is_directory=True)
    env = {
        "XDG_CONFIG_HOME": str(cfg),
        "SXMO_LOGDIR": str(tmpdir / "modemlogs"),
        "PATH": f"{mock_bin}:{os.environ.get('PATH', '/usr/bin:/bin')}",
        "HOME": str(tmpdir),
        "XDG_RUNTIME_DIR": str(xdg_rt),
        "BANANARCHY_IMS_STATE_PATH": str(state_env),
        "BANANARCHY_IMS_CONF_PATH": str(ims_conf),
        "BANANARCHY_IMS_CTL": str(mock_ctl),
        "BANANARCHY_CALLSCREEN_FIFO": str(fifo_path),
    }

    def run_dial(args: list[str]) -> list[str]:
        fifo_lines: list[str] = []
        rfd = os.open(fifo_path, os.O_RDONLY | os.O_NONBLOCK)
        try:
            proc = subprocess.Popen(
                ["sh", str(MODEMDIAL), *args],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            deadline = time.monotonic() + 3.0
            buf = ""
            while proc.poll() is None and time.monotonic() < deadline:
                try:
                    chunk = os.read(rfd, 1024).decode("utf-8", errors="replace")
                    if chunk:
                        buf += chunk
                except BlockingIOError:
                    pass
                time.sleep(0.02)
            out, err = proc.communicate(timeout=2)
            try:
                while True:
                    chunk = os.read(rfd, 1024).decode("utf-8", errors="replace")
                    if not chunk:
                        break
                    buf += chunk
            except BlockingIOError:
                pass
            assert proc.returncode == 0, f"modemdial {args} failed ({proc.returncode}): {err} {out}"
            fifo_lines = [ln for ln in buf.splitlines() if ln.strip()]
            return fifo_lines
        finally:
            os.close(rfd)

    # Case 1: VoWiFi --blackbox uses call-dial-bb + OUTGOING_BB
    ctl_log.unlink(missing_ok=True)
    lines = run_dial(["--sim", "1", "--blackbox", "+15551234567"])
    assert ctl_log.is_file(), "mock bananarchy-imsctl was not invoked"
    ctl_calls = ctl_log.read_text(encoding="utf-8").splitlines()
    assert "call-dial-bb +15551234567" in ctl_calls, f"expected call-dial-bb, got {ctl_calls!r}"
    assert any(ln.startswith("OUTGOING_BB ") for ln in lines), f"expected OUTGOING_BB on FIFO, got {lines!r}"

    # Case 2: Emergency 112 with --blackbox MUST prioritize cellular CS and bypass Blackbox
    ctl_log.unlink(missing_ok=True)
    lines = run_dial(["--sim", "1", "--blackbox", "112"])
    assert not ctl_log.exists(), f"emergency 112 should prioritize cellular CS before VoWiFi: {ctl_log}"
    assert any(ln.startswith("OUTGOING ") and " 112 SIM1" in ln for ln in lines), f"expected plain OUTGOING 112, got {lines!r}"
    assert not any("OUTGOING_BB" in ln for ln in lines), f"emergency must not emit OUTGOING_BB: {lines!r}"

    # Case 3: Dual-SIM prompt without --sim emits PROMPT_SIM_BB when --blackbox is set
    sim_slots = pathlib.Path("/tmp/sxmo_sim_slots")
    prev_slots = sim_slots.read_text(encoding="utf-8") if sim_slots.exists() else None
    try:
        sim_slots.write_text("DUAL_SIM_ACTIVE=1\nPRIMARY_GW_SLOT=1\n", encoding="utf-8")
        lines = run_dial(["--blackbox", "+15559876543"])
        assert "PROMPT_SIM_BB +15559876543" in lines, f"expected PROMPT_SIM_BB, got {lines!r}"
    finally:
        if prev_slots is None:
            sim_slots.unlink(missing_ok=True)
        else:
            sim_slots.write_text(prev_slots, encoding="utf-8")


def test_static_invariants() -> None:
    assert_contains(
        CONF_PATH,
        [
            "mode=smart_auto",
            "max_gear=3",
            "wideband_t2c=1",
            "passive_rx=1",
            "auto_accept_peers=1",
            "remember_peers=1",
            "strict_mute_plain=1",
            "handshake_timeout_ms=5000",
            "link_lost_timeout_ms=4000",
        ],
    )
    assert_not_contains(CONF_PATH, ["2p", "2P"])
    assert_contains(
        DAEMONS / "bananarchy-imsctl.c",
        ["call-dial-bb", "blackbox", "DIAL_BB", "BLACKBOX"],
    )
    assert_contains(
        PLUGINS / "phone_data.h",
        ["forceBlackbox", "DIAL_BB", "PROMPT_SIM_BB", "OUTGOING_BB", "--blackbox", "isEmerg"],
    )
    assert_contains(
        PLUGINS / "dialer_plugin.cpp",
        [
            "DialerModal::Options",
            "isEmergencyDialNumber",
            "readBlackboxGlobalMode",
            "OPEN_BB",
            "BB CALL",
            "Options",
            "Emergency (Plaintext)",
        ],
    )
    assert_contains(
        PLUGINS / "callscreen_plugin.cpp",
        [
            "enum class BbUiState",
            "VERIFIED E2EE",
            "VERIFY PHRASE",
            "LINK LOST (MUTED)",
            "Blackbox Options",
            "resolveBlackboxSockPath",
            "stopCellularBlackboxDaemon",
            "startCellularBlackboxDaemon",
            "currentCoverBbTag",
            "BB:VERIFIED",
            "BB:SECURE",
            "BB:SYNC",
            "BB:LOST",
            "DIAL_BB",
            "PROMPT_SIM_BB",
            "OUTGOING_BB",
            'line.rfind("BLACKBOX "',
            "bbTotalChunks",
            "\\xE2\\x81\\xA6",
            "Recording decrypted local audio",
        ],
    )
    assert_not_contains(PLUGINS / "callscreen_plugin.cpp", ["G2P", "bb_gear_2p"])
    assert_contains(
        PLUGINS / "blackbox_plugin.cpp",
        [
            "Settings|Tools",
            "Call Mode",
            "Max Speed",
            "16 kHz Voice",
            "Passive Listen",
            "Auto-Accept",
            "Save Peers",
            "Strict Mute",
            "Audio Self-Test",
            "LAPSE v2.1 NEON",
            "Forget Peers",
            "neoui_draw_confirm_dialog",
            "--config-set",
            "--selftest",
            "--forget-peers",
            "\\xE2\\x81\\xA6",
            "\\xE2\\x81\\xA9",
        ],
    )
    assert_not_contains(PLUGINS / "blackbox_plugin.cpp", ["2p", "2P", "G2P"])
    assert_contains(
        ROOT / "src" / "sxmo-dmenu" / "dmenu.c",
        ["@plugin:blackbox", "xblackbox.pid"],
    )
    assert_not_contains(
        ROOT / "src" / "sxmo-dmenu" / "dmenu.c",
        [
            "@menu:blackbox",
            "@menu:blackbox_mode",
            "@menu:blackbox_gear",
            "Blackbox Security",
            "bb_wideband_t2c",
            "bb_forget_peers",
            "bb_gear_2p",
        ],
    )
    assert_contains(
        DAEMONS / "bananarchy-cover-idle.c",
        [
            "char call_bb[32];",
            "BB:VERIFIED",
            "BB VERIFIED",
            "BB:SECURE",
            "BLACKBOX E2EE",
            "BB:SYNC",
            "BB SECURING...",
            "BB:LOST",
            "BB LINK LOST",
            "parts[5]",
        ],
    )


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="test-blackbox-ui-") as td:
        tmpdir = pathlib.Path(td)
        bin_path = compile_host_blackboxd(tmpdir)
        test_config_and_socket_cli(bin_path, tmpdir)
        test_modemdial_blackbox(tmpdir)
    test_static_invariants()
    print("[ok] Blackbox UI, config CLI, modemdial routing, and cover invariants passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
