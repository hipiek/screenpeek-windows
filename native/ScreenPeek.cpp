#ifndef SCREENPEEK_RELEASE_GUARD
#define SCREENPEEK_RELEASE_GUARD() true
#endif
#define NOMINMAX
#include <windows.h>
#include <sddl.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <wincodec.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using namespace std::chrono_literals;
constexpr size_t MaxPng = 8 * 1024 * 1024;
constexpr DWORD MaxEdge = 1800;
thread_local const char* stage = "initial setup";
thread_local const char* fixtureStage = "unarmed";
constexpr wchar_t ClassName[] = L"DotScreenPeek.Native.v1";
constexpr int Refresh = 101, ArmButton = 102, DisarmButton = 103;
constexpr UINT CaptureIndicator = WM_APP + 1, FailedListener = WM_APP + 2, CaptureRequestMessage = WM_APP + 3;
HWND panel{}, selector{}, status{}, instruction{};
std::atomic<bool> stop{false};
std::mutex armMutex;
HANDLE stopEvent{};
bool listening = false;

struct Arm {
    HWND hwnd{};
    DWORD pid{};
    HMONITOR monitor{};
    std::wstring title;
    GraphicsCaptureItem item{nullptr};
    std::shared_ptr<std::atomic<bool>> closed = std::make_shared<std::atomic<bool>>(false);
    GraphicsCaptureItem::Closed_revoker revoker;
};
std::shared_ptr<Arm> selection;

