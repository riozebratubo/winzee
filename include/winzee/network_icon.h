// Windows 11's own network icon: WindowsUdk.UI.Shell.NetworkIcon, the WinRT
// class Windows' taskbar draws its network icon from (windowsudk.shellcommon.dll).
// Shared by winzee.dll (which reads it inside Explorer) and winzee_shell (its
// fallback).
//
// Read inside Explorer, not in winzee_shell: in a process of its own the class
// said Ethernet (U+E839, no background) while the machine was on Wi-Fi with
// VMware and VirtualBox's virtual Ethernet adapters up (tools/netprobe);
// inside Explorer, beside Windows' own taskbar's live state, it says Wi-Fi.
//
// The class is undocumented. Its shape, from Microsoft's public symbols for
// windowsudk.shellcommon.dll (cdb: the interfaces' vtables, in order) and
// checked at runtime (tools/netprobe):
//   INetworkIconStatics {F3785C6D-CB18-598D-AA7C-D6B50109A683}, after
//   IInspectable's six slots: 6 GetPrimaryIconInfo(out INetworkIconInfo),
//   7 add_PrimaryIconInfoChanged(handler, out token), 8 remove_...(token).
//   INetworkIconInfo {17332906-4607-544D-9509-45CF42383EFC}: five strings,
//   6 BackgroundGlyph, 7 ForegroundGlyph, 8 MiddleGlyph, 9 AltText,
//   10 ToolTipText. Glyphs are Segoe Fluent Icons code points, drawn stacked:
//   the background faint (Wi-Fi's full bars behind the signal), then the
//   middle and the foreground.
#pragma once

#include <windows.h>
#include <eventtoken.h>
#include <inspectable.h>
#include <roapi.h>
#include <winstring.h>

#include <cstdio>
#include <string>

namespace wz {

inline constexpr IID IID_INetworkIconStatics = { 0xF3785C6D, 0xCB18, 0x598D,
                                                 { 0xAA, 0x7C, 0xD6, 0xB5, 0x01, 0x09, 0xA6, 0x83 } };
inline constexpr IID IID_INetworkIconInfo = { 0x17332906, 0x4607, 0x544D,
                                              { 0x95, 0x09, 0x45, 0xCF, 0x42, 0x38, 0x3E, 0xFC } };

struct NetworkIconText
{
    std::wstring background, foreground, middle, altText, toolTip;
};

namespace network_icon_detail {
inline void** Vtbl(void* obj) { return *reinterpret_cast<void***>(obj); }

inline std::wstring StringAt(IInspectable* info, int slot)
{
    HSTRING s  = nullptr;
    auto    fn = reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING*)>(Vtbl(info)[slot]);
    if (FAILED(fn(info, &s)) || !s)
        return {};
    UINT32         n = 0;
    const wchar_t* p = WindowsGetStringRawBuffer(s, &n);
    std::wstring   out(p, n);
    WindowsDeleteString(s);
    return out;
}
} // namespace network_icon_detail

// The class's statics (a reference the caller releases), or null when the
// class is not there (an older Windows). On a thread with WinRT started.
inline IInspectable* NetworkIconStatics()
{
    static const wchar_t kClass[] = L"WindowsUdk.UI.Shell.NetworkIcon";
    HSTRING_HEADER       head;
    HSTRING              cls = nullptr;
    if (FAILED(WindowsCreateStringReference(kClass, (UINT32)wcslen(kClass), &head, &cls)))
        return nullptr;
    IInspectable* statics = nullptr;
    if (FAILED(RoGetActivationFactory(cls, IID_INetworkIconStatics, reinterpret_cast<void**>(&statics))))
        return nullptr;
    return statics;
}

// The icon as it is now. False when it could not be read.
inline bool ReadNetworkIcon(IInspectable* statics, NetworkIconText& out)
{
    using namespace network_icon_detail;
    IInspectable* any = nullptr;
    auto get = reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(void*, IInspectable**)>(Vtbl(statics)[6]);
    if (FAILED(get(statics, &any)) || !any)
        return false;
    IInspectable* info = nullptr;
    const bool    ok   = SUCCEEDED(any->QueryInterface(IID_INetworkIconInfo, reinterpret_cast<void**>(&info))) && info;
    if (ok) {
        out.background = StringAt(info, 6);
        out.foreground = StringAt(info, 7);
        out.middle     = StringAt(info, 8);
        out.altText    = StringAt(info, 9);
        out.toolTip    = StringAt(info, 10);
        info->Release();
    }
    any->Release();
    return ok;
}

