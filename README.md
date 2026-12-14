# EverythingVS

[Download Windows Installer](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fmohandshukri%2FEverythingVS%2Freleases%2Flatest%2Fdownload%2FEverythingVS_Setup_v3.5.0_x64.exe)
[All Releases](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fmohandshukri%2FEverythingVS%2Freleases%2Flatest)

[Latest Release](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fmohandshukri%2FEverythingVS%2Freleases%2Flatest)
[Platform](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fmohandshukri%2FEverythingVS%2Freleases%2Flatest)
[Language](https://www.google.com/search?q=https%3A%2F%2Fisocpp.org%2F)

[License: MIT](https://www.google.com/search?q=LICENSE)

**EverythingVS** is a lightweight, zero-dependency **native Win32 C++20** instant file search engine for Windows. Built on a raw NTFS `$MFT` Hard-Link parser, a single compact UTF-8 flat arena, a cost-based query optimizer, and real-time drive monitoring, it searches millions of files in milliseconds with minimal memory usage.

## Download & Install

### Option 1: Windows Installer (Recommended)

1. Click [**Download EverythingVS Setup (.exe)**](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fmohandshukri%2FEverythingVS%2Freleases%2Flatest%2Fdownload%2FEverythingVS_Setup_v3.5.0_x64.exe) (64-bit Windows 10/11).

2. Double-click `EverythingVS_Setup_v3.5.0_x64.exe`.

   * *Note:* If Windows SmartScreen displays a warning (because the open-source binary is unsigned), click **More info** → **Run anyway**.

3. Choose **English** or **العربية (Arabic)** in the setup wizard, follow the prompts, and launch EverythingVS from the Desktop or Start Menu.

4. Approve the Administrator (UAC) prompt on launch so EverythingVS can read NTFS Master File Tables directly.

### Option 2: Portable Version (No Installation)

1. Open the [**Releases page**](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fmohandshukri%2FEverythingVS%2Freleases%2Flatest).

2. Download `EverythingVS-x64.zip` (or `EverythingVS-Win32.zip` for 32-bit Windows).

3. Extract the archive and run `EverythingVS.exe`.

### التثبيت بالعربية (التحميل السريع)

1. اضغط على زر [**Download Windows Installer (.exe)**](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fmohandshukri%2FEverythingVS%2Freleases%2Flatest%2Fdownload%2FEverythingVS_Setup_v3.5.0_x64.exe) في الأعلى لتحميل ملف التثبيت المباشر.

2. شغّل الملف `EverythingVS_Setup_v3.5.0_x64.exe` (إذا ظهرت رسالة حماية Windows SmartScreen، اضغط **معلومات إضافية / More info** ثم **التشغيل على أي حال / Run anyway**).

3. اختر اللغة (**العربية** أو **English**) وأكمل التثبيت كأي برنامج ويندوز عادي، ووافق على صلاحيات المسؤول (UAC) عند التشغيل لفهرسة أقراص NTFS فورياً.

## Key Features

* **Ultra-Fast Real-Time Indexing & Live Monitoring (`IndexEngine` + `NtfsMftParser`)**

  * **Raw NTFS `$MFT` Binary Parser**: Reads `$MFT` Data Runs directly via aligned 4 MB sequential reads across all fixed NTFS drives (`C:`, `D:`, `E:`, `F:`, ...) simultaneously, capturing **100% of Hard Links** (including `WinSxS` and `SystemApps`) while skipping DOS 8.3 short-name aliases.

  * **Automatic Fallback Chain**: Seamlessly falls back from Raw `$MFT` → `FSCTL_ENUM_USN_DATA` → 4-thread `FindFirstFileExW` (`\\?\` long-path support) for exFAT/FAT32 or non-NTFS volumes.

  * **Real-Time Live File Watcher (`ReadDirectoryChangesW`)**: Monitors all fixed drives asynchronously so newly created, renamed, or deleted files appear instantaneously (`[NTFS MFT • Live]`).

  * **Instant Startup Cache (`Everything.db`, `EEV5`)**: Compact binary cache with strict bounds validation and post-index working-set trimming.

  * **Zero-Stall Async Metadata Worker**: Lazily populates *Size* and *Date Modified* off the UI thread so scrolling secondary HDDs never stalls.

* **Cost-Based Query Optimizer & Multi-Core Search (`SearchEngine`)**

  * **Smart Term Reordering**: Evaluates cheap selective filters (`folder:`, `size:`, `ext:`, filename, wildcard) before expensive `path:` and `regex:` terms.

  * **Zero-Allocation `path:` Traversal**: Walks parent folder chains directly in memory without heap allocations.

  * Boolean operators: space-separated `AND`, `|` (`OR`), `!` (`NOT`), `"exact phrase"`, and `*` / `?` wildcards.

  * Functions: `ext:`, `folder:`, `file:`, `size:>10mb`, `path:`, `parent:`, `regex:`.

  * Live toggles: Match Case (`Ctrl+I`), Match Whole Word (`Ctrl+B`), Match Path (`Ctrl+U`), Regex (`Ctrl+R`).

  * Built-in category filters: Everything, Audio, Compressed, Document, Executable, Folder, Picture, Video.

* **Effortless UI Copying & File Actions (`MainWindow`)**

  * **One-Click Top Action Bar**: **Copy File**, **Copy Path**, and **Open Folder** buttons right beside the search bar.

  * **Real Windows File Copy (`CF_HDROP`)**: Press `Ctrl+C` or click **Copy File** to copy actual files/folders to the clipboard and paste (`Ctrl+V`) directly into File Explorer, Desktop, or any app.

  * **Text Copy Modes**: Copy full path (`Ctrl+Shift+C`), file name, or parent folder path with instant status-bar toast feedback.

* **Modern Native Win32 UI**

  * Virtual `SysListView32` (`LVS_OWNERDATA`) displaying 1,000,000+ rows smoothly with real Windows Shell icons and Per-Monitor High-DPI support.

  * **Native Dark Mode (`Ctrl+D`)** with immersive Windows 10/11 dark titlebar (`DwmSetWindowAttribute`).

  * **Bilingual Interface**: Instant switch between **English** and **Arabic (العربية)** via *View → Language*.

  * Export results to **EFU / CSV** (`Ctrl+S`), Recycle Bin delete, Shell Properties, Fullscreen (`F11`), Always on Top, and System Tray integration.

* **Built-in Localhost HTTP & JSON API (`HttpServer`)**

  * Disabled by default (`allow_http_server=0`), toggleable anytime from *Tools → HTTP Server*.

  * Binds strictly to `127.0.0.1` with responsive Dark/Light web UI, 1-click Copy Path buttons, and a JSON endpoint:

    ```
    http://127.0.0.1:8080/?search=ext:pdf&json=1&count=100
    
    ```

## Keyboard Shortcuts

| Shortcut | Action | 
| ----- | ----- | 
| `Ctrl+C` | Copy selected file(s) to clipboard (`CF_HDROP`) | 
| `Ctrl+Shift+C` | Copy full path(s) to clipboard | 
| `Enter` / `Double-Click` | Open selected file or folder | 
| `Ctrl+Enter` | Open containing folder in File Explorer | 
| `Alt+Enter` | Show Windows Properties dialog | 
| `Del` | Move selected item(s) to Recycle Bin | 
| `Ctrl+D` | Toggle Dark Mode | 
| `Ctrl+S` | Export results to EFU / CSV | 
| `Ctrl+I` / `Ctrl+B` / `Ctrl+U` / `Ctrl+R` | Toggle Case / Whole Word / Path / Regex | 
| `F5` / `F11` | Refresh / Toggle Fullscreen | 
| `Esc` | Clear search box or hide to System Tray | 

## Search Syntax Examples

```
report 2026                 # Contains both "report" AND "2026"
.jpg|.png|.webp             # Matches any of the three extensions
ext:mp4;mkv size:>100mb     # Videos larger than 100 MB
folder: projects !backup    # Folders containing "projects" excluding "backup"
path:Documents *.docx       # Word documents inside any Documents path
regex:^IMG_\d{8}\.jpg$      # Regular expression match

```

## Architecture

EverythingVS avoids per-entry heap allocations by storing all indexed objects in two contiguous flat buffers (`IndexCore`):

* `entries`: packed **32-byte** `CompactEntry` structs referencing parent folder indices.

* `nameArena`: a **single compact UTF-8** string arena (`std::vector<char>`) paired with a 256-byte ASCII case-folding table and full Unicode/Arabic support — cutting string memory usage by \~75% compared to dual UTF-16 arenas.

* Immutable `std::shared_ptr<const IndexCore>` snapshots paired with a lightweight live-delta overlay allow lock-free multi-core linear scanning with instant generation-based cancellation on every keystroke.

```
EverythingVS/
├── src/
│   ├── main.cpp            # Win32 entry point & accelerator message loop
│   ├── MainWindow.h/.cpp   # Virtual ListView, UI Copy (CF_HDROP), Dark Mode, AR/EN UI
│   ├── NtfsMftParser.h     # Pure C++20 Raw NTFS $MFT & Hard-Link binary parser
│   ├── IndexEngine.h/.cpp  # Parallel Raw MFT/USN scanner, live watcher & Everything.db cache
│   ├── SearchEngine.h/.cpp # Cost-based query optimizer, zero-alloc path:, wildcards & regex
│   ├── HttpServer.h/.cpp   # Localhost HTTP web UI & JSON API server
│   ├── Config.h/.cpp       # Everything.ini persistence
│   ├── EverythingVS.rc     # Menus, accelerators, icon & version metadata
│   └── resource.h          # Control & menu command IDs
├── installer/
│   ├── EverythingVS.iss    # Inno Setup 6 bilingual (EN/AR) Windows installer script
│   └── install_payload.ps1 # Standalone PowerShell fallback installer payload
├── .github/workflows/      # Automated Windows CI & Release packaging (.exe + x64/Win32 ZIP)
├── EverythingVS.sln        # Visual Studio 2022 Solution
├── EverythingVS.vcxproj    # MSBuild C++20 project (zero external dependencies)
├── Everything.ini          # Default configuration
├── build.bat               # One-click CLI build script
└── build_installer.bat     # Local Windows Setup (.exe) builder

```

## Building from Source

### Requirements

* Windows 10 or Windows 11

* **Visual Studio 2022** with the **Desktop development with C++** workload

* *(Optional)* **Inno Setup 6** to build the `.exe` installer locally

### Build via Visual Studio

1. Open `EverythingVS.sln` in Visual Studio 2022.

2. Select **`Release | x64`** (or **`Release | Win32`**) and press **`Ctrl+Shift+B`**.

3. Run `bin\x64\Release\EverythingVS.exe`.

### Build via Command Line

```
build.bat Release x64

```

### Build the Windows Installer Locally

```
build_installer.bat

```

## Disclaimer

EverythingVS is an independent, clean-room open-source C++20 Win32 implementation inspired by instant NTFS desktop file search utilities. It is not affiliated with or endorsed by voidtools.

## License

Released under the [MIT License](https://www.google.com/search?q=LICENSE).