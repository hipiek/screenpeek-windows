bool tray_can_release();
#define SCREENPEEK_RELEASE_GUARD() tray_can_release()
#define wWinMain manual_entry_for_tray
#include "ScreenPeek.cpp"
#undef wWinMain
#include <shellapi.h>
#include <string_view>

namespace tray {
constexpr UINT notify=WM_APP+66;
constexpr UINT allowId=650, cancelId=651, openId=652, disarmId=653, exitId=654;
const wchar_t cls[]=L"DotScreenPeek.DesktopTray.v1";
UINT taskbarRestart{};
std::atomic<bool> enabled{false};
bool iconReady{};
HWND allowCtl{}, noteCtl{};
std::thread listener;

enum class Command { Invalid, Status, Display, Window };
struct Request { Command kind; std::wstring target; };
Request parse(std::string_view s) {
    if (s=="STATUS") return {Command::Status,{}};
    if (s=="DISPLAY") return {Command::Display,{}};
    if (s.size()<5 || s.size()>516 || s.substr(0,4)!="APP ") return {Command::Invalid,{}};
    s.remove_prefix(4);
    if (s.front()==' ' || s.back()==' ') return {Command::Invalid,{}};
    for (unsigned char c : s) if (c<32 || c==127) return {Command::Invalid,{}};
    const int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),static_cast<int>(s.size()),nullptr,0);
    if (n<=0 || n>128) return {Command::Invalid,{}};
    std::wstring value(static_cast<size_t>(n),L'\0');
    if (MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),static_cast<int>(s.size()),value.data(),n)!=n)
        return {Command::Invalid,{}};
    return {Command::Window,std::move(value)};
}
std::mutex requestMutex;
Request nextRequest{Command::Invalid,{}};

