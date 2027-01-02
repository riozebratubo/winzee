# Winzee

Did Windows just got better? Let's see!

A lightweight taskbar replacement for Windows 11, written in C++ on top of the Windows API with its own UI framework.

Winzee hides the Windows taskbar and draws its own bars in their place, one per monitor. It works with Explorer instead of fighting it: a small Winzee module that loads into Explorer hides the native taskbar and passes on what only Explorer knows, such as tray icons, jump lists and progress. A separate Winzee process draws the bars, the apps menu and the settings window. Uninstall it and Explorer restarts with the Windows taskbar exactly as it was.

## Download

Get the installer here: https://github.com/riozebratubo/winzee/releases/download/1.5.0/winzee-1.5.0-setup.exe

<!-- TODO: screenshot(s) here, e.g. ![Winzee](images/winzee.png) -->

## Features

**The bar**
- Top, bottom, left, right or floating
- A bar on every monitor or on the primary one only, shared buttons or per-monitor
- Per-monitor DPI aware
- Size from 50 % to 250 %, plus its own thickness, button widths and icon sizes

**Task buttons**
- Custom-drawn buttons with the app's icon and the window's title
- Very responsive
- Smooth drag to reorder, and stack buttons by dropping one onto another
- Live window previews on hover, with Aero Peek
- Progress bars (copies, downloads)
- Jump lists on right click, plus Windows 11's *End task*
- Middle click to close
- Hold something you are dragging over a button and its window comes to the front, to drop it inside
- Markers for minimized windows

**Pinned apps**
- Pin apps on the bar and in the apps menu, with a separate list for each monitor if you like
- Group pinned apps on a button, with ordering and optionally without text
- Options for each pinned app: its name, the parameters it starts with, the folder it starts in, and where its window goes (maximized, a half of the screen, snapped)
- Drop files on a pinned app to open them with it

**Apps menu**
- Opens with the Win key, on the monitor in front or under the mouse
- List, grid or classic two-column layout
- Keyboard navigation and fuzzy search as you type

**Tray and clock**
- The notification area with an overflow, icons ordered by dragging
- Windows' network, volume and battery icons
- Input language indicator
- Clock in your region's time and date format or one of your own, a do-not-disturb mark, and Winzee's own calendar (Win+N) or Windows' calendar and notifications

**And**
- Lots of settings, all searchable, that apply at once
- Follows Windows' light or dark mode and accent colour
- Backup and restore of the whole setup to a file
- Its own installer for clean installs, upgrades and removal

## Requirements

- Windows 11, 64-bit

## Install

1. Download the installer from the link above: one file, `winzee-<version>-setup.exe`, with everything Winzee needs packed inside it. There is nothing to extract.
2. Run it and choose **Install**. Windows asks for administrator rights, because Winzee installs into `Program Files\Winzee` and registers itself with Explorer.
3. Explorer restarts, and the Winzee bar takes the place of the Windows taskbar.

To upgrade, run a newer installer and choose **Upgrade**: your settings and pinned apps are kept.

The binaries aren't code-signed, so Windows SmartScreen may warn you the first time. Choose **More info → Run anyway** if you trust the download.

**Uninstall:** open Windows' **Settings → Apps → Installed apps**, find **Winzee** and choose **Uninstall** (or run the installer again), then choose **Uninstall...**. You can tick a box to remove your settings too. Explorer restarts with the Windows taskbar back.

**More than one user on the PC:** Winzee's files are installed once for the whole PC, but Winzee is switched on per user. Only the user who ran the installer gets the Winzee bar; for everyone else Windows' own taskbar stays exactly as it was. Another user who wants Winzee signs in and runs the installer once themselves (**Reinstall**).

**Starting it again:** Winzee starts with Explorer, at sign-in. If you chose **Exit Winzee** from the bar's menu, run `winzee_shell.exe` from the install folder to bring the bars back; running it while Winzee is already up opens the settings window.

