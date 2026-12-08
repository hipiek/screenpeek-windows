"""OneNote-only desktop tray transport. All permissions live in the visible Windows tray."""
import ctypes as c
from ctypes import wintypes as w
import hashlib
import os
from pathlib import Path
import subprocess
import time

PNG = b"\x89PNG\r\n\x1a\n"
MISSING, BUSY = 2, 231
BACKOFF = (0.025, 0.050, 0.100, 0.175, 0.250, 0.250, 0.100)
MAX = 8 * 1024 * 1024
ROOT = Path(__file__).resolve().parent


class TrayError(Exception):
    pass


class NotConnected(Exception):
    """Raised only by CreateFile before any command can be transmitted."""


def verify_file():
    target = ROOT / "ScreenPeekTray.exe"
    if target.resolve() != target or target.is_symlink():
        raise TrayError("Tray executable path could not be verified.")
    try:
        digest = hashlib.sha256(target.read_bytes()).hexdigest()
        expected = (ROOT / "ScreenPeekTray.sha256").read_text(encoding="ascii").strip()
    except (OSError, UnicodeError) as error:
        raise TrayError("The verified Screen Peek Tray build could not be found.") from error
    if expected != digest:
        raise TrayError("The Screen Peek Tray build did not match its local verification hash.")
    return target


class Overlapped(c.Structure):
    _fields_ = [("internal", c.c_size_t), ("internal_high", c.c_size_t),
                ("offset", w.DWORD), ("offset_high", w.DWORD), ("event", w.HANDLE)]


class WindowsIO:
    def __init__(self):
        if os.name!="nt":
            raise TrayError("Screen Peek runs in the signed-in Windows desktop session.")
        self.lib = c.WinDLL("kernel32", use_last_error=True)
        p, d, ov = c.c_void_p, c.POINTER(w.DWORD), c.POINTER(Overlapped)
        self.create = self.bind("CreateFileW",w.HANDLE,w.LPCWSTR,w.DWORD,w.DWORD,p,w.DWORD,w.DWORD,w.HANDLE)
        self.close = self.bind("CloseHandle",w.BOOL,w.HANDLE)
        self.pid = self.bind("GetNamedPipeServerProcessId",w.BOOL,w.HANDLE,d)
        self.mode = self.bind("SetNamedPipeHandleState",w.BOOL,w.HANDLE,d,d,d)
        self.event = self.bind("CreateEventW",w.HANDLE,p,w.BOOL,w.BOOL,w.LPCWSTR)
        self.wait = self.bind("WaitForSingleObject",w.DWORD,w.HANDLE,w.DWORD)
        self.transact = self.bind("TransactNamedPipe",w.BOOL,w.HANDLE,p,w.DWORD,p,w.DWORD,d,ov)
        self.overlapped_result = self.bind("GetOverlappedResult",w.BOOL,w.HANDLE,ov,d,w.BOOL)
        self.cancel = self.bind("CancelIoEx",w.BOOL,w.HANDLE,ov)
        self.open_process = self.bind("OpenProcess",w.HANDLE,w.DWORD,w.BOOL,w.DWORD)
        self.image_path = self.bind("QueryFullProcessImageNameW",w.BOOL,w.HANDLE,w.DWORD,w.LPWSTR,d)

    def bind(self, name, out, *args):
        f=getattr(self.lib,name)
        f.restype, f.argtypes=out,args
        return f

    def verified(self,pid):
        h=self.open_process(0x1000,False,pid)
        if not h:
            return False
        try:
            buf=c.create_unicode_buffer(32768)
            n=w.DWORD(len(buf))
            return (self.image_path(h,0,buf,c.byref(n)) and
                    Path(buf.value).resolve()==verify_file())
        finally:
            self.close(h)

    def exchange(self, name, command, seconds, maximum):
        # Overlapped I/O. SECURITY_IDENTIFICATION doesn't permit impersonation.
        h = self.create(name,0xC0000000,0,None,3,0x40110000,None)
        if h == c.c_void_p(-1).value:
            err = c.get_last_error()
            if err in (MISSING,BUSY):
                raise NotConnected(err)
            raise TrayError(f"Could not connect to the local tray (Windows error {err}); nothing was sent.")
        event=None
        try:
            pid=w.DWORD()
            if not self.pid(h,c.byref(pid)) or not self.verified(pid.value):
                raise TrayError("The connected tray could not be verified; nothing was sent.")
            message=w.DWORD(2)
            if not self.mode(h,c.byref(message),None,None):
                raise TrayError("The verified tray connection could not be configured; nothing was sent.")
            event=self.event(None,True,False,None)
            if not event:
                raise TrayError("Could not prepare a local response; nothing was sent.")
            ov=Overlapped(event=event)
            count=w.DWORD()
            buffer=c.create_string_buffer(maximum)
            send=c.create_string_buffer(command)
            finished=self.transact(h,send,len(command),buffer,maximum,c.byref(count),c.byref(ov))
            if not finished and c.get_last_error()==997:
                if self.wait(event,max(1,int(seconds*1000)))!=0:
                    self.cancel(h,c.byref(ov))
                    self.overlapped_result(h,c.byref(ov),c.byref(count),True)
                    raise TrayError("The tray timed out after the request began. It was not retried.")
                finished=self.overlapped_result(h,c.byref(ov),c.byref(count),False)
            if not finished:
                raise TrayError(f"The tray did not complete one response (Windows error {c.get_last_error()}); it was not retried.")
            return c.string_at(buffer,count.value)
        finally:
            if event:
                self.close(event)
            self.close(h)


