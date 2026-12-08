"""Install Screen Peek for local Windows Codex. Sharing stays off on fresh install."""
import argparse, hashlib, json, os, sys, tomllib, zipfile
from pathlib import Path

EXPECTED_SHA256 = "8c50fd18150a194f46472c76f612d6759853709bed3e7e7558ea6ba5b45be8fb"
ROOT = Path(__file__).resolve().parent
NAMES = ("screen_peek.py", "screen_peek_desktop_tray.py", "screen_peek_local.py", "screen_peek_mcp_local.py")

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release_zip", type=Path)
    parser.add_argument("--check", action="store_true", help="Verify the release and configuration without writing or running the tray.")
    parser.add_argument("--approve-screenpeek-tools", action="store_true", help="Skip per-call Codex approvals for the two Screen Peek tools only. Use with the PC owner's explicit approval.")
    args = parser.parse_args()
    if sys.platform != "win32" or sys.version_info < (3, 11):
        parser.error("Use Python 3.11 or newer on Windows x64.")
    with zipfile.ZipFile(args.release_zip) as z:
        allowed = {"ScreenPeekTray.exe", "ScreenPeekTray.sha256"}
        if len(z.infolist()) != 2 or set(z.namelist()) != allowed:
            parser.error("Unexpected release contents.")
        if z.getinfo("ScreenPeekTray.exe").file_size > 16 * 1024 * 1024 or z.getinfo("ScreenPeekTray.sha256").file_size > 128:
            parser.error("Unexpected release sizes.")
        exe = z.read("ScreenPeekTray.exe")
        shipped = z.read("ScreenPeekTray.sha256").decode("ascii").strip()
    if hashlib.sha256(exe).hexdigest() != EXPECTED_SHA256 or shipped != EXPECTED_SHA256:
        parser.error("The release checksum does not match this installer. Stop and check the release version.")
    p = Path(os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")) / "ScreenPeek"
    python = str(Path(sys.executable).resolve())
    cfg_dir = Path(os.environ.get("CODEX_HOME") or (Path.home() / ".codex"))
    cfg = cfg_dir / "config.toml"
    raw = cfg.read_bytes() if cfg.exists() else b""
    current = raw.decode("utf-8-sig")
    previous = tomllib.loads(current)
    mode = "approve" if args.approve_screenpeek_tools else "prompt"
    block = ("\n\n# Screen Peek: local Windows tray only\n[mcp_servers.screen_peek]\n"
             f"command = {json.dumps(python, ensure_ascii=False)}\n"
             f"args = [\"-B\", {json.dumps(str(p / 'screen_peek_mcp_local.py'), ensure_ascii=False)}]\n"
             "enabled_tools = [\"screen_peek_status\", \"screen_peek_capture\"]\n"
             f"default_tools_approval_mode = \"{mode}\"\n")
    target = tomllib.loads(block)["mcp_servers"]["screen_peek"]
    prior = previous.get("mcp_servers", {}).get("screen_peek")
    if prior is not None and prior != target:
        parser.error("A different Screen Peek MCP entry already exists; no settings were changed.")
    merged = current.rstrip() + block
    if prior is None:
        tomllib.loads(merged)
    files = {name: (ROOT / "src" / name).read_bytes() for name in NAMES}
    files.update({"ScreenPeekTray.exe": exe, "ScreenPeekTray.sha256": shipped.encode("ascii")})
    for n, data in files.items():
        dst = p / n
        if dst.exists() and dst.read_bytes() != data:
            parser.error(f"A different file exists at {dst}; refusing to overwrite.")
    print("Release signature check: executable SHA-256 matches the pinned checksum (not a Windows code signature).")
    print("Screen Peek tools: screen_peek_status and screen_peek_capture; approval mode:", mode)
    if args.check:
        print("Validation only. No files or settings changed.")
        return
    p.mkdir(parents=True, exist_ok=True)
    for n, data in files.items():
        dst = p / n
        if not dst.exists():
            with dst.open("xb") as f:
                f.write(data)
    if prior is None:
        cfg_dir.mkdir(parents=True, exist_ok=True)
        if cfg.exists():
            backup = cfg.with_name("config.toml.before-screenpeek")
            if not backup.exists():
                with backup.open("xb") as f:
                    f.write(raw)
        if (cfg.read_bytes() if cfg.exists() else b"") != raw:
            parser.error("Codex configuration changed while installing. Retry after closing its settings editor.")
        cfg.write_text(merged, encoding="utf-8")
    exe_path=p / "ScreenPeekTray.exe"
    print("Installed. Launch the tray only when ready:", exe_path)
    print("A fresh install shares nothing until you choose Enable sharing from the tray menu.")

if __name__ == "__main__":
    main()
