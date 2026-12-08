"""Local Windows capture client and optional MCP stdio adapter. No network or image logs."""
import argparse
import base64
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import sys

NAME = "capture_selected_window"
DESKTOP_TOOL = 'capture_context_window'
PNG = b"\x89PNG\r\n\x1a\n"
MAX = 8 * 1024 * 1024
PROTOCOLS = {"2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"}
TOOL = {"name": NAME,
        "description": "Request exactly one fresh image of the window manually armed in the local Windows helper. Never changes the target or selection. Use only for the owner's current explicit request to look.",
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
        "annotations": {"readOnlyHint": True, "openWorldHint": False}}
TRAY_TOOL = {"name": DESKTOP_TOOL,
             "description": "Return one locally allowed desktop OneNote window, only for an explicit OneNote request or live study question that needs visible work. No other app, display or monitor.",
             "inputSchema": {"type": "object", "properties": {"app": {"type":"string","const":"OneNote"}}, "required": ["app"], "additionalProperties": False}}
ERRORS = {
    b"DISARMED": "No window is armed. Select the window in the visible helper and click Arm.",
    b"WINDOW_UNAVAILABLE": "The selected window is minimized, hidden, protected, or unavailable.",
    b"CAPTURE_UNAVAILABLE": "Windows did not return a usable frame of the selected window.",
    b"INVALID_REQUEST": "The helper rejected the capture request."
}


class CaptureError(Exception):
    pass


def winapi():
    k = c.WinDLL("kernel32", use_last_error=True)
    a = c.WinDLL("advapi32", use_last_error=True)

    def signature(dll, name, result, *params):
        fn = getattr(dll, name)
        fn.restype, fn.argtypes = result, params
        return fn

    def check(success):
        if not success:
            raise c.WinError(c.get_last_error())
        return success

    dwordp, handlep = c.POINTER(w.DWORD), c.POINTER(w.HANDLE)
    pointer, pointerp = c.c_void_p, c.POINTER(c.c_void_p)
    get_process = signature(k, "GetCurrentProcess", w.HANDLE)
    get_pid = signature(k, "GetCurrentProcessId", w.DWORD)
    get_session = signature(k, "ProcessIdToSessionId", w.BOOL, w.DWORD, dwordp)
    get_token = signature(a, "OpenProcessToken", w.BOOL, w.HANDLE, w.DWORD, handlep)
    get_info = signature(a, "GetTokenInformation", w.BOOL, w.HANDLE, w.DWORD, pointer, w.DWORD, dwordp)
    sid_string = signature(a, "ConvertSidToStringSidW", w.BOOL, pointer, pointerp)
    close = signature(k, "CloseHandle", w.BOOL, w.HANDLE)
    free = signature(k, "LocalFree", w.HLOCAL, w.HLOCAL)
    call = signature(k, "CallNamedPipeW", w.BOOL, w.LPCWSTR, pointer, w.DWORD, pointer, w.DWORD, dwordp, w.DWORD)

    token, size, session = w.HANDLE(), w.DWORD(), w.DWORD()
    check(get_session(get_pid(), c.byref(session)))
    if session.value == 0:
        raise CaptureError("The caller must run in the signed-in Windows desktop session.")
    check(get_token(get_process(), 8, c.byref(token)))  # TOKEN_QUERY
    try:
        get_info(token, 1, None, 0, c.byref(size))  # TokenUser
        if not size.value:
            raise CaptureError("Cannot identify the local Windows session.")
        buf = c.create_string_buffer(size.value)
        check(get_info(token, 1, buf, size, c.byref(size)))
        p = c.c_void_p()
        check(sid_string(c.cast(buf, pointerp)[0], c.byref(p)))
        try:
            sid = c.wstring_at(p)
        finally:
            free(p)
    finally:
        close(token)
    return call, rf"\\.\pipe\DotScreenPeek-v1-{sid}-{session.value}"


def capture_selected_window(command=b"CAPTURE"):
    if os.name != "nt":
        raise CaptureError("The capture helper runs on a Windows desktop.")
    reply = c.create_string_buffer(MAX)
    read = w.DWORD()
    try:
        call, pipe = winapi()
        if not call(pipe, command, len(command), reply, MAX, c.byref(read), 2500):
            raise CaptureError("Cannot reach the helper in this Windows session. Open ScreenPeek.exe, or try again if it is busy.")
    except OSError as exc:
        raise CaptureError("Cannot access the helper in this Windows session.") from exc
    payload = reply.raw[:read.value]
    if not payload.startswith(PNG):
        raise CaptureError(ERRORS.get(payload, "The helper did not return a usable image."))
    return payload


def desktop_tray_capture():
    from screen_peek_desktop_tray import TrayError, capture_one_note
    try:
        _, pipe = winapi()
        return capture_one_note(pipe)
    except (TrayError, OSError, AttributeError) as error:
        raise CaptureError(str(error)) from error


