// The Recycle Bin as a pin: whether it holds anything, files put into it.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

namespace {

// ---- The Recycle Bin as a pin
//
// Pinned as the shell's own name for it, as any shell place can be: a click
// opens it (launch: a folder window). What is its own: its icon follows
// whether it holds anything, files dropped on it go into it, and its menu
// empties it.
//
// Whether it holds anything is asked of the shell -- its folder's first item,
// on a worker: the folder is every drive's bin -- when a bin pin is first
// shown, after what Winzee itself puts in or empties, and when the shell says
// something changed there (SHChangeNotifyRegister on the bin; and
// SHCNE_UPDATEIMAGE, which Explorer sends as it swaps the bin's own icon).
// Which of those events come for a delete made elsewhere has not been seen
// live yet: the first few are logged.
constexpr char kBinPath[] = "shell:RecycleBinFolder";

// The bin by any of the names it is pinned under: the one "Pin the Recycle
// Bin" saves, or its folder's own (the desktop's icon dropped on the bar, a
// pin made elsewhere) -- that one was a plain shell place, with no drop and no
// Empty.
bool is_bin(const std::string& path)
{
    static const char* const kNames[] = { kBinPath, "::{645FF040-5081-101B-9F08-00AA002F954E}",
                                          "shell:::{645FF040-5081-101B-9F08-00AA002F954E}" };
    for (const char* n : kNames)
        if (_stricmp(path.c_str(), n) == 0)
            return true;
    return false;
}

void refresh_all();   // below

bool g_bin_full    = false;   // frame thread, as the rest
bool g_bin_asking  = false;   // a worker is asking
bool g_bin_again   = false;   // ...and something changed meanwhile: asked once more after
bool g_bin_watched = false;
HWND g_bin_wnd     = nullptr;

constexpr UINT kBinChanged = WM_APP + 71;

void ask_bin()
{
    if (g_bin_asking)
    {
        g_bin_again = true;
        return;
    }
    g_bin_asking = true;
    const bool ran = work::run("pins: Recycle Bin state", [] {
        const HRESULT co  = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool          any   = false;
        bool          known = false;   // the bin answered: empty or not is what it said
        IShellItem*   bin   = nullptr;
        if (SUCCEEDED(::SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin))) && bin)
        {
            IEnumShellItems* items = nullptr;
            if (SUCCEEDED(bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))) && items)
            {
                IShellItem* first = nullptr;
                const HRESULT hr  = items->Next(1, &first, nullptr);
                known             = SUCCEEDED(hr);
                any               = hr == S_OK && first;
                if (first)
                    first->Release();
                items->Release();
            }
            bin->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([any, known] {
            g_bin_asking = false;
            // Not answered: as it was last known (it was taken for empty).
            if (known && any != g_bin_full)
            {
                g_bin_full = any;
                dil::log_info("winzee", "pins: the Recycle Bin is %s", any ? "not empty" : "empty");
                refresh_all();   // its pin's icon
            }
            if (g_bin_again)
            {
                g_bin_again = false;
                ask_bin();
            }
        });
    });
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        g_bin_asking = false;
}

LRESULT CALLBACK bin_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == kBinChanged)
    {
        PIDLIST_ABSOLUTE* ids   = nullptr;
        LONG              event = 0;
        if (HANDLE lock = ::SHChangeNotification_Lock((HANDLE)wp, (DWORD)lp, &ids, &event))
            ::SHChangeNotification_Unlock(lock);
        static int logged = 0;
        if (logged < 8)
        {
            ++logged;
            dil::log_info("winzee", "pins: the shell says the Recycle Bin changed (event 0x%lX)", (unsigned long)event);
        }
        ask_bin();
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

// Once, when a bar first shows a bin pin: its state asked, and followed.
void watch_bin()
{
    if (g_bin_watched)
        return;
    g_bin_watched = true;
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the frame thread's, if not yet
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &bin_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"winzee.bin";
    ::RegisterClassW(&wc);
    g_bin_wnd = ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    PIDLIST_ABSOLUTE bin = nullptr;
    ULONG            id  = 0;
    if (g_bin_wnd && SUCCEEDED(::SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &bin)) && bin)
    {
        SHChangeNotifyEntry entry{ bin, TRUE };
        id = ::SHChangeNotifyRegister(g_bin_wnd, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery,
                                      SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR | SHCNE_RENAMEITEM |
                                          SHCNE_RENAMEFOLDER | SHCNE_UPDATEDIR | SHCNE_UPDATEITEM | SHCNE_UPDATEIMAGE,
                                      kBinChanged, 1, &entry);
        ::CoTaskMemFree(bin);
    }
    if (!id)
        dil::log_warning("winzee", "pins: the Recycle Bin's changes are not followed (no shell notification)");
    ask_bin();
}

// Its name as the shell shows it (in the user's language).
const std::string& bin_name()
{
    static std::string name;
    if (!name.empty())
        return name;
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the frame thread's, if not yet
    IShellItem* bin = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin))) && bin)
    {
        PWSTR text = nullptr;
        if (SUCCEEDED(bin->GetDisplayName(SIGDN_NORMALDISPLAY, &text)) && text)
        {
            name = store::narrow(text);
            ::CoTaskMemFree(text);
        }
        bin->Release();
    }
    if (name.empty())
        name = tr("Recycle Bin");
    return name;
}

// Files dropped on the bin's pin: into the Recycle Bin, as dropped on
// Windows' own -- no question asked for what can be put back, Windows' own
// warning for what is too big for the bin and would be deleted for good.
void recycle(std::vector<std::wstring> files)
{
    work::run("pins: to the Recycle Bin", [files = std::move(files)] {
        const HRESULT   co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        IFileOperation* op = nullptr;
        int             n  = 0;
        HRESULT         hr = E_FAIL;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op)
        {
            op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOFX_RECYCLEONDELETE |
                                  FOFX_ADDUNDORECORD);
            for (const std::wstring& f : files)
            {
                IShellItem* item = nullptr;
                if (SUCCEEDED(::SHCreateItemFromParsingName(f.c_str(), nullptr, IID_PPV_ARGS(&item))) && item)
                {
                    if (SUCCEEDED(op->DeleteItem(item, nullptr)))
                        ++n;
                    item->Release();
                }
            }
            hr = n ? op->PerformOperations() : S_FALSE;
            op->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        const size_t asked = files.size();
        dil::post([n, hr, asked] {
            dil::log_info("winzee", "pins: %d of %zu dropped item(s) to the Recycle Bin (0x%08lX)", n, asked,
                          (unsigned long)hr);
            ask_bin();
        });
    }, work::Lasting);
}
