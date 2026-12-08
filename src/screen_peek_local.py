"""On-demand Screen Peek CLI for local Codex. No network or scheduled capture."""
import argparse
from pathlib import Path
import sys
import time
from screen_peek import winapi, CaptureError
from screen_peek_desktop_tray import (
    WindowsIO, exchange_once, pipe_name, launch, NotConnected, TrayError,
    MISSING, MAX, PNG,
)

def command(window=None):
    if window is None:
        return b"DISPLAY"
    if not window or len(window) > 128 or window != window.strip() or any(ord(c) < 32 or ord(c) == 127 for c in window):
        raise TrayError("Enter one app name or window title.")
    return b"APP " + window.encode("utf-8")

def read_status(io, address):
    try:
        data = exchange_once(io, address, b"STATUS", 1.5, 64)
    except NotConnected as e:
        if e.args == (MISSING,):
            return b"TRAY_NOT_RUNNING"
        raise
    if data not in (b"TRAY_ON", b"TRAY_OFF", b"TRAY_LOCKED"):
        raise TrayError("The running tray does not support this Screen Peek version.")
    return data

def ready(io, address, start=False):
    state = read_status(io, address)
    if state == b"TRAY_NOT_RUNNING" and start:
        launch()
        until = time.monotonic() + 5
        while state == b"TRAY_NOT_RUNNING" and time.monotonic() < until:
            time.sleep(.15)
            state = read_status(io, address)
    return state

def grab(io, address, cmd, start=False):
    state = ready(io, address, start)
    if state != b"TRAY_ON":
        raise TrayError({
            b"TRAY_OFF":"Sharing is off. Use Enable sharing in the Screen Peek tray if you want it on.",
            b"TRAY_LOCKED":"Windows is locked. No screenshot was taken.",
        }.get(state,"The Screen Peek tray did not start."))
    data = exchange_once(io, address, cmd, 6, MAX)
    if data in (b"CONTEXT_OFF", b"TRAY_LOCKED"):
        raise TrayError("Screen Peek was turned off or Windows locked before capture.")
    if data == b"DISARMED":
        raise TrayError("No unique eligible target was available, or sharing stopped. No other target was used.")
    if not data.startswith(PNG):
        raise TrayError("Windows did not return a usable image.")
    return data

def main():
    p = argparse.ArgumentParser(description=__doc__)
    s = p.add_subparsers(dest="action",required=True)
    s.add_parser("status",help="Check the tray without requesting a screenshot.")
    s.add_parser("start",help="Start the tray without requesting a screenshot.")
    c = s.add_parser("capture",help="Capture one frame. Default: full active display.")
    c.add_argument("--window",help="Capture one uniquely matched app or window title instead.")
    c.add_argument("--output",type=Path,required=True,help="Save to a new PNG path.")
    a = p.parse_args()
    try:
        io, address = WindowsIO(), pipe_name(winapi()[1])
        if a.action != "capture":
            print(ready(io,address,a.action=="start").decode("ascii"))
            return 0
        if a.output.suffix.lower() != ".png" or a.output.exists():
            raise TrayError("Choose a new path ending in .png.")
        data = grab(io,address,command(a.window),start=True)
        with a.output.open("xb") as f:
            f.write(data)
        print(a.output)
        return 0
    except (TrayError, CaptureError, NotConnected, OSError, UnicodeError) as e:
        print(f"Screen Peek: {e}",file=sys.stderr)
        return 1

if __name__ == "__main__":
    sys.exit(main())