struct Handle {
    HANDLE h{};
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
struct LocalMem {
    HLOCAL h{};
    ~LocalMem() { if (h) LocalFree(h); }
};
bool usable_window(HWND hwnd) {
    if (!hwnd || hwnd == panel || hwnd == GetDesktopWindow() ||
        hwnd == GetShellWindow() || !IsWindow(hwnd) || !IsWindowVisible(hwnd) ||
        IsIconic(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd) return false;
    DWORD cloak = 0;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloak, sizeof cloak)) || cloak) return false;
    DWORD affinity = 0;
    if (GetWindowDisplayAffinity(hwnd, &affinity) && affinity != WDA_NONE) return false;
    return true;
}
bool valid(std::shared_ptr<Arm> const& a) {
    if (!a || a->closed->load()) return false;
    if (a->monitor) { MONITORINFO mi{sizeof mi}; return GetMonitorInfoW(a->monitor,&mi)!=FALSE; }
    if (!usable_window(a->hwnd)) return false;
    DWORD pid{};
    return GetWindowThreadProcessId(a->hwnd, &pid) && pid == a->pid;
}
std::wstring window_title(HWND hwnd) {
    wchar_t title[512]{};
    GetWindowTextW(hwnd, title, 512);
    for (auto& ch : title) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    return title;
}
std::shared_ptr<Arm> make_arm(HWND hwnd) {
    if (!usable_window(hwnd)) return {};
    DWORD pid{};
    if (!GetWindowThreadProcessId(hwnd, &pid)) return {};
    auto title = window_title(hwnd);
    if (title.empty()) return {};
    stage = "capture item factory";
    auto factory = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    stage = "CreateForWindow";
    check_hresult(factory->CreateForWindow(hwnd, guid_of<IGraphicsCaptureItem>(), put_abi(item)));
    auto a = std::make_shared<Arm>();
    a->hwnd = hwnd; a->pid = pid; a->title = title; a->item = item;
    stage = "window closed signal";
    a->revoker = item.Closed(auto_revoke, [flag = a->closed](auto const&, auto const&) { *flag = true; });
    return valid(a) ? a : nullptr;
}
std::vector<unsigned char> encode_png(std::vector<unsigned char>& pixels, UINT w, UINT h) {
    com_ptr<IWICImagingFactory> factory;
    stage = "WIC factory";
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.put())));
    com_ptr<IWICBitmap> bitmap;
    stage = "WIC source bitmap";
    check_hresult(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGR,
        w * 4, static_cast<UINT>(pixels.size()), pixels.data(), bitmap.put()));
    auto sw = std::max<UINT>(1, w * std::min<UINT>(MaxEdge, std::max(w,h)) / std::max(w,h));
    auto sh = std::max<UINT>(1, h * std::min<UINT>(MaxEdge, std::max(w,h)) / std::max(w,h));
    com_ptr<IWICBitmapScaler> scaler;
    IWICBitmapSource* source = bitmap.get();
    if (sw != w || sh != h) {
        check_hresult(factory->CreateBitmapScaler(scaler.put()));
        check_hresult(scaler->Initialize(bitmap.get(), sw, sh, WICBitmapInterpolationModeFant));
        source = scaler.get();
    }
    stage = "WIC PNG encoder";
    com_ptr<IStream> stream;
    check_hresult(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    com_ptr<IWICBitmapEncoder> encoder;
    check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    com_ptr<IWICBitmapFrameEncode> frame;
    check_hresult(encoder->CreateNewFrame(frame.put(), nullptr));
    check_hresult(frame->Initialize(nullptr));
    check_hresult(frame->SetSize(sw, sh));
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    check_hresult(frame->SetPixelFormat(&format));
    stage = "WIC PNG data";
    check_hresult(frame->WriteSource(source, nullptr));
    check_hresult(frame->Commit());
    check_hresult(encoder->Commit());
    STATSTG usable{};
    check_hresult(stream->Stat(&usable, STATFLAG_NONAME));
    if (usable.cbSize.QuadPart < 8 || usable.cbSize.QuadPart > MaxPng) return {};
    check_hresult(stream->Seek({}, STREAM_SEEK_SET, nullptr));
    std::vector<unsigned char> bytes(static_cast<size_t>(usable.cbSize.QuadPart));
    ULONG read{};
    check_hresult(stream->Read(bytes.data(), static_cast<ULONG>(bytes.size()), &read));
    return read == bytes.size() ? bytes : std::vector<unsigned char>{};
}
std::vector<unsigned char> snapshot(const std::shared_ptr<Arm>& a) {
    if (!valid(a) || stop || !GraphicsCaptureSession::IsSupported()) { stage = "snapshot preflight"; return {}; }
    com_ptr<ID3D11Device> d3d;
    com_ptr<ID3D11DeviceContext> context;
    stage = "Direct3D device";
    check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, context.put()));
    com_ptr<::IInspectable> inspectable;
    stage = "Direct3D interop";
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(d3d.as<IDXGIDevice>().get(), inspectable.put()));
    auto device = inspectable.as<IDirect3DDevice>();
    stage = "selected window size, on its owner thread";
    auto const& item = a->item;
    auto size = item.Size();
    if (size.Width < 32 || size.Height < 32 || size.Width > 7680 || size.Height > 4320) return {};
    stage = "Windows capture frame pool";
    auto pool = Direct3D11CaptureFramePool::CreateFreeThreaded(device,
        DirectXPixelFormat::B8G8R8A8UIntNormalized, 1, size);
    stage = "Windows capture session";
    auto session = pool.CreateCaptureSession(item);
    if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
        L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
        session.IsCursorCaptureEnabled(false);
    }
    // Keep the Windows capture indicator and never request borderless access.
    stage = "start Windows capture";
    session.StartCapture();
    Direct3D11CaptureFrame frame{nullptr};
    auto until = std::chrono::steady_clock::now() + 2s;
    while (!frame && !stop && valid(a) && std::chrono::steady_clock::now() < until) {
        frame = pool.TryGetNextFrame();
        if (!frame) std::this_thread::sleep_for(12ms);
    }
    if (!frame || stop || !valid(a)) { stage = "no fresh first frame"; return {}; }
    auto content = frame.ContentSize();
    if (content.Width < 32 || content.Height < 32 || content.Width > 7680 || content.Height > 4320) {
        stage = "invalid frame content dimensions"; return {};
    }
    stage = "capture surface";
    auto texture = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    com_ptr<ID3D11Texture2D> source;
    check_hresult(texture->GetInterface(IID_PPV_ARGS(source.put())));
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    const auto width = static_cast<UINT>(content.Width), height = static_cast<UINT>(content.Height);
    // WGC can allocate a surface larger than the meaningful image; never read padding pixels.
    // A frame larger than its allocated buffer would be clipped and is rejected.
    if (desc.Width < width || desc.Height < height ||
        desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) { stage = "surface size/format mismatch"; return {}; }
    desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = 0; desc.MiscFlags = 0;
    com_ptr<ID3D11Texture2D> staging;
    stage = "capture image transfer";
    check_hresult(d3d->CreateTexture2D(&desc, nullptr, staging.put()));
    context->CopyResource(staging.get(), source.get());
    D3D11_MAPPED_SUBRESOURCE map{};
    std::vector<unsigned char> px(size_t(width) * height * 4);
    check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &map));
    for (UINT row = 0; row < height; ++row) {
        std::memcpy(px.data() + size_t(row)*width*4,
            static_cast<unsigned char*>(map.pData) + size_t(row)*map.RowPitch, size_t(width)*4);
    }
    context->Unmap(staging.get(), 0);
    stage = "close capture";
    frame.Close();
    session.Close();
    pool.Close();
    if (!valid(a) || stop) { stage = "invalid after snapshot"; return {}; }
    return encode_png(px, width, height);
}

