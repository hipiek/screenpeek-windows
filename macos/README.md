# Screen Peek for macOS — experimental preview

This is separate from the Windows build. It is for a Mac running a **local Codex** chat in the ChatGPT desktop app, not an ordinary hosted ChatGPT conversation. It uses macOS’s built-in screen-capture command; the main display is the default. If a named window is ambiguous or unavailable, no screenshot is taken. Capture is on demand only.

## Setup

1. Ask the Mac owner to review this source and approve installing it. Use Python 3.11+ and Apple Command Line Tools (xcrun and swiftc). If they’re missing, install them through their official installers only after approval. Run these commands locally on the Mac, not on a cloud computer.
2. From the macos directory, run `python3 screenpeek_mac.py install`. This compiles a small window lookup helper and adds only the Screen Peek MCP entry to Codex’s config. Other permissions stay intact. Do not use the optional `--approve-screenpeek-tools` unless the Mac owner explicitly wants prompt-free calls to these two tools.
3. Give the **ChatGPT desktop app / responsible local process** macOS Screen Recording permission in System Settings → Privacy & Security → Screen & System Audio Recording. Apple may require restarting the app after granting it. If macOS denies access, report the error; do not try to bypass the permission.
4. After the Mac owner explicitly opts in, run `python3 screenpeek_mac.py enable --confirm`. The feature stays off by default. The owner can stop it with `python3 screenpeek_mac.py disable` or by revoking macOS permission. This preview has no menu-bar switch.
5. Start a **fresh local Codex** chat. Ask it to check Screen Peek status without taking a screenshot. Expected when allowed: `PERMISSION_GRANTED`. With the Mac owner’s permission, verify one capture on a harmless window and then on the main display. Never mark the preview verified just because it compiled.

Only two MCP tools are registered: `screen_peek_status` (no input, no screenshot) and `screen_peek_capture` (optional `window` name). Images requested by Codex are returned to that chat. The helper uses no network listener and stores only a short-lived temporary image locally.

## Paste into a local Codex chat on the Mac

Read https://github.com/hipiek/screenpeek-windows/tree/macos-preview/macos and help me try the experimental Screen Peek Mac port on this Mac. Use the macos-preview branch, review the source, and ask me before installing or enabling capture. Preserve my other Codex settings. First verify that a fresh local chat sees the status and capture tools; call status without capturing anything. Help me grant Screen Recording permission through macOS if it’s missing. Only do a live screenshot test after I approve it, and report exactly which checks passed or failed.