**Where things are kept:** settings, pins and the apps list in `%LOCALAPPDATA%\winzee\winzee.db`, and a log in `%LOCALAPPDATA%\winzee\shell.log`.

## Backup and restore

- To export: right-click an empty spot on the bar, choose **Settings...**, open the **Backup** page and click **Export...**. Pick where to save the file.
- To import: on the same page, click **Import...** and pick the file. It replaces your current settings, pinned apps and tray layout, so export first if you want to keep them.

Paths inside your user folders are saved so another user or PC finds them in its own, so the file can be carried across machines.

Before anything is replaced, Winzee shows what the chosen file would do: how many settings and pinned apps it holds, whether it changes Winzee's Explorer options or Windows' *Force close* setting, and -- to look at before saying yes -- any pinned app that is on a network share, is a script or a command interpreter, is shown under a name the file gives it, or is started with parameters the file gives it. **Treat a backup from someone else as you would a program from them:** a pin can start anything, under any name, with any parameters. Import only files you made yourself or trust.

**A backup is plain text.** It holds the parameters of your pinned apps exactly as you typed them. If one of them carries a password or a key, so does the file: keep it as you would keep that password. The same parameters are in `winzee.db`; Winzee never writes them to its log.

## Licence

Winzee is **free and open source**, under the [MIT License](LICENSE): you may use it anywhere, at home or at work, and copy, modify and share it, as long as the copyright and licence notice stay with it.

There are no ads, no trial period, no sign-up and no telemetry. Winzee never connects to the internet on its own, not even for update checks. Don't take my word for it: read the source, or watch it with your firewall or any network monitor.

