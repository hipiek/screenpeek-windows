# Screen Peek for Windows

**On a Mac?** The Windows release below will not run on macOS. Use the [Mac handoff](MACOS-HANDOFF.md) and [paste-ready Codex prompt](MACOS-PROMPT.md) to build and verify a local port on your own Mac.

Ask a local Codex chat for help with what you're working on. When visual context would help, it can request one frame of the active display or a named window. No background screenshots, network listener, or screenshot history. A full-display frame may include anything visible on that display. The tray's Disarm switch stops sharing.

## Install on Windows x64

- Use a Windows desktop with Python 3.11+ and **local Codex** in the ChatGPT desktop app. You don't need a custom ChatGPT web connector. A hosted Chat or Work session is not a substitute for the local Codex session.
- Get this repository and download `screenpeek-windows-x64.zip` from the [v0.1.0 release](https://github.com/hipiek/screenpeek-windows/releases/tag/v0.1.0). Keep it zipped. The executable is unsigned; inspect the source or build it yourself if you prefer. Never bypass a Windows security block.
- Run `python install.py PATH-TO-ZIP --check` to verify the archive and preview the config. It does not launch the tray or change any files.
- Once you've reviewed the package and approved installation, run `python install.py PATH-TO-ZIP`. It installs only Screen Peek and adds its own local MCP section, preserving other settings. The tray starts off.
- Only if you explicitly want no per-call Codex approvals for these two tools, add `--approve-screenpeek-tools` on the first install. This does not change general PowerShell approvals.
- Open the installed tray from the path the installer printed and right-click its notification-area icon. Choose **Enable sharing** when you're ready. Choose **Disarm** to turn it back off.
- Start a fresh local Codex chat and ask it to check Screen Peek status without a screenshot. It should report `TRAY_ON` after you enable it. If the tools don't appear, restart the desktop app once it's safe to do so.

## What a chat can call

- `screen_peek_status`: no arguments, no screenshot.
- `screen_peek_capture`: one image; omit `window` for the active display, or specify a single app name or window title. An unmatched name does not fall back to a display screenshot.

Windows receives a local capture request; the resulting image is sent to the Codex conversation that called the tool. The friend should not share a conversation containing private screen images.

## Build or test

The native code is in `native/`; the local Python clients are in `src/`. With the x64 Visual Studio C++ build tools and Windows SDK installed, run `native\build-tray.cmd` from the checkout. The prebuilt release and its pinned SHA-256 are one verifiable installation route. To test Python request handling without screen capture, run `python -m unittest discover -s src -p test_screen_peek_local.py`.