std::wstring current_sid() {
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h)) return {};
    DWORD n{};
    GetTokenInformation(token.h, TokenUser, nullptr, 0, &n);
    if (!n) return {};
    std::vector<unsigned char> data(n);
    if (!GetTokenInformation(token.h, TokenUser, data.data(), n, &n)) return {};
    LPWSTR sid{};
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &sid)) return {};
    LocalMem owner{sid};
    return sid;
}
bool finish_io(HANDLE pipe, OVERLAPPED& ov, DWORD& got, DWORD timeout) {
    HANDLE wait[]{stopEvent, ov.hEvent};
    if (WaitForMultipleObjects(2, wait, FALSE, timeout) != WAIT_OBJECT_0 + 1) {
        CancelIoEx(pipe, &ov);
        GetOverlappedResult(pipe, &ov, &got, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &ov, &got, FALSE) != FALSE;
}
void answer(HANDLE pipe, const void* p, size_t n) {
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!event.h || stop) return;
    OVERLAPPED ov{}; ov.hEvent = event.h;
    DWORD got{};
    if (!WriteFile(pipe, p, static_cast<DWORD>(n), &got, &ov) && GetLastError() == ERROR_IO_PENDING) {
        finish_io(pipe, ov, got, 4000);
    }
    // Let the local client read a synchronous write before disconnecting.
    // Client closes its handle after reading the one message; do not block indefinitely.
    auto until = std::chrono::steady_clock::now() + 800ms;
    while (!stop && std::chrono::steady_clock::now() < until) {
        DWORD avail{};
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) break;
        if (WaitForSingleObject(stopEvent, 10) != WAIT_TIMEOUT) break;
    }
}
const char* response_error(const std::shared_ptr<Arm>& a) {
    if (!a || a->closed->load()) return "DISARMED";
    if (!valid(a)) return "WINDOW_UNAVAILABLE";
    return "CAPTURE_UNAVAILABLE";
}
struct CaptureJob {
    Handle ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<bool> cancelled{false};
    bool testing = false;
    std::mutex mutex;
    std::vector<unsigned char> png;
    const char* error = "DISARMED";
    std::shared_ptr<std::atomic<bool>> grant;
    HWND hwnd{};
    DWORD pid{};
    HMONITOR monitor{};
};
std::mutex mailboxMutex;
std::shared_ptr<CaptureJob> mailbox;
void complete_capture_on_ui(HWND deliveryWindow) {
    std::shared_ptr<CaptureJob> job;
    { std::lock_guard lock(mailboxMutex); job = std::move(mailbox); }
    if (!job || job->cancelled || stop) return;
    std::shared_ptr<Arm> a;
    { std::lock_guard lock(armMutex); a = selection; }
    std::vector<unsigned char> png;
    if (valid(a)) {
        SendMessageW(deliveryWindow, CaptureIndicator, 1, 0);
        try { png = snapshot(a); }
        catch (winrt::hresult_error const& err) {
            if (job->testing) {
                char diag[160]{}; DWORD n{};
                std::snprintf(diag,sizeof diag,"Synthetic owner thread (%s): HRESULT 0x%08X.\n",stage,static_cast<unsigned>(err.code().value));
                WriteFile(GetStdHandle(STD_ERROR_HANDLE),diag,static_cast<DWORD>(std::strlen(diag)),&n,nullptr);
            }
        } catch (...) { }
        // Give a queued click on Disarm, or close, a chance to invalidate this result.
        MSG msg{};
        int pending = 32;
        while (!stop && pending-- > 0 && PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if (msg.message == WM_QUIT) { PostQuitMessage(static_cast<int>(msg.wParam)); break; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (!stop && IsWindow(deliveryWindow)) SendMessageW(deliveryWindow, CaptureIndicator, 0, 0);
    }
    const char* error = response_error(a);
    if (job->testing && png.empty() && valid(a)) {
        char diag[160]{}; DWORD n{};
        std::snprintf(diag,sizeof diag,"Synthetic owner thread did not encode a PNG (%s).\n",stage);
        WriteFile(GetStdHandle(STD_ERROR_HANDLE),diag,static_cast<DWORD>(std::strlen(diag)),&n,nullptr);
    }
    {
        std::lock_guard lock(armMutex);
        if (selection != a) { png.clear(); error = "DISARMED"; }
    }
    std::lock_guard lock(job->mutex);
    job->error = error;
    if (!job->cancelled && !stop && !png.empty() && valid(a)) {
        job->png = std::move(png);
        job->grant = a->closed; job->hwnd = a->hwnd; job->pid = a->pid; job->monitor = a->monitor;
    }
    SetEvent(job->ready.h);
}
void respond_to_capture(HWND deliveryWindow, HANDLE pipe, bool testing) {
    auto job = std::make_shared<CaptureJob>();
    job->testing = testing;
    if (!job->ready.h) return;
    { std::lock_guard lock(mailboxMutex); mailbox = job; }
    HANDLE waiting[]{stopEvent,job->ready.h};
    if (!PostMessageW(deliveryWindow,CaptureRequestMessage,0,0) ||
        WaitForMultipleObjects(2,waiting,FALSE,4200) != WAIT_OBJECT_0+1) {
        job->cancelled = true;
        { std::lock_guard lock(mailboxMutex); if (mailbox == job) mailbox.reset(); }
        constexpr char e[] = "CAPTURE_UNAVAILABLE";
        if (!stop) answer(pipe,e,sizeof e-1);
        return;
    }
    std::lock_guard lock(job->mutex);
    DWORD pid{};
    MONITORINFO mi{sizeof mi};
    const bool stillValid = job->monitor ? GetMonitorInfoW(job->monitor,&mi)!=FALSE :
        (usable_window(job->hwnd) && GetWindowThreadProcessId(job->hwnd,&pid) && pid == job->pid);
    if (!job->png.empty() && job->grant && !job->grant->load() && !stop && stillValid &&
        SCREENPEEK_RELEASE_GUARD())
        answer(pipe,job->png.data(),job->png.size());
    else {
        auto error = job->png.empty() ? job->error : "DISARMED";
        answer(pipe,error,std::strlen(error));
    }
}
void serve(HWND localPanel, HANDLE rawPipe, DWORD sessionId, bool testing) {
    Handle pipe{rawPipe};
    try {
        init_apartment(apartment_type::multi_threaded);
        while (!stop) {
            Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            if (!event.h) break;
            OVERLAPPED c{}; c.hEvent = event.h;
            DWORD got{};
            bool connected = ConnectNamedPipe(pipe.h, &c) != FALSE;
            if (!connected) {
                DWORD error = GetLastError();
                if (error == ERROR_PIPE_CONNECTED) connected = true;
                else if (error == ERROR_IO_PENDING) connected = finish_io(pipe.h, c, got, INFINITE);
            }
            if (!connected) break;
            ULONG clientSession{};
            if (!GetNamedPipeClientSessionId(pipe.h, &clientSession) || clientSession != sessionId) {
                DisconnectNamedPipe(pipe.h); continue;
            }
            ResetEvent(event.h);
            OVERLAPPED r{}; r.hEvent = event.h;
            char command[16]{};
            got = 0;
            bool read = ReadFile(pipe.h, command, sizeof command, &got, &r) != FALSE;
            if (!read && GetLastError() == ERROR_IO_PENDING) read = finish_io(pipe.h, r, got, 3000);
            if (read && got == 7 && std::memcmp(command, "CAPTURE", 7) == 0 && !stop) {
                respond_to_capture(localPanel,pipe.h,testing);
            } else if (read) { constexpr char e[] = "INVALID_REQUEST"; answer(pipe.h, e, sizeof e - 1); }
            DisconnectNamedPipe(pipe.h);
        }
        uninit_apartment();
    } catch (...) { }
    if (!stop) PostMessageW(localPanel, FailedListener, 0, 0);
}
std::wstring pipe_name(DWORD& sessionId, bool fixtureOnly) {
    auto sid = current_sid();
    if (sid.empty() || !ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) || sessionId == 0) return {};
    auto name = L"\\\\.\\pipe\\DotScreenPeek-v1-" + sid + L"-" + std::to_wstring(sessionId);
    if (fixtureOnly) name += L"-fixture-" + std::to_wstring(GetCurrentProcessId());
    return name;
}
bool start_pipe(bool fixtureOnly = false, std::thread* joined = nullptr, HWND deliveryWindow = nullptr) {
    auto sid = current_sid();
    DWORD sessionId{};
    auto name = pipe_name(sessionId, fixtureOnly);
    if (name.empty() || sid.empty()) return false;
    auto sddl = L"D:P(A;;GA;;;" + sid + L")";
    PSECURITY_DESCRIPTOR sd{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return false;
    LocalMem mem{sd};
    SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
    HANDLE handle = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 64*1024, 64, 3000, &sa);
    if (handle == INVALID_HANDLE_VALUE) return false;
    try {
        std::thread worker(serve, deliveryWindow ? deliveryWindow : panel, handle, sessionId, fixtureOnly);
        if (joined) *joined = std::move(worker); else worker.detach();
    }
    catch (...) { CloseHandle(handle); return false; }
    return true;
}

std::vector<std::pair<HWND,DWORD>> candidates;
void refresh_list() {
    SendMessageW(selector, CB_RESETCONTENT, 0, 0);
    candidates.clear();
    EnumWindows([](HWND hwnd, LPARAM) -> BOOL {
        if (!usable_window(hwnd)) return TRUE;
        auto title = window_title(hwnd);
        DWORD pid{};
        if (title.empty() || !GetWindowThreadProcessId(hwnd, &pid)) return TRUE;
        auto label = title + L" [process " + std::to_wstring(pid) + L"]";
        auto idx = SendMessageW(selector, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (idx != CB_ERR && idx != CB_ERRSPACE) {
            SendMessageW(selector, CB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(candidates.size()));
            candidates.emplace_back(hwnd,pid);
        }
        return TRUE;
    }, 0);
}
void update_status(bool during = false) {
    std::shared_ptr<Arm> a;
    { std::lock_guard lock(armMutex); a = selection; }
    std::wstring msg;
    if (!listening) msg = L"UNAVAILABLE. Windows capture unsupported or another copy is running.";
    else if (!a) msg = L"DISARMED. No window can be captured.";
    else if (a->closed->load()) msg = L"DISARMED. That window closed; pick again.";
    else if (!valid(a)) msg = L"PAUSED. Restore the selected window or disarm.";
    else if (during) msg = L"CAPTURING ONE FRAME: " + a->title;
    else msg = L"ARMED: " + a->title;
    wchar_t current[768]{};
    GetWindowTextW(status, current, 768);
    if (msg != current) SetWindowTextW(status, msg.c_str());
}
HWND child(HWND parent, const wchar_t* type, const wchar_t* text, DWORD style,
    int x, int y, int w, int h, int id = 0) {
    auto hwnd = CreateWindowW(type, text, WS_VISIBLE | WS_CHILD | style, x,y,w,h, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return hwnd;
}
LRESULT CALLBACK panel_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        panel = hwnd;
        instruction = child(hwnd,L"STATIC",L"1. Select a window.  2. Click Arm.  3. Ask for one fresh frame.",
            0, 16, 16, 610, 24);
        selector = child(hwnd,L"COMBOBOX",L"",CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
            16, 45, 610, 350);
        child(hwnd,L"BUTTON",L"Refresh list",WS_TABSTOP,16,82,126,34,Refresh);
        child(hwnd,L"BUTTON",L"Arm selected window",WS_TABSTOP,152,82,160,34,ArmButton);
        child(hwnd,L"BUTTON",L"Disarm",WS_TABSTOP,322,82,126,34,DisarmButton);
        status = child(hwnd,L"STATIC",L"DISARMED.",SS_LEFT,16,133,610,45);
        child(hwnd,L"STATIC",L"With this panel open, local callers can request one frame at a time. Close it to stop.",
            0,16,185,610,44);
        refresh_list(); SetTimer(hwnd,1,700,nullptr);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case Refresh: refresh_list(); break;
        case DisarmButton: {
            std::lock_guard lock(armMutex);
            if (selection) selection->closed->store(true);
            selection.reset();
            break;
        }
        case ArmButton:
            if (listening) {
                auto row = SendMessageW(selector, CB_GETCURSEL, 0, 0);
                auto n = row >= 0 ? SendMessageW(selector, CB_GETITEMDATA, static_cast<WPARAM>(row), 0) : CB_ERR;
                std::shared_ptr<Arm> a;
                if (n >= 0 && static_cast<size_t>(n) < candidates.size()) {
                    auto [target, expectedPid] = candidates[static_cast<size_t>(n)];
                    DWORD pid{};
                    if (GetWindowThreadProcessId(target, &pid) && pid == expectedPid) {
                        try { a = make_arm(target); } catch (...) { }
                    }
                }
                if (a) {
                    auto question = L"Allow one fresh frame each time a local caller requests it, until you disarm or close this helper?\n\n" + a->title;
                    if (MessageBoxW(hwnd, question.c_str(), L"Arm this window?", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES)
                        break;
                }
                std::lock_guard lock(armMutex);
                if (selection) selection->closed->store(true);
                selection = valid(a) ? a : nullptr;
            }
            break;
        default: break;
        }
        update_status(); return 0;
    case WM_TIMER: update_status(); return 0;
    case CaptureIndicator: update_status(wParam != 0); return 0;
    case CaptureRequestMessage: complete_capture_on_ui(hwnd); return 0;
    case FailedListener: listening = false; update_status(); return 0;
    case WM_DESTROY:
        { std::lock_guard lock(armMutex); if (selection) selection->closed->store(true); selection.reset(); }
        stop = true; if (stopEvent) SetEvent(stopEvent); PostQuitMessage(0); return 0;
    default: return DefWindowProcW(hwnd,message,wParam,lParam);
    }
}


COLORREF fixtureColor = RGB(17, 131, 203);
LRESULT CALLBACK fixture_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == CaptureRequestMessage) { complete_capture_on_ui(hwnd); return 0; }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd,&paint);
        RECT rect{};
        GetClientRect(hwnd,&rect);
        auto brush = CreateSolidBrush(fixtureColor);
        FillRect(dc,&rect,brush);
        DeleteObject(brush);
        SetTextColor(dc,RGB(255,255,255));
        SetBkMode(dc,TRANSPARENT);
        constexpr wchar_t label[] = L"DOT SCREEN PEEK: SYNTHETIC TEST IMAGE ONLY";
        TextOutW(dc,12,18,label,static_cast<int>(std::size(label))-1);
        EndPaint(hwnd,&paint);
        return 0;
    }
    return DefWindowProcW(hwnd,message,wParam,lParam);
}
bool fixture_pixel(std::vector<unsigned char> const& png, COLORREF expected) {
    if (png.empty()) {
        char diag[192]{}; DWORD n{};
        std::snprintf(diag,sizeof diag,"Synthetic fixture produced no PNG (%s).\n", stage);
        WriteFile(GetStdHandle(STD_ERROR_HANDLE),diag,static_cast<DWORD>(std::strlen(diag)),&n,nullptr);
        return false;
    }
    com_ptr<IWICImagingFactory> factory;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.put())));
    static constexpr unsigned char sig[] = {137,80,78,71,13,10,26,10};
    if (png.size() < sizeof sig || std::memcmp(png.data(),sig,sizeof sig) != 0) {
        char diag[160]{}; DWORD n{};
        std::snprintf(diag,sizeof diag,"Synthetic fixture received a non-image message (%zu bytes).\n",png.size());
        WriteFile(GetStdHandle(STD_ERROR_HANDLE),diag,static_cast<DWORD>(std::strlen(diag)),&n,nullptr);
        return false;
    }
    stage = "fixture image decode";
    com_ptr<IWICStream> stream;
    check_hresult(factory->CreateStream(stream.put()));
    check_hresult(stream->InitializeFromMemory(const_cast<BYTE*>(png.data()),static_cast<DWORD>(png.size())));
    com_ptr<IWICBitmapDecoder> decoder;
    check_hresult(factory->CreateDecoderFromStream(stream.get(),nullptr,WICDecodeMetadataCacheOnLoad,decoder.put()));
    com_ptr<IWICBitmapFrameDecode> frame;
    check_hresult(decoder->GetFrame(0,frame.put()));
    UINT width{}, height{};
    check_hresult(frame->GetSize(&width,&height));
    if (width < 200 || width > 600 || height < 120 || height > 400) return false;
    com_ptr<IWICFormatConverter> converted;
    check_hresult(factory->CreateFormatConverter(converted.put()));
    check_hresult(converted->Initialize(frame.get(),GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,
        nullptr,0,WICBitmapPaletteTypeCustom));
    WICRect center{static_cast<INT>(width/2),static_cast<INT>(height/2),1,1};
    BYTE p[4]{};
    check_hresult(converted->CopyPixels(&center,4,4,p));
    const bool correct = std::abs(int(p[0])-GetBValue(expected)) <= 8 &&
           std::abs(int(p[1])-GetGValue(expected)) <= 8 &&
           std::abs(int(p[2])-GetRValue(expected)) <= 8;
    if (!correct) {
        char diag[192]{}; DWORD n{};
        std::snprintf(diag,sizeof diag,"Synthetic fixture PNG %ux%u, center RGB %u/%u/%u, expected %u/%u/%u.\n",
            width,height,unsigned(p[2]),unsigned(p[1]),unsigned(p[0]),
            unsigned(GetRValue(expected)),unsigned(GetGValue(expected)),unsigned(GetBValue(expected)));
        WriteFile(GetStdHandle(STD_ERROR_HANDLE),diag,static_cast<DWORD>(std::strlen(diag)),&n,nullptr);
    }
    return correct;
}
std::vector<unsigned char> fixture_pipe_call_impl(std::string command) {
    DWORD sessionId{}, got{};
    auto name = pipe_name(sessionId,true);
    std::vector<unsigned char> response(MaxPng);
    if (!CallNamedPipeW(name.c_str(),command.data(),static_cast<DWORD>(command.size()),response.data(),
        static_cast<DWORD>(response.size()),&got,2500)) {
        char diag[160]{}; DWORD n{}, e = GetLastError();
        std::snprintf(diag,sizeof diag,"Synthetic fixture pipe request failed: Windows error %lu.\n",e);
        WriteFile(GetStdHandle(STD_ERROR_HANDLE),diag,static_cast<DWORD>(std::strlen(diag)),&n,nullptr);
        return {};
    }
    response.resize(got);
    return response;
}
std::vector<unsigned char> fixture_pipe_call(std::string command) {
    // Keep the selection-owner STA pumping while the synthetic pipe caller waits.
    auto result = std::async(std::launch::async, fixture_pipe_call_impl, std::move(command));
    while (result.wait_for(0ms) != std::future_status::ready) {
        MsgWaitForMultipleObjectsEx(0,nullptr,10,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        MSG msg{};
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    return result.get();
}
bool fixture_pipe_error(const char* command, const char* expected) {
    auto result = fixture_pipe_call(command);
    return std::string(result.begin(),result.end()) == expected;
}
int synthetic_test(HINSTANCE instance) {
    if (snapshot(nullptr).size()) return 20;
    WNDCLASSW wc{};
    wc.hInstance = instance; wc.lpfnWndProc = fixture_proc; wc.lpszClassName = L"DotScreenPeek.Fixture.v1";
    if (!RegisterClassW(&wc)) return 21;
    auto fixture = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_TOPMOST,
        wc.lpszClassName, L"DOT SCREEN PEEK: SYNTHETIC TEST ONLY", WS_OVERLAPPEDWINDOW,
        100,100,420,240,nullptr,nullptr,instance,nullptr);
    if (!fixture) return 22;
    ShowWindow(fixture,SW_SHOWNOACTIVATE); UpdateWindow(fixture); DwmFlush();
    fixtureStage = "fixture arm";
    auto a = make_arm(fixture);
    if (!a) { DestroyWindow(fixture); return 23; }
    fixtureStage = "first color";
    if (!fixture_pixel(snapshot(a),fixtureColor)) { DestroyWindow(fixture); return 24; }
    struct StopFixture {
        std::thread worker;
        ~StopFixture() {
            { std::lock_guard lock(armMutex); if (selection) selection->closed->store(true); selection.reset(); }
            stop = true; SetEvent(stopEvent);
            if (worker.joinable()) worker.join();
        }
    } stopFixture;
    // Test production's separation: a message-only control window dispatches capture
    // requests even after the independently selected synthetic fixture is destroyed.
    const auto dispatcher = CreateWindowExW(0,wc.lpszClassName,L"Dot Screen Peek Test Dispatcher",
        0,0,0,0,0,HWND_MESSAGE,nullptr,instance,nullptr);
    if (!dispatcher || !start_pipe(true, &stopFixture.worker, dispatcher)) { DestroyWindow(fixture); return 30; }
    if (!fixture_pipe_error("CAPTURE","DISARMED")) { DestroyWindow(fixture); return 31; }
    if (!fixture_pipe_error("ANYTARGET","INVALID_REQUEST")) { DestroyWindow(fixture); return 32; }
    { std::lock_guard lock(armMutex); selection = a; }
    if (!fixture_pixel(fixture_pipe_call("CAPTURE"),fixtureColor)) { DestroyWindow(fixture); return 33; }
    fixtureStage = "second color";
    fixtureColor = RGB(211,39,71);
    RedrawWindow(fixture,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW);
    DwmFlush();
    if (!fixture_pixel(fixture_pipe_call("CAPTURE"),fixtureColor)) { DestroyWindow(fixture); return 25; }
    ShowWindow(fixture,SW_MINIMIZE);
    if (!fixture_pipe_error("CAPTURE","WINDOW_UNAVAILABLE")) { DestroyWindow(fixture); return 26; }
    DestroyWindow(fixture);
    if (snapshot(a).size()) return 27;
    { std::lock_guard lock(armMutex); if (selection) selection->closed->store(true); selection.reset(); }
    if (!fixture_pipe_error("CAPTURE","DISARMED")) return 34;
    DestroyWindow(dispatcher);
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR cmdLine, int) {
    try {
        init_apartment(apartment_type::single_threaded);
        if (!GraphicsCaptureSession::IsSupported()) return 1;
        Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        if (!event.h) return 1;
        stopEvent = event.h;
        if (std::wstring(cmdLine) == L"--synthetic-test") {
            try { return synthetic_test(instance); }
            catch (winrt::hresult_error const& err) {
                char detail[256]{};
                DWORD sessionId{};
                USEROBJECTFLAGS flags{};
                ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);
                GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof flags, nullptr);
                std::snprintf(detail,sizeof detail,"Synthetic fixture (%s), %s: HRESULT 0x%08X; session %lu; display station %s\n",
                    fixtureStage,stage,static_cast<unsigned int>(err.code().value),sessionId,
                    (flags.dwFlags & WSF_VISIBLE) ? "visible" : "non-visible");
                DWORD written{};
                WriteFile(GetStdHandle(STD_ERROR_HANDLE),detail,static_cast<DWORD>(std::strlen(detail)),&written,nullptr);
                return 28;
            } catch (...) { return 29; }
        }
        if (*cmdLine) return 2;
        WNDCLASSW wc{};
        wc.hInstance = instance; wc.lpfnWndProc = panel_proc; wc.lpszClassName = ClassName;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        if (!RegisterClassW(&wc)) return 1;
        panel = CreateWindowExW(WS_EX_TOPMOST, ClassName, L"Dot Screen Peek | window sharing control",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
            CW_USEDEFAULT,CW_USEDEFAULT,665,270,nullptr,nullptr,instance,nullptr);
        if (!panel) return 1;
        listening = start_pipe();
        update_status();
        ShowWindow(panel, SW_SHOW);
        MSG msg{};
        while (GetMessageW(&msg,nullptr,0,0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        // The pipe worker is woken by stopEvent; exiting also tears down its OS handles.
        ExitProcess(0);
    } catch (...) {
        MessageBoxW(nullptr,L"Windows Graphics Capture failed to start.",L"Dot Screen Peek",MB_OK|MB_ICONERROR);
        return 1;
    }
}