To build it yourself, see [Building Winzee](#building-winzee).

**No warranty. This is important.** Winzee is provided "as is", without warranty of any kind. The author is not liable for lost data or any other damage that comes from using it.

Copyright © 2026 riozebratubo.

## Third-party code

Winzee is written in C++ on the Windows API, with its UI built on [DIL](https://github.com/riozebratubo/dil), my own UI framework (MIT). These pieces of third-party code are built into it, and each keeps its own licence:

- [MinHook](https://github.com/TsudaKageyu/minhook) (BSD 2-Clause), in the modules that load into Explorer
- [SQLite](https://sqlite.org) (public domain), for the settings database
- [stb_truetype](https://github.com/nothings/stb) (MIT or public domain), for font rendering
- Unicode Character Database tables (Unicode License v3), for text handling

The full licence texts are in **Settings → About**.

## Building Winzee

Winzee has two sides: the modules that load into Explorer, built with MSVC, and the shell and the installer, which are [DIL](https://github.com/riozebratubo/dil) apps built by DIL's build script. Winzee's own `build-all.bat` runs both, so you set up DIL first, then build from this folder.

**1. Get DIL and Winzee, side by side.**

```powershell
git clone https://github.com/riozebratubo/dil
git clone https://github.com/riozebratubo/winzee
```

**2. Set up the machine (once).** DIL has a script that installs what its Windows builds need: Visual Studio with the C++ workload, its Clang tools, CMake and a Windows 11 SDK. Run it from a normal PowerShell, then open a new terminal.

```powershell
cd dil
.\install-deps-windows.ps1 -NoAndroid     # add -DryRun to see what it would do first
```

`-NoAndroid` skips the JDK and the Android SDK, which Winzee does not need. If you already have Visual Studio with the **Desktop development with C++** workload and the **C++ Clang tools for Windows** component, you can skip this step. To do it by hand, see DIL's [BUILD.md](https://github.com/riozebratubo/dil/blob/main/BUILD.md). Git must be on the path too: the first build fetches MinHook's source.

**3. Build Winzee, from the Winzee folder.**

```powershell
cd ..\winzee
.\build-all.bat -Release -DilRoot ..\dil
```

The result is `out\winzee-win64\`: `winzee_setup.exe` with the files it installs. Run it to install your build. Without `-Release` the build is a debug one, in `out\winzee-win64-debug\`. Add `-Compiler msvc` to build the DIL parts with `cl.exe` instead of clang-cl.

`-DilRoot` says where your DIL checkout is, and it need not be beside Winzee's folder. To leave it out, put a `dil-root.txt` in this folder whose first line is the path to your DIL checkout (it is in `.gitignore`), or set `DIL_ROOT`; the same file serves an IDE or `cmake` run by hand. DIL's BUILD.md, "Which DIL builds an app", has the details.

The build scripts find the Visual Studio the machine has (the newest with the MSVC x64 tools, through `vswhere`), whatever its version. Set `WINZEE_VS` to a Visual Studio install folder to pick one by hand. `build.bat vs` writes a solution for that Visual Studio into `build\vs\`.

`build-all.bat -Part core|shell|setup` builds one part on its own, into `build\`.

`build_package.bat` makes what a release is: the single installer, `out\winzee-<version>-setup.exe`, with the files packed into it. The version is the one in `shell\Manifest.json` (and `package\Manifest.json`, which must say the same).

`github_release.bat` makes the release itself: it asks for the version, runs `build_package.bat`, tags the current commit and drafts the GitHub release with the installer and the list of commits since the previous one. It needs the [GitHub CLI](https://cli.github.com), logged in.

### Tests

`tests\` holds Winzee's automated tests, a CMake project of its own built with DIL's test framework (DIL's `docs/TESTING.md`). They cover the shell's logic that needs no desktop around it: the clock's patterns, the backup file's reader and writer, what an import says before it is done, the saved order of buttons and icons, the apps menu's search, and the Size setting's value. From the Winzee folder:

```powershell
cmake -S tests -B build\tests -A x64
cmake --build build\tests --config Release
ctest --test-dir build\tests -C Release -L dil --output-on-failure
```

or, from the DIL checkout, `.\tests\dil-test.ps1 -Suites <winzee>\tests`. See `tests\README.md` for what is covered and what to add next.

### The development scripts

**Warning: these scripts change the running system. They are for developing Winzee, not for installing it.** To install Winzee, use the installer from the releases page or the `winzee_setup.exe` you built.

- `install.bat` builds the debug Explorer modules and registers that build with Explorer.
- `rebuild.bat` closes Winzee, builds the Explorer modules and the shell, and registers them again.
- `uninstall.bat` removes that registration.

Each of them:

- asks for administrator rights, because it writes to the registry under `HKEY_LOCAL_MACHINE`;
- **restarts Explorer**: the taskbar and the desktop go away for a moment and open File Explorer windows are closed, so save your work first;
- loads the build from your `build\` folder into Explorer. A broken build can make Explorer crash or restart in a loop. Winzee turns itself off after repeated failed starts, and `uninstall.bat` removes it;
- registers the files where they are: deleting or cleaning `build\` while they are registered leaves Explorer pointing at missing files, so run `uninstall.bat` first.

Do not run them on a machine that has a released Winzee installed unless you mean to replace it with your build, and do not run them on a machine you cannot afford to have interrupted. As with the rest of Winzee, you run them at your own risk: see the no-warranty notice above.

## Donations are welcome

If you like Winzee and want to support its development, you can buy me a coffee. Any amount is fine and appreciated, and your support means a lot to me. Thank you!

[PayPal donation](https://www.paypal.com/donate/?business=NUHKNZCBCPCLQ&no_recurring=0&currency_code=USD)

![PayPal QR code](donations/paypal_qrcode.png)

## Check out my other projects

- [Maczee](https://github.com/riozebratubo/maczee): a lightweight taskbar for macOS
- [Filo](https://github.com/riozebratubo/filo): a fast, lean file explorer for Windows, Linux and macOS
- [Tilecopy](https://github.com/riozebratubo/tilecopy): a local delta file copy tool for Windows that supports folders and raw drives