def exchange_once(io, pipe, cmd, seconds, maximum, sleep=time.sleep):
    for delay in (*BACKOFF,None):
        try:
            return io.exchange(pipe,cmd,seconds,maximum)
        except NotConnected as exc:
            # Retry only an OS-verified 231 before the first possible send.
            if exc.args!=(BUSY,) or delay is None:
                raise
            sleep(delay)


def pipe_name(base):
    name=base.replace("DotScreenPeek-v1-","DotScreenPeek-tray-v1-",1)
    if name==base:
        raise TrayError("Could not identify the local desktop tray endpoint.")
    return name


def status(io,pipe,sleep=time.sleep):
    s=exchange_once(io,pipe,b"STATUS",1.5,64,sleep)
    if s not in (b"TRAY_OFF",b"TRAY_ONENOTE",b"TRAY_LOCKED"):
        raise TrayError("The Screen Peek Tray did not return a trusted permission state.")
    return s


def launch():
    target=verify_file()
    return subprocess.Popen([str(target),"--tray"],cwd=ROOT,close_fds=True,
                            stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)


def status_or_start(base, start=False):
    io,pipe=WindowsIO(),pipe_name(base)
    try:
        return status(io,pipe).decode("ascii")
    except NotConnected as exc:
        if exc.args!=(MISSING,):
            raise TrayError("The tray stayed busy; no capture was requested.") from exc
        if start:
            launch()
            return "TRAY_PROMPT_REQUESTED"
        return "TRAY_NOT_RUNNING"


def capture_one_note(base, *, now=time.monotonic, sleep=time.sleep):
    io,pipe=WindowsIO(),pipe_name(base)
    try:
        try:
            allowed=status(io,pipe,sleep)
        except NotConnected as err:
            if err.args!=(MISSING,):
                raise
            child=launch()
            allowed=b"TRAY_OFF"
            deadline=now()+30
            while now()<deadline:
                if child.poll() is not None:
                    raise TrayError("The local OneNote permission prompt was closed. No image was requested.")
                try:
                    allowed=status(io,pipe,sleep)
                    if allowed!=b"TRAY_OFF":
                        break
                except NotConnected:
                    pass
                sleep(min(0.35,max(0,deadline-now())))
        if allowed==b"TRAY_LOCKED":
            raise TrayError("Windows is locked. No image was requested.")
        if allowed!=b"TRAY_ONENOTE":
            raise TrayError("OneNote is off. Use the local Allow button or the Screen Peek tray menu.")
        data=exchange_once(io,pipe,b"APP OneNote",6,MAX,sleep)
    except NotConnected as exc:
        if exc.args==(BUSY,):
            raise TrayError("The tray stayed busy before the capture command could be sent. Nothing was sent.") from exc
        raise TrayError("The tray closed before the capture request could be sent.") from exc
    if data==b"DISARMED":
        raise TrayError("There is no unique visible OneNote window, or the local permission was revoked.")
    if data in (b"CONTEXT_OFF",b"TRAY_LOCKED"):
        raise TrayError("Screen Peek was disarmed or Windows locked before capture.")
    if not data.startswith(PNG) or len(data)>MAX:
        raise TrayError("OneNote did not return a usable frame. No other target was used.")
    return data
