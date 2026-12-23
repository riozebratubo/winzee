// A row's own menu: run as administrator, its file's location, uninstall, the
// shell's menu; a window's app pinned to the menu.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

// ---- A row's own menu, the rest of it: Run as administrator,
// Open file location, Uninstall, and the shell's own menu ("More options").
// Each closes the apps menu first: what it opens -- a consent prompt, a folder
// window, Windows' menu -- takes the foreground, which closes the menu anyway.

namespace {

// What a row is, for these: its path -- a shortcut or a program on a disk, or
// a packaged app's "shell:AppsFolder\<aumid>" -- for an app ("a:"), a menu pin
// ("p:") or one of the search's system tools ("s:", its file found); "" for
// the rest (a folder, a Control Panel task).
std::string item_path_of(const std::string& key)
{
    if (key.size() < 3 || key[1] != ':')
        return {};
    if (key[0] == 'a' || key[0] == 'p')
        return key.substr(2);
    if (key[0] == 's')
    {
        const std::string found = system_tool_path(key.substr(2));
        if (::GetFileAttributesW(store::widen(found).c_str()) != INVALID_FILE_ATTRIBUTES)
            return found;
    }
    return {};
}

bool on_a_disk(const std::string& path)
{
    return (path.size() > 2 && path[1] == ':' && (path[2] == '\\' || path[2] == '/')) ||
           (path.size() > 2 && path[0] == '\\' && path[1] == '\\');
}

bool packaged(const std::string& path) { return _strnicmp(path.c_str(), "shell:AppsFolder\\", 17) == 0; }

// Whether `path` ends in one of `exts` (".lnk"), case aside.
bool has_ext(const std::string& path, std::initializer_list<const char*> exts)
{
    for (const char* e : exts)
    {
        const size_t n = strlen(e);
        if (path.size() > n && _stricmp(path.c_str() + path.size() - n, e) == 0)
            return true;
    }
    return false;
}

// Under the Windows folder: Windows' own, which no list of installed apps has.
bool in_windows_dir(const std::string& path)
{
    const std::string dir = windows_dir_path("");   // "C:\Windows\"
    return dir.size() > 1 && _strnicmp(path.c_str(), dir.c_str(), dir.size()) == 0;
}

} // namespace

// What Windows can start elevated: a shortcut, a program, a script, a console
// of Windows' (.msc). Any file on a disk was offered it: a document or an
// Internet shortcut has no "runas", and the pick did nothing.
bool can_run_as_admin(const std::string& key)
{
    const std::string path = item_path_of(key);
    return on_a_disk(path) && has_ext(path, { ".lnk", ".exe", ".bat", ".cmd", ".msc" });
}

void run_as_admin(const std::string& key)
{
    const std::string path = item_path_of(key);
    if (!can_run_as_admin(key))
        return;
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    // Off the frame thread: ShellExecuteEx waits for the consent prompt.
    work::run("apps: run as administrator", [path, file = store::widen(path)] {
        const HRESULT co  = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring  dir = file.substr(0, file.find_last_of(L"\\/"));
        if (dir.size() == 2 && dir[1] == L':')
            dir += L'\\';
        SHELLEXECUTEINFOW sei{ sizeof sei };
        sei.fMask       = SEE_MASK_NOASYNC | SEE_MASK_FLAG_LOG_USAGE;
        sei.lpVerb      = L"runas";
        sei.lpFile      = file.c_str();
        // A shortcut starts in its own Start in; a program in its folder.
        const bool lnk  = file.size() > 4 && _wcsicmp(file.c_str() + file.size() - 4, L".lnk") == 0;
        sei.lpDirectory = lnk ? nullptr : dir.c_str();
        sei.nShow       = SW_SHOWNORMAL;
        if (::ShellExecuteExW(&sei))
            dil::post([path] { store::note_launch(path); });
        else if (const DWORD err = ::GetLastError(); err != ERROR_CANCELLED)   // the prompt answered No is no failure
            dil::log_warning("winzee", "apps: Run as administrator failed (%lu)", err);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    }, work::Lasting);
}

bool has_file_location(const std::string& key) { return on_a_disk(item_path_of(key)); }

void open_file_location(const std::string& key)
{
    const std::string path = item_path_of(key);
    if (!on_a_disk(path))
        return;
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    // Its folder with it selected, as Windows' Start does for a shortcut
    // (the Start Menu folder it is in); a folder window of the shell's own.
    work::run("apps: open file location", [file = store::widen(path)] {
        const HRESULT    co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        PIDLIST_ABSOLUTE id = nullptr;
        HRESULT          hr = ::SHParseDisplayName(file.c_str(), nullptr, &id, 0, nullptr);
        if (SUCCEEDED(hr) && id)
            hr = ::SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
        if (FAILED(hr))
            dil::log_warning("winzee", "apps: Open file location failed (0x%08lX)", (unsigned long)hr);
        ::CoTaskMemFree(id);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    });
}

