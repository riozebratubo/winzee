# Winzee

A lightweight taskbar replacement for Windows 11, written in C++ on top of the Windows API with its own UI framework.

Winzee hides the Windows taskbar and draws its own bars in their place, one per monitor. It works with Explorer instead of fighting it: a small Winzee module that loads into Explorer hides the native taskbar and passes on what only Explorer knows, such as tray icons, jump lists and progress. A separate Winzee process draws the bars, the apps menu and the settings window. Uninstall it and Explorer restarts with the Windows taskbar exactly as it was.

## Download

Get it here: https://github.com/riozebratubo/winzee/releases/download/1.0.0/winzee-1.0.0.zip.

<!-- TODO: screenshot(s) here, e.g. ![Winzee](images/winzee.png) -->

## Features

**The bar**
- Top, bottom, left, right or floating (a free bar you drag anywhere on the primary monitor)
- A bar on every monitor or on the primary one only, each bar showing its own monitor's windows or every window
- Windows from every virtual desktop, if you want them
- Per-monitor DPI aware

**Task buttons**
- Custom-drawn buttons with the app's icon and the window's title
- Drag to reorder, and stack buttons by dropping one onto another
- Live window previews on hover, with Aero Peek
- Progress bars for apps that report them (copies, downloads): red on an error, yellow while paused
- Jump lists on right click, plus Windows 11's *End task*
- Middle click to close, and markers for minimized windows

**Pinned apps**
- Pin apps on the bar and in the apps menu, with a separate list for each monitor if you like
- Pin groups, with their own order and optionally without text

**Apps menu**
- Opens with the Win key, on the monitor in front or under the mouse
- List, grid or classic two-column layout
- Keyboard navigation and search as you type

**Tray and clock**
- The notification area with an overflow, icons ordered by dragging
- Windows' network, volume and battery icons
- Input language indicator
- Clock with your own time and date formats, a do-not-disturb mark, and Winzee's own calendar (Win+N) or Windows' calendar and notifications

**And**
- Lots of settings, all searchable, that apply at once
- Follows Windows' light or dark mode and accent colour
- Backup and restore of the whole setup to a file
- Its own installer for clean installs, upgrades and removal

## Requirements

- Windows 11, 64-bit

## Install

1. Download the latest release and extract it to a folder.
2. Run `winzee_setup.exe` and choose **Install**. Windows asks for administrator rights, because Winzee installs into Program Files and registers itself with Explorer.
3. Explorer restarts, and the Winzee bar takes the place of the Windows taskbar.

The binaries aren't code-signed, so Windows SmartScreen may warn you the first time. Choose **More info → Run anyway** if you trust the download.

**Uninstall:** run Setup again (it's also listed under Windows' **Settings → Apps → Installed apps**) and choose **Uninstall...**. You can tick a box to remove your settings too. Explorer restarts with the Windows taskbar back.

**Where things are kept:** settings, pins and the apps list in `%LOCALAPPDATA%\winzee\winzee.db`, and a log in `%LOCALAPPDATA%\winzee\shell.log`.

## Backup and restore

- To export: right-click an empty spot on the bar, choose **Settings...**, open the **Backup** page and click **Export...**. Pick where to save the file.
- To import: on the same page, click **Import...** and pick the file. It replaces your current settings, pinned apps and tray layout, so export first if you want to keep them.

Paths inside your user folders are saved so another user or PC finds them in its own, so the file can be shared with others or carried across machines.

## Licence

Winzee is **free for personal use**. There are no ads, no trial period, no sign-up and no telemetry. Winzee never connects to the internet on its own, not even for update checks. Don't take my word for it: watch it with your firewall or any network monitor, or use AI tools on the Winzee binaries to check any of those claims yourself.

**At work**
- Using Winzee at work or in an organisation isn't allowed yet. A commercial licence may come in the future.

**You may**
- use Winzee on as many computers of your own as you like;
- decompile Winzee to analyse it;
- copy it and share the unmodified binaries with anyone, as long as you don't charge for it.

**You may not**
- sell Winzee, or bundle it with something you sell, without permission;
- modify or repackage the binaries, or hand them out under another name;
- remove or change the About page or its third-party licence notices.

**No warranty. This is important.** Winzee is provided "as is", without warranty of any kind. The author is not liable for lost data or any other damage that comes from using it.

Copyright © 2026 riozebratubo. All rights reserved.

## Third-party code

Winzee is written in C++ on the Windows API, with its own UI framework. These pieces of third-party code are built into it, and each keeps its own licence:

- [MinHook](https://github.com/TsudaKageyu/minhook) (BSD 2-Clause), in the modules that load into Explorer
- [SQLite](https://sqlite.org) (public domain), for the settings database
- [stb_truetype](https://github.com/nothings/stb) (MIT or public domain), for font rendering
- Unicode Character Database tables (Unicode License v3), for text handling

The full licence texts are in **Settings → About**.

## Donations are welcome

If you like Winzee and want to support its development, you can buy me a coffee. Any amount is fine and appreciated, and your support means a lot to me. Thank you!

[PayPal donation](https://www.paypal.com/donate/?business=NUHKNZCBCPCLQ&no_recurring=0&currency_code=USD)

![PayPal QR code](donations/paypal_qrcode.png)

## Check out my other projects

- [Filo](https://github.com/riozebratubo/filo): a fast, lean file explorer for Windows
- [Tilecopy](https://github.com/riozebratubo/tilecopy): a local delta file copy tool for Windows that supports folders and raw drives
