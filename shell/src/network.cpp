#include "src/network.h"
#include "src/work.h"

#include "src/shell_open.h"
#include "src/store.h"
#include "src/tr.h"

#include "winzee/network_icon.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_log.h"

#include <windows.h>
#include <netlistmgr.h>
#include <shellapi.h>

#include <atomic>
#include <thread>

#pragma comment(lib, "runtimeobject.lib")   // RoGetActivationFactory, WindowsCreateStringReference

namespace wz {
namespace network {

namespace {

IInspectable*          g_statics = nullptr;
EventRegistrationToken g_token{};
bool                   g_subscribed   = false;
bool                   g_fromExplorer = false;   // winzee.dll's reading came: ours is not used
State                  g_state;
std::function<void()>  g_changed;

// "Internet access", "No internet access" or "Not connected", as Windows
// words the state under the network's name: a tip when the icon gave none.
// The Network List Manager is asked on a worker of its own -- the call can
// block (it is out of process), and the frame thread draws the bars -- and
// what it said is kept here: the tip is the last answer until the next.
std::string       g_connectivity;               // frame thread; "" before the first answer
bool              g_tipFromNlm = false;         // g_state.tooltip is g_connectivity's
std::atomic<bool> g_asking{ false };
std::atomic<bool> g_askAgain{ false };

const char* connectivity_source(NLM_CONNECTIVITY c)
{
    if (c & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET))
        return WZ_TR_NOOP("Internet access");
    if (c == NLM_CONNECTIVITY_DISCONNECTED)
        return WZ_TR_NOOP("Not connected");
    return WZ_TR_NOOP("No internet access");
}

void ask_connectivity();

// The worker's answer, on the frame thread: the tip it stands in for
// changed with it.
void got_connectivity(std::string text)
{
    g_asking = false;
    if (g_askAgain.exchange(false))
        ask_connectivity();   // the icon changed again while it was asked
    if (text == g_connectivity)
        return;
    g_connectivity = std::move(text);
    if (g_tipFromNlm && g_state.valid)
    {
        g_state.tooltip = g_connectivity;
        if (g_changed)
            g_changed();
    }
}

void ask_connectivity()
{
    if (g_asking.exchange(true))
    {
        g_askAgain = true;
        return;
    }
    work::run("network: connectivity", [] {
        const HRESULT        co  = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        INetworkListManager* nlm = nullptr;
        NLM_CONNECTIVITY     c   = NLM_CONNECTIVITY_DISCONNECTED;
        bool                 ok  = false;
        if (SUCCEEDED(::CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&nlm))) && nlm)
        {
            ok = SUCCEEDED(nlm->GetConnectivity(&c));
            nlm->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        // Translated on the frame thread, as the rest of the shell's text
        // (src/tr.h; pins.cpp's pickers): the source is a literal. Not
        // answered (no Network List Manager, the call failed): the last
        // answer stands -- `c` was left at "disconnected", and the tip said
        // "Not connected" on a machine that was online.
        const char* source = ok ? connectivity_source(c) : nullptr;
        if (!ok)
        {
            static std::atomic<bool> told{ false };
            if (!told.exchange(true))
                dil::log_info("winzee", "network: the Network List Manager did not answer: the tip keeps its last text");
        }
        dil::post([source] { got_connectivity(source ? tr(source) : g_connectivity); });
    });
}

// The state taken: an icon never goes without a tip; each change logged.
void take(State st)
{
    // No tip from the icon: the connectivity's, as last known, and asked
    // again (an icon change is often a connectivity change).
    g_tipFromNlm = st.valid && st.tooltip.empty();
    if (g_tipFromNlm)
    {
        st.tooltip = g_connectivity.empty() ? tr("Network") : g_connectivity;
        ask_connectivity();
    }
    // The same reading again (Explorer's snapshot at every Welcome, a change
    // notice that changed nothing shown): nothing told -- each made the
    // network icon's rows again. The first is told whatever
    // it says (start's "once with the state at start"). The middle glyph
    // counts too: the log left it out.
    static bool told = false;
    const bool  same = st.valid == g_state.valid && st.background == g_state.background &&
                      st.middle == g_state.middle && st.foreground == g_state.foreground &&
                      st.tooltip == g_state.tooltip;
    if (same && told)
        return;
    if (!same)
        dil::log_info("winzee", "network (%s): glyphs %u/%u/%u bytes, tooltip %u bytes",
                      g_fromExplorer ? "Explorer's" : "own", (unsigned)st.background.size(),
                      (unsigned)st.middle.size(), (unsigned)st.foreground.size(), (unsigned)st.tooltip.size());
    told    = true;
    g_state = std::move(st);
    if (g_changed)
        g_changed();
}

// The shell's own reading: only until winzee.dll's first one.
void read_own()
{
    if (g_fromExplorer || !g_statics)
        return;
    NetworkIconText t;
    State           st;
    st.valid = ReadNetworkIcon(g_statics, t);
    if (st.valid)
    {
        st.background = store::narrow(t.background);
        st.middle     = store::narrow(t.middle);
        st.foreground = store::narrow(t.foreground);
        st.tooltip    = store::narrow(t.toolTip.empty() ? t.altText : t.toolTip);
    }
    take(std::move(st));
}

// PrimaryIconInfoChanged's handler (winzee/network_icon.h): its delegate's
// IID learned (NetworkIconHandlerAnswer); Invoke may run on any thread.
NetworkIconHandlerIids g_iids;

struct Handler
{
    void** vtbl;
    static HRESULT STDMETHODCALLTYPE QueryInterface(Handler* self, REFIID riid, void** out)
    {
        if (!out)
            return E_POINTER;
        const HandlerAnswer a = NetworkIconHandlerAnswer(riid, g_iids);
        if (a == HandlerAnswer::No)
        {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        if (a == HandlerAnswer::Learned)
            dil::log_info("winzee", "network: change handler taken as %s", store::narrow(IidText(riid)).c_str());
        *out = self;
        return S_OK;
    }
    static ULONG STDMETHODCALLTYPE AddRef(Handler*) { return 2; }    // static: no count kept
    static ULONG STDMETHODCALLTYPE Release(Handler*) { return 1; }
    static HRESULT STDMETHODCALLTYPE Invoke(Handler*, void*, void*)
    {
        dil::post([] { read_own(); });
        return S_OK;
    }
};
void*   g_handlerVtbl[4] = { reinterpret_cast<void*>(&Handler::QueryInterface), reinterpret_cast<void*>(&Handler::AddRef),
                             reinterpret_cast<void*>(&Handler::Release), reinterpret_cast<void*>(&Handler::Invoke) };
Handler g_handler{ g_handlerVtbl };

std::string narrow_field(const wchar_t* s, size_t cap)
{
    size_t n = 0;
    while (n < cap && s[n])
        ++n;
    return store::narrow(std::wstring(s, n));
}

} // namespace

namespace {

bool g_tried = false;   // the class asked for (own_reading): once, whatever it answered

// The shell's own reading, started when there is no Explorer's to wait for.
// Made at every start before: the class's activation, its subscription and
// a first read were some 300 ms of each start before the first frame, and
// winzee.dll's reading replaced it some 50 ms later.
void own_reading()
{
    if (g_fromExplorer)
        return;
    if (!g_tried)
    {
        g_tried = true;
        // The frame thread's apartment is DIL's; WinRT is only started when
        // it is not (an STA either way).
        const HRESULT ro = RoInitialize(RO_INIT_SINGLETHREADED);
        if (FAILED(ro) && ro != RPC_E_CHANGED_MODE)
            dil::log_warning("winzee", "network: RoInitialize 0x%08X", (unsigned)ro);
        g_statics = NetworkIconStatics();
        if (!g_statics)
            dil::log_info("winzee", "network: WindowsUdk.UI.Shell.NetworkIcon not available here");
    }
    if (!g_statics)
    {
        take(State{});   // no reading of our own: nothing shown rather than an old one
        return;
    }
    if (!g_subscribed)
        g_subscribed = SUCCEEDED(SubscribeNetworkIcon(g_statics, &g_handler, &g_token));
    read_own();
}

} // namespace

bool start(std::function<void()> changed)
{
    // Only the handler: the reading is winzee.dll's (from_explorer), or the
    // shell's own once the link says there is none to wait for (own_needed).
    g_changed = std::move(changed);
    return true;
}

void own_needed()
{
    own_reading();
}

void welcome(bool explorer_reads)
{
    // An Explorer that reads none (the class not there in it, or a winzee.dll
    // from before IpcWelcome::networkIcon): ours. One that does sends its
    // reading right after this Welcome.
    if (!explorer_reads)
    {
        if (g_fromExplorer)
            dil::log_info("winzee", "network: this Explorer reads none: our own from now on");
        g_fromExplorer = false;
        own_reading();
    }
}

void stop()
{
    if (!g_statics)
        return;
    if (g_subscribed)
        UnsubscribeNetworkIcon(g_statics, g_token);
    g_subscribed = false;
    g_statics->Release();
    g_statics = nullptr;
    g_tried   = false;
    g_state   = State{};
}

void from_explorer(const IpcNetworkIcon& rec)
{
    if (!g_fromExplorer)
    {
        dil::log_info("winzee", "network: Explorer's reading from now on");
        // Our own change notices are not read meanwhile (read_own returns
        // at once): not subscribed to either, until Explorer goes
        // (explorer_gone). Each change woke the frame thread for nothing.
        if (g_subscribed && g_statics)
        {
            UnsubscribeNetworkIcon(g_statics, g_token);
            g_subscribed = false;
        }
    }
    g_fromExplorer = true;
    State st;
    st.valid      = rec.valid != 0;
    // Each field's own size (ipc.h), not a copy of it here that a change
    // there would leave reading past the field.
    st.background = narrow_field(rec.background, _countof(rec.background));
    st.middle     = narrow_field(rec.middle, _countof(rec.middle));
    st.foreground = narrow_field(rec.foreground, _countof(rec.foreground));
    st.tooltip    = narrow_field(rec.tooltip, _countof(rec.tooltip));
    take(std::move(st));
}

void explorer_gone()
{
    // Also with no reading of Explorer's yet (it ended before sending one):
    // ours, or the icon would wait for a winzee.dll that may never come.
    if (g_fromExplorer)
        dil::log_info("winzee", "network: Explorer's reading gone with its Explorer: our own until the next");
    g_fromExplorer = false;
    own_reading();   // our own notices again, and a reading now
}

const State& state() { return g_state; }

// (Off the frame thread, as the clock's settings pages: shell_open.h.)
void open_networks() { shell_open(L"ms-availablenetworks:"); }

void open(int what)
{
    switch (what)
    {
    case 0: shell_open(L"ms-settings:network"); break;
    case 1: shell_open(L"ncpa.cpl"); break;
    case 2: shell_open(L"ms-contact-support://?ActivationType=NetworkDiagnostics&invoker=Winzee"); break;
    default: break;
    }
}

} // namespace network
} // namespace wz