// An app: a packaged one, or a shortcut or program on a disk that is not
// Windows' own (the shortcut itself, and the program it starts). Any row with
// a path had it: a pinned Control Panel task, a shell place, a System32 tool
// pinned from the search, an Internet shortcut -- each opened Windows' list of
// installed apps, which has none of them.
bool can_uninstall(const std::string& key)
{
    if (key.size() <= 2 || (key[0] != 'a' && key[0] != 'p'))
        return false;
    const std::string path = item_path_of(key);
    if (packaged(path))
        return true;
    if (!on_a_disk(path) || !has_ext(path, { ".lnk", ".exe" }) || in_windows_dir(path))
        return false;
    const wz::db::App* a = app_at(path);
    return !(a && !a->target.empty() && in_windows_dir(a->target));
}

void uninstall(const std::string& key)
{
    if (!can_uninstall(key))
        return;
    const std::string path = item_path_of(key);
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    // A packaged app: the "uninstall" command of its own menu in the Apps
    // folder, Windows' own question and all (what Start's Uninstall runs).
    // Anything else -- and a packaged app whose menu has no such command --
    // Windows' list of installed apps, where it is uninstalled from: a
    // shortcut does not say which installed program it belongs to.
    work::run("apps: uninstall", [path, item = store::widen(path), own = packaged(path)] {
        if (own && engine::shell_invoke_verb(item, L"uninstall"))
            return;
        if (own)
            dil::log_info("winzee", "apps: %s has no uninstall command of its own: Windows' list opened", path.c_str());
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        // Said when it fails, as shell_open.h says its own: Uninstall that
        // opened nothing left no trace.
        if ((INT_PTR)::ShellExecuteW(nullptr, L"open", L"ms-settings:appsfeatures", nullptr, nullptr, SW_SHOWNORMAL) <= 32)
            dil::log_warning("winzee", "apps: Windows' list of installed apps did not open (%lu)", ::GetLastError());
        if (SUCCEEDED(co))
            ::CoUninitialize();
    }, work::Lasting);
}

bool has_more_options(const std::string& key) { return !item_path_of(key).empty(); }

void more_options(const std::string& key)
{
    const std::string path = item_path_of(key);
    if (path.empty())
        return;
    POINT at{};
    ::GetCursorPos(&at);
    const bool extended = ::GetKeyState(VK_SHIFT) < 0;
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    engine::shell_context_menu(store::widen(path), at, extended);
}

std::string start_menu_entry(const std::string& aumid, const std::wstring& exe)
{
    if (!aumid.empty())
        for (const auto& a : g_apps)
            if (!a.aumid.empty() && _stricmp(a.aumid.c_str(), aumid.c_str()) == 0)
                return a.path;
    // By its program -- but not a shortcut that is another app of the same
    // program (another Chrome or Edge profile: one exe, an ID each), when
    // the window has an ID of its own. And only a shortcut with no arguments,
    // the program's plain start: one with some starts it another way
    // ("New document", a developer prompt, an uninstaller) and is not what a
    // window of that program is pinned as -- none plain: "" (its exe is pinned).
    const std::string program = store::narrow(exe);
    if (!program.empty())
        for (const auto& a : g_apps)
            if (!a.target.empty() && a.args.empty() && store::same_path(a.target, program) &&
                (aumid.empty() || a.aumid.empty() || _stricmp(a.aumid.c_str(), aumid.c_str()) == 0))
                return a.path;
    return {};
}

std::string shortcut_of_program(const std::wstring& exe)
{
    const std::string  program = store::narrow(exe);
    const wz::db::App* found   = nullptr;
    if (!program.empty())
        for (const auto& a : g_apps)
            if (!a.target.empty() && store::same_path(a.target, program))
            {
                if (a.args.empty())
                    return a.path;
                if (!found)
                    found = &a;
            }
    return found ? found->path : std::string();
}

std::string app_name(const std::string& path)
{
    const wz::db::App* a = app_at(path);
    return a ? a->name : std::string();
}

void pin_window(const std::string& screen, const std::string& task_key)
{
    if (window_pinned(screen, task_key))
        return;
    // What a bar's "Pin to taskbar" saves too (pins::pin_target).
    const std::string path = pins::pin_target(task_key);
    if (path.empty())
        return;
    const std::string key  = menu_list_for(screen);
    auto              list = store::pins(store::MenuPins, key);
    list.push_back(path);
    store::set_pins(store::MenuPins, key, list);
    refresh();
}

// A window's menu's "Unpin from apps menu": the menu pins it runs as
// (window_pinned's rule), from the list a bar on `screen` adds to.
void unpin_window(const std::string& screen, const std::string& task_key)
{
    const HWND        hwnd = task_hwnd(task_key);
    const std::string key  = menu_list_for(screen);
    auto              list = store::pins(store::MenuPins, key);
    const auto        end  = std::remove_if(list.begin(), list.end(),
                                            [&](const std::string& p) { return pins::runs_as(p, hwnd); });
    if (end == list.end())
        return;
    list.erase(end, list.end());
    store::set_pins(store::MenuPins, key, list);
    refresh();
}