std::wstring permission_path() {
    wchar_t module[32768]{};
    const auto n=GetModuleFileNameW(nullptr,module,static_cast<DWORD>(std::size(module)));
    if (!n || n>=std::size(module)) return {};
    auto slash=wcsrchr(module,L'\\');
    if (!slash) return {};
    return std::wstring(module,slash+1)+L"ScreenPeek.local-access";
}
bool saved_enabled() {
    auto path=permission_path();
    if (path.empty()) return false;
    Handle h{CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    if (h.h==INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h.h,&info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))) return false;
    char content[3]{};
    DWORD got{};
    return ReadFile(h.h,content,sizeof content,&got,nullptr) && got==2 && content[0]=='o' && content[1]=='n';
}
bool save_enabled(bool on) {
    auto path=permission_path();
    if (path.empty()) return false;
    Handle h{CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,
                         FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    if (h.h==INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h.h,&info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))) return false;
    DWORD wrote{};
    return WriteFile(h.h,on ? "on" : "no",2,&wrote,nullptr) && wrote==2 && SetEndOfFile(h.h);
}
bool unlocked() {
    auto h=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if (!h) return false;
    wchar_t value[64]{};
    const bool ok=GetUserObjectInformationW(h,UOI_NAME,value,sizeof value,nullptr) &&
        _wcsicmp(value,L"Default")==0;
    CloseDesktop(h);
    return ok;
}
std::wstring process_name(DWORD pid) {
    if (!pid) return {};
    Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid)};
    if (!process.h) return {};
    wchar_t path[32768]{};
    DWORD n=static_cast<DWORD>(std::size(path));
    if (!QueryFullProcessImageNameW(process.h,0,path,&n)) return {};
    auto file=wcsrchr(path,L'\\');
    if (!file) return {};
    std::wstring result(file+1);
    if (result.size()>4 && _wcsicmp(result.c_str()+result.size()-4,L".exe")==0) result.resize(result.size()-4);
    return result;
}
bool equal_i(std::wstring const& a,std::wstring const& b) {
    return CompareStringOrdinal(a.data(),static_cast<int>(a.size()),b.data(),static_cast<int>(b.size()),TRUE)==CSTR_EQUAL;
}
bool contains_i(std::wstring const& a,std::wstring const& b) {
    if (b.size()>a.size()) return false;
    for (size_t i=0;i+b.size()<=a.size();++i)
        if (CompareStringOrdinal(a.data()+i,static_cast<int>(b.size()),b.data(),static_cast<int>(b.size()),TRUE)==CSTR_EQUAL)
            return true;
    return false;
}
HWND select_window(std::wstring const& name) {
    struct State { std::wstring const& name; HWND hwnd{}; unsigned count{}; int rank{}; } target{name};
    EnumWindows([](HWND hwnd, LPARAM raw)->BOOL {
        if (!usable_window(hwnd) || GetWindow(hwnd,GW_OWNER)!=nullptr) return TRUE;
        DWORD id{};
        if (!GetWindowThreadProcessId(hwnd,&id)) return TRUE;
        auto& s=*reinterpret_cast<State*>(raw);
        auto app=process_name(id);
        auto title=window_title(hwnd);
        if (title.empty()) return TRUE;
        if ((equal_i(app,L"ChatGPT") || contains_i(title,L"ChatGPT")) &&
            !contains_i(s.name,L"ChatGPT")) return TRUE;
        const int rank=equal_i(title,s.name)?3:equal_i(app,s.name)?2:contains_i(title,s.name)?1:0;
        if (rank>s.rank) { s.rank=rank; s.hwnd=hwnd; s.count=1; }
        else if (rank && rank==s.rank) ++s.count;
        return TRUE;
    },reinterpret_cast<LPARAM>(&target));
    return target.count==1 ? target.hwnd : nullptr;
}
std::shared_ptr<Arm> active_display() {
    auto monitor=MonitorFromWindow(GetForegroundWindow(),MONITOR_DEFAULTTOPRIMARY);
    if (!monitor) return {};
    auto factory=get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    check_hresult(factory->CreateForMonitor(monitor,guid_of<IGraphicsCaptureItem>(),put_abi(item)));
    auto a=std::make_shared<Arm>();
    a->monitor=monitor; a->title=L"Display"; a->item=item;
    a->revoker=item.Closed(auto_revoke,[flag=a->closed](auto const&,auto const&) { *flag=true; });
    return valid(a)?a:nullptr;
}
void clear_target() {
    std::lock_guard lock(armMutex);
    if (selection) selection->closed->store(true);
    selection.reset();
}
void disarm() { enabled=false; clear_target(); }
const char* status_for(bool hint) {
    if (!enabled) return "TRAY_OFF";
    return hint ? "TRAY_ON" : "TRAY_LOCKED";
}
NOTIFYICONDATAW icon_spec(HWND h) {
    NOTIFYICONDATAW i{};
    i.cbSize=sizeof i; i.hWnd=h; i.uID=1; i.uFlags=NIF_ICON|NIF_MESSAGE|NIF_TIP|NIF_SHOWTIP; i.uCallbackMessage=notify;
    i.hIcon=LoadIconW(nullptr,enabled ? IDI_INFORMATION : IDI_APPLICATION);
    wcscpy_s(i.szTip,enabled ? L"Screen Peek - Sharing on" : L"Screen Peek - Off");
    return i;
}
bool add_icon(HWND h) {
    auto i=icon_spec(h);
    if (!Shell_NotifyIconW(NIM_ADD,&i)) return false;
    i.uVersion=NOTIFYICON_VERSION_4;
    if (Shell_NotifyIconW(NIM_SETVERSION,&i)) return true;
    Shell_NotifyIconW(NIM_DELETE,&i);
    return false;
}
void update_icon(HWND h) {
    if (!iconReady) return;
    auto i=icon_spec(h);
    if (!Shell_NotifyIconW(NIM_MODIFY,&i)) {
        iconReady=false; disarm();
    }
}
void show_menu(HWND hwnd) {
    auto menu=CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu,MF_STRING | (enabled ? MF_GRAYED : MF_ENABLED),openId,L"Enable sharing");
    AppendMenuW(menu,MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED),disarmId,L"Disarm");
    AppendMenuW(menu,MF_STRING,exitId,L"Exit Screen Peek");
    POINT p{}; GetCursorPos(&p); SetForegroundWindow(hwnd);
    UINT reply=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,hwnd,nullptr);
    DestroyMenu(menu);
    if (reply==openId && !enabled && listening && save_enabled(true)) { enabled=true; update_icon(hwnd); }
    else if (reply==disarmId) { disarm(); if (!save_enabled(false)) MessageBoxW(hwnd,L"Sharing is off for this session, but the saved setting could not be updated.",L"Screen Peek",MB_OK|MB_ICONWARNING); update_icon(hwnd); }
    else if (reply==exitId) { disarm(); save_enabled(false); DestroyWindow(hwnd); }
    if (IsWindow(hwnd)) PostMessageW(hwnd,WM_NULL,0,0);
}
LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (taskbarRestart && msg==taskbarRestart) {
        iconReady=add_icon(hwnd);
        if (!iconReady) disarm();
        return 0;
    }
    switch(msg) {
    case WM_CREATE:
        panel=hwnd;
        return 0;
    case notify:
        if (LOWORD(l)==WM_CONTEXTMENU || LOWORD(l)==NIN_SELECT || LOWORD(l)==NIN_KEYSELECT) show_menu(hwnd);
        return 0;
    case CaptureRequestMessage:
        clear_target();
        if (enabled && unlocked()) {
            Request req{Command::Invalid,{}};
            { std::lock_guard lock(requestMutex); req=std::move(nextRequest); nextRequest={Command::Invalid,{}}; }
            try {
                auto a=req.kind==Command::Display ? active_display() :
                    req.kind==Command::Window ? make_arm(select_window(req.target)) : nullptr;
                if (a) { std::lock_guard lock(armMutex); selection=std::move(a); }
            } catch (...) { }
        }
        complete_capture_on_ui(hwnd); return 0;
    case FailedListener:
        listening=false; disarm(); update_icon(hwnd); return 0;
    case WM_QUERYENDSESSION: disarm(); return TRUE;
    case WM_DESTROY:
        stop=true; disarm();
        if (iconReady) { auto i=icon_spec(hwnd); Shell_NotifyIconW(NIM_DELETE,&i); }
        if (stopEvent) SetEvent(stopEvent);
        PostQuitMessage(0); return 0;
    default: return DefWindowProcW(hwnd,msg,w,l);
    }
}
void server(HWND hwnd,HANDLE raw,DWORD userSession) {
    Handle pipe{raw};
    while (!stop) {
        Handle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        if (!event.h) break;
        OVERLAPPED op{}; op.hEvent=event.h;
        DWORD n{};
        bool ok=ConnectNamedPipe(pipe.h,&op)!=FALSE;
        if (!ok) {
            const auto error=GetLastError();
            ok=error==ERROR_PIPE_CONNECTED || (error==ERROR_IO_PENDING && finish_io(pipe.h,op,n,INFINITE));
        }
        if (!ok) break;
        ULONG clientSession{};
        if (GetNamedPipeClientSessionId(pipe.h,&clientSession) && clientSession==userSession) {
            ResetEvent(event.h);
            OVERLAPPED input{}; input.hEvent=event.h;
            n=0;
            char command[517]{};
            ok=ReadFile(pipe.h,command,sizeof command,&n,&input)!=FALSE;
            if (!ok && GetLastError()==ERROR_IO_PENDING) ok=finish_io(pipe.h,input,n,2000);
            if (ok && !stop) {
                auto c=parse(std::string_view(command,n));
                const char* error="INVALID_REQUEST";
                if (c.kind==Command::Status) error=status_for(unlocked());
                else if(c.kind==Command::Display || c.kind==Command::Window) {
                    if (!enabled) error="CONTEXT_OFF";
                    else if (!unlocked()) error="TRAY_LOCKED";
                    else {
                        { std::lock_guard lock(requestMutex); nextRequest=std::move(c); }
                        respond_to_capture(hwnd,pipe.h,false); error=nullptr;
                    }
                }
                if (error) answer(pipe.h,error,strlen(error));
            }
        }
        DisconnectNamedPipe(pipe.h);
    }
    if (!stop) PostMessageW(hwnd,FailedListener,0,0);
}
bool start_listener(HWND h) {
    const auto sid=current_sid();
    DWORD id{};
    if (sid.empty() || !ProcessIdToSessionId(GetCurrentProcessId(),&id) || !id) return false;
    const auto name=L"\\\\.\\pipe\\DotScreenPeek-tray-v1-"+sid+L"-"+std::to_wstring(id);
    const auto dacl=L"D:P(A;;GA;;;"+sid+L")";
    PSECURITY_DESCRIPTOR sd{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(dacl.c_str(),SDDL_REVISION_1,&sd,nullptr)) return false;
    LocalMem release{sd};
    SECURITY_ATTRIBUTES sa{sizeof sa,sd,FALSE};
    auto pipe=CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,65536,64,3000,&sa);
    if (pipe==INVALID_HANDLE_VALUE) return false;
    try { listener=std::thread(server,h,pipe,id); } catch (...) { CloseHandle(pipe); return false; }
    return true;
}
int test() {
    if (enabled || parse("STATUS").kind!=Command::Status || parse("DISPLAY").kind!=Command::Display ||
        parse("APP OneNote").target!=L"OneNote" || parse("APP Notepad").kind!=Command::Window ||
        parse("APP OneNote\nDISPLAY").kind!=Command::Invalid || parse("APP  ").kind!=Command::Invalid ||
        parse("APP \xff").kind!=Command::Invalid) return 11;
    if (std::string_view(status_for(true))!="TRAY_OFF") return 12;
    enabled=true;
    if (std::string_view(status_for(true))!="TRAY_ON" ||
        std::string_view(status_for(false))!="TRAY_LOCKED") return 13;
    disarm();
    return enabled ? 14 : 0; // no actual windows, pipes, or captures were started
}
}
bool tray_can_release() { return tray::enabled && tray::unlocked(); }

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR cmd,int) {
    using namespace tray;
    const std::wstring arg(cmd);
    if (arg==L"--test-policy") return test();
    if (!arg.empty() && arg!=L"--tray") return 2;
    try {
        init_apartment(apartment_type::single_threaded);
        if (!GraphicsCaptureSession::IsSupported()) return 3;
        Handle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        if (!event.h) return 4;
        stopEvent=event.h;
        taskbarRestart=RegisterWindowMessageW(L"TaskbarCreated");
        WNDCLASSW wc{}; wc.hInstance=instance; wc.lpfnWndProc=tray::proc; wc.lpszClassName=cls;
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW); wc.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_WINDOW+1);
        if (!RegisterClassW(&wc)) return 5;
        auto hwnd=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls,L"Screen Peek",
            WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU,CW_USEDEFAULT,CW_USEDEFAULT,560,240,nullptr,nullptr,instance,nullptr);
        if (!hwnd) return 6;
        listening=start_listener(hwnd);
        if (!listening) { DestroyWindow(hwnd); return 8; }
        iconReady=add_icon(hwnd);
        if (!iconReady) { DestroyWindow(hwnd); if (listener.joinable()) listener.join(); return 9; }
        enabled=saved_enabled();
        update_icon(hwnd);
        MSG msg{};
        while (GetMessageW(&msg,nullptr,0,0)>0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (!stop) { stop=true; disarm(); SetEvent(stopEvent); }
        if (listener.joinable()) listener.join();
        return 0;
    } catch (...) {
        stop=true; if (stopEvent) SetEvent(stopEvent);
        if (listener.joinable()) listener.join();
        return 7;
    }
}