def receive(request, state, capture=capture_selected_window, tray=desktop_tray_capture):
    """Process one MCP request; never use any caller input for capture targeting."""
    if not isinstance(request, dict) or request.get("jsonrpc") != "2.0" or not isinstance(request.get("method"), str):
        return {"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "Invalid Request"}}
    request_id = request.get("id")
    if isinstance(request_id, bool) or ("id" in request and not isinstance(request_id, (str, int))):
        return {"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "Invalid Request"}}
    method, params = request["method"], request.get("params", {})
    if "id" not in request:
        if method == "notifications/initialized" and state.get("initializing"):
            state["initialized"] = True
        return None

    response = {"jsonrpc": "2.0", "id": request_id}

    def error(code, message):
        return {**response, "error": {"code": code, "message": message}}

    if not isinstance(params, dict):
        return error(-32602, "Invalid parameters")
    if method == "initialize":
        version = params.get("protocolVersion")
        if not isinstance(version, str) or state.get("initializing"):
            return error(-32602, "Check initialization parameters and start a new client session if needed")
        state["initializing"] = True
        result = {"protocolVersion": version if version in PROTOCOLS else "2025-11-25",
                  "capabilities": {"tools": {}},
                  "serverInfo": {"name": "dot-screen-peek", "version": "0.4.0"},
                  "instructions": "Desktop tray provides OneNote only. One capture per explicit OneNote request or live study turn needing visible OneNote work. No display capture or background monitoring."}
    elif method == "ping":
        result = {}
    elif not state.get("initialized"):
        return error(-32000, "Initialize the server first")
    elif method == "tools/list":
        result = {"tools": [TOOL, TRAY_TOOL]}
    elif method == "tools/call" and params.get("name") == DESKTOP_TOOL:
        if set(params) - {"name", "arguments", "_meta"} or params.get("arguments") != {"app":"OneNote"}:
            return error(-32602, "The desktop tray only accepts app: OneNote.")
        try:
            data=tray()
            if not isinstance(data,bytes) or not data.startswith(PNG) or len(data)>MAX:
                raise CaptureError("The tray returned no usable frame.")
            result={"content":[{"type":"text","text":"Captured target: OneNote"},
                               {"type":"image","mimeType":"image/png","data":base64.b64encode(data).decode("ascii")}]}
        except CaptureError as exc:
            result={"isError":True,"content":[{"type":"text","text":str(exc)}]}
    elif method == "tools/call":
        if set(params) - {"name", "arguments", "_meta"} or params.get("name") != NAME or params.get("arguments", {}) != {}:
            return error(-32602, "Only capture_selected_window with no arguments is supported")
        try:
            data = capture()
            if not isinstance(data, bytes) or not data.startswith(PNG) or len(data) > MAX:
                raise CaptureError("The helper did not return a usable PNG.")
            result = {"content": [{"type": "image", "data": base64.b64encode(data).decode("ascii"), "mimeType": "image/png"}]}
        except CaptureError as exc:
            result = {"isError": True, "content": [{"type": "text", "text": str(exc)}]}
    else:
        return error(-32601, "Method not found")
    return {**response, "result": result}


def serve(reader, writer):
    state = {}
    while True:
        line = reader.readline(65_537)
        if not line:
            return
        if len(line) > 65_536:
            return  # Refuse oversized messages and terminate rather than resynchronize to arbitrary data.
        try:
            req = json.loads(line)
            response = receive(req, state)
        except (json.JSONDecodeError, UnicodeDecodeError, RecursionError):
            response = {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Parse error"}}
        if response is not None:
            writer.write(json.dumps(response, separators=(",", ":")).encode("utf-8") + b"\n")
            writer.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("mcp", help="serve a local stdio MCP client")
    sub.add_parser("tray-start", help="open the one-click desktop consent prompt; no capture")
    sub.add_parser("tray-status", help="check desktop tray permission state; no capture")
    shot = sub.add_parser("capture", help="request one frame of the locally armed window")
    tray_shot=sub.add_parser("tray-capture", help="request exactly one allowed OneNote frame")
    tray_shot.add_argument("--app",required=True,choices=["OneNote"])
    for picker in (shot,tray_shot):
        out=picker.add_mutually_exclusive_group(required=True)
        out.add_argument("--stdout",action="store_true",help="emit binary PNG to the invoking program")
        out.add_argument("--output",type=Path,help="write one new PNG; never overwrite an existing file")
    args = parser.parse_args()
    if args.action == "mcp":
        serve(sys.stdin.buffer, sys.stdout.buffer)
        return 0
    if args.action in ("tray-start","tray-status"):
        from screen_peek_desktop_tray import TrayError, status_or_start
        try:
            _,pipe=winapi()
            print(status_or_start(pipe,args.action=="tray-start"))
            return 0
        except (TrayError,CaptureError,OSError,AttributeError) as exc:
            print(f"Screen Peek: {exc}",file=sys.stderr)
            return 1
    try:
        if args.stdout and sys.stdout.isatty():
            raise CaptureError("Refusing to print binary pixels to a terminal. Use a program or an explicit PNG path.")
        if args.output:
            if args.output.suffix.lower() != ".png" or args.output.exists():
                raise CaptureError("Choose a new path ending in .png.")
        frame = desktop_tray_capture() if args.action=='tray-capture' else capture_selected_window()
        if args.output:
            with args.output.open("xb") as target:
                target.write(frame)
        else:
            sys.stdout.buffer.write(frame)
            sys.stdout.buffer.flush()
        return 0
    except (CaptureError, OSError) as exc:
        print(f"Screen Peek: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
