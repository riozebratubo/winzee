// See network_icon.h.

#include "network_icon.h"
#include "link.h"

#include "winzee/ipc.h"
#include "winzee/network_icon.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <utility>

namespace winzee::network_icon {
namespace {

IInspectable*          g_statics = nullptr;
EventRegistrationToken g_token{};
wz::NetworkIconText    g_text;
bool                   g_valid = false;
std::atomic<HWND>      g_notify{ nullptr };
UINT                   g_msg = 0;

void Log(const wchar_t* fmt, ...)
{
    wchar_t buf[400];
    int     n = swprintf_s(buf, L"[winzee] network icon: ");
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf + n, _countof(buf) - n - 2, _TRUNCATE, fmt, ap);
    va_end(ap);
    wcscat_s(buf, L"\n");
    OutputDebugStringW(buf);
}

// A glyph string as code points, for the log ("E701 E874").
std::wstring Codes(const std::wstring& s)
{
    std::wstring out;
    for (wchar_t ch : s) {
        wchar_t hex[8];
        swprintf_s(hex, L"%s%04X", out.empty() ? L"" : L" ", (unsigned)ch);
        out += hex;
    }
    return out.empty() ? L"-" : out;
}

// True when what the shell is sent changed (OnChanged sends only then: each
// change notice sent the same reading again).
bool Read()
{
    wz::NetworkIconText t;
    const bool valid   = g_statics && wz::ReadNetworkIcon(g_statics, t);
    const bool differs = valid != g_valid || t.foreground != g_text.foreground || t.background != g_text.background ||
                         t.middle != g_text.middle || t.toolTip != g_text.toolTip || t.altText != g_text.altText;
    if (valid && differs)
        Log(L"background %s, middle %s, foreground %s, tooltip %u chars", Codes(t.background).c_str(),
            Codes(t.middle).c_str(), Codes(t.foreground).c_str(), (unsigned)t.toolTip.size());
    g_valid = valid;
    g_text  = std::move(t);
    return differs;
}

// PrimaryIconInfoChanged's handler: its delegate's IID is learned
// (wz::NetworkIconHandlerAnswer); Invoke(sender, args) may run on any thread,
// and only posts to the link window.
wz::NetworkIconHandlerIids g_iids;

struct Handler
{
    void** vtbl;
    static HRESULT STDMETHODCALLTYPE QueryInterface(Handler* self, REFIID riid, void** out)
    {
        if (!out)
            return E_POINTER;
        const wz::HandlerAnswer a = wz::NetworkIconHandlerAnswer(riid, g_iids);
        if (a == wz::HandlerAnswer::No) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        if (a == wz::HandlerAnswer::Learned)
            Log(L"change handler taken as %s", wz::IidText(riid).c_str());
        *out = self;
        return S_OK;
    }
    static ULONG STDMETHODCALLTYPE AddRef(Handler*) { return 2; }    // static: no count kept
    static ULONG STDMETHODCALLTYPE Release(Handler*) { return 1; }
    static HRESULT STDMETHODCALLTYPE Invoke(Handler*, void*, void*)
    {
        if (HWND h = g_notify.load())
            PostMessageW(h, g_msg, 0, 0);
        return S_OK;
    }
};
void*   g_handlerVtbl[4] = { reinterpret_cast<void*>(&Handler::QueryInterface), reinterpret_cast<void*>(&Handler::AddRef),
                             reinterpret_cast<void*>(&Handler::Release), reinterpret_cast<void*>(&Handler::Invoke) };
Handler g_handler{ g_handlerVtbl };

} // namespace

void Start(unsigned msg)
{
    if (g_statics)
        return;
    g_msg = msg;
    g_notify.store(link::Window());
    // The link thread's apartment: WinRT on it (an STA: its pump runs).
    const HRESULT ro = RoInitialize(RO_INIT_SINGLETHREADED);
    if (FAILED(ro) && ro != RPC_E_CHANGED_MODE)   // S_FALSE (started already) is no failure
        Log(L"RoInitialize 0x%08X", ro);
    g_statics = wz::NetworkIconStatics();
    if (!g_statics) {
        Log(L"WindowsUdk.UI.Shell.NetworkIcon not available: the shell reads its own");
        return;
    }
    Read();
    if (FAILED(wz::SubscribeNetworkIcon(g_statics, &g_handler, &g_token)))
        Log(L"no change notices: sent as it was at start");
}

bool OnChanged()
{
    return !Read() || Send();   // the same reading again: nothing to tell
}

bool Available()
{
    return g_statics != nullptr;
}

bool Send()
{
    if (!g_statics)
        return true;
    wz::IpcNetworkIcon rec;
    rec.valid = g_valid ? 1u : 0u;
    wcsncpy_s(rec.background, g_text.background.c_str(), _TRUNCATE);
    wcsncpy_s(rec.middle, g_text.middle.c_str(), _TRUNCATE);
    wcsncpy_s(rec.foreground, g_text.foreground.c_str(), _TRUNCATE);
    wcsncpy_s(rec.tooltip, (g_text.toolTip.empty() ? g_text.altText : g_text.toolTip).c_str(), _TRUNCATE);
    return link::SendToShell(wz::IpcKind::NetworkIcon, &rec, sizeof rec);
}

} // namespace winzee::network_icon