// What the change handler (a 4-slot object: IUnknown's three, then
// Invoke(sender, args)) says it is, for each QueryInterface. The delegate's IID
// is in no public metadata, so it is learned: the first IID asked for that is
// neither IUnknown, IAgileObject nor one of COM's own plumbing interfaces is
// taken for it, and from then on only that one. Answering every IID with itself
// (as before) would hand COM this vtable as an IMarshal (or IInspectable...),
// and a call through it would land in Invoke with the wrong arguments.
struct NetworkIconHandlerIids
{
    IID  delegateIid{};
    bool known = false;
};

enum class HandlerAnswer { No, Yes, Learned };

inline HandlerAnswer NetworkIconHandlerAnswer(REFIID riid, NetworkIconHandlerIids& ids)
{
    static constexpr IID kUnknown     = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0, 0, 0, 0, 0, 0x46 } };
    static constexpr IID kAgile       = { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
    static constexpr IID kInspectable = { 0xAF86E2E0, 0xB12D, 0x4c6a, { 0x9C, 0x5A, 0xD7, 0xAA, 0x65, 0x10, 0x1E, 0x90 } };
    static constexpr IID kNoMarshal   = { 0xecc8691b, 0xc1db, 0x4dc0, { 0x85, 0x5e, 0x65, 0xf6, 0xc5, 0x51, 0xaf, 0x49 } };
    static constexpr IID kCallFactory = { 0x1c733a30, 0x2a1c, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };
    static constexpr IID kClassInfo   = { 0xB196B283, 0xBAB4, 0x101A, { 0xB6, 0x9C, 0x00, 0xAA, 0x00, 0x34, 0x1D, 0x07 } };
    if (IsEqualIID(riid, kUnknown) || IsEqualIID(riid, kAgile))
        return HandlerAnswer::Yes;
    if (ids.known)
        return IsEqualIID(riid, ids.delegateIid) ? HandlerAnswer::Yes : HandlerAnswer::No;
    // COM's own interfaces ({000000xx-0000-0000-C000-000000000046}: IMarshal,
    // IStdMarshalInfo, IExternalConnection, IClientSecurity, IWeakReference-
    // Source...) and a few others COM or WinRT ask objects for.
    const bool comRange = riid.Data1 <= 0xFFFF && riid.Data2 == 0 && riid.Data3 == 0 && riid.Data4[0] == 0xC0 &&
                          riid.Data4[1] == 0 && riid.Data4[2] == 0 && riid.Data4[3] == 0 && riid.Data4[4] == 0 &&
                          riid.Data4[5] == 0 && riid.Data4[6] == 0 && riid.Data4[7] == 0x46;
    if (comRange || IsEqualIID(riid, kInspectable) || IsEqualIID(riid, kNoMarshal) ||
        IsEqualIID(riid, kCallFactory) || IsEqualIID(riid, kClassInfo))
        return HandlerAnswer::No;
    ids.delegateIid = riid;
    ids.known       = true;
    return HandlerAnswer::Learned;
}

// The IID as text ("{F3785C6D-...}"), for a log line.
inline std::wstring IidText(REFIID riid)
{
    wchar_t buf[40] = {};
    swprintf_s(buf, L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", riid.Data1, riid.Data2, riid.Data3,
               riid.Data4[0], riid.Data4[1], riid.Data4[2], riid.Data4[3], riid.Data4[4], riid.Data4[5],
               riid.Data4[6], riid.Data4[7]);
    return buf;
}

// PrimaryIconInfoChanged. `handler` is any COM object whose slot 3 is
// Invoke(sender, args), answering QueryInterface by NetworkIconHandlerAnswer.
inline HRESULT SubscribeNetworkIcon(IInspectable* statics, void* handler, EventRegistrationToken* token)
{
    using namespace network_icon_detail;
    return reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(void*, void*, EventRegistrationToken*)>(
        Vtbl(statics)[7])(statics, handler, token);
}

inline void UnsubscribeNetworkIcon(IInspectable* statics, EventRegistrationToken token)
{
    using namespace network_icon_detail;
    reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(void*, EventRegistrationToken)>(Vtbl(statics)[8])(statics, token);
}

} // namespace wz
