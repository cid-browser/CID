<p align="center">
  <img src="assets/cid.png" width="160" alt="CID icon">
</p>

<h1 align="center">CID</h1>

<p align="center"><b>Lightweight Chromium-based web browser</b><br>
Built-in VPN (Tor and WireGuard) · Ad blocker · Chrome extensions</p>

**CID is a lightweight Chromium-based web browser** (via CEF, the Chromium Embedded Framework) for
Linux and Windows. It ships with what other browsers make you find separately: a
browser-only VPN, an ad blocker and Chrome extensions.

## Download

The installers are on the [Releases](../../releases) page:

| System | File | How to install |
|---|---|---|
| Windows 10/11 (64-bit) | `CID-…-windows-x64-instalador.exe` | Run the installer |
| Any Linux | `CID-….flatpak` | `flatpak install --user CID-….flatpak` |

## What makes it different

- **Truly lightweight**: CID tunes Chromium and decides when pages run, so it uses about
  a quarter less memory and CPU than Brave on the same pages (see [Performance](#performance)).
- **Built-in VPN for the browser only**, with no administrator rights and without touching
  the rest of the system:
  - **Tor** out of the box, free and without an account, with a choice of exit country.
  - **Your own WireGuard servers**: import `.conf` files from ProtonVPN, Mullvad, etc.
  - If the tunnel drops, CID cuts the connection instead of carrying on without the VPN, and
    DNS queries also go through the tunnel.
- **Built-in ad blocker**: EasyList, EasyPrivacy, uBlock Origin, Peter Lowe's, HaGeZi Pro and
  EasyList Cookie lists (cookie and consent notices). It blocks requests and hides the
  page elements the lists name, and removes YouTube's ads.
- **Light on resources**: tabs opened in the background (restored session, links from
  the command line) load the first time they are shown, and background tabs are frozen
  shortly after they finish loading, so their scripts stop using CPU.
- **PDF editing**: fill in forms, draw, highlight and add text boxes in the built-in PDF
  viewer, then download the PDF with or without your changes.
- **Chrome extensions**: install them from the Chrome Web Store and manage them in
  `chrome://extensions`; their buttons and popups sit next to the address bar. For an
  even lighter CID (about 10% less CPU), turn them off in Settings → System.

## Building

Requirements: CMake 3.21+, Ninja, a C++20 compiler and **Qt 6.8 or later** (Widgets and
Network). CMake downloads CEF the first time; `-DCEF_ROOT=<folder>` uses one already extracted.

### Linux

Install those tools and the Qt Base, GLib and libX11 development packages from your
distribution (on Fedora: `qt6-qtbase-devel glib2-devel libX11-devel`), then:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/bin/cid
```

It uses the system Qt libraries; CEF goes next to `cid`. The VPN also needs the `tor`
and `wireproxy` programs on the `PATH` or next to `cid`. CID runs on X11, and on XWayland
on a Wayland desktop: only X11 lets Chromium's pages sit inside CID's window.

### Windows

1. Install Qt (the *MSVC 2022 64-bit* component; MinGW does not work, as CEF is built
   with MSVC), Visual Studio 2022 with C++, and CMake.
2. From the *x64 Native Tools Command Prompt*:

```bat
cmake -B build -G Ninja -DCMAKE_PREFIX_PATH=C:\Qt\6.10.1\msvc2022_64
cmake --build build
cmake --install build --prefix %CD%\dist
```

`dist\bin` ends up with `cid.exe`, CEF and the Qt DLLs. Pages run in Chromium's
sandbox: `cid.exe` is CEF's bootstrap, which loads CID from `cid.dll` and `cid_ui.dll`.

### Installers

| Package | How it is built |
|---|---|
| Flatpak | GitHub Actions (`.github/workflows/flatpak.yml`) on every push, or `packaging/flatpak/build-flatpak.sh` → `dist/CID-<version>.flatpak` |
| Fedora RPM | `packaging/fedora/build-rpm.sh` → `dist/rpm/RPMS/x86_64/` |
| Windows | GitHub Actions (`.github/workflows/windows.yml`) on every push: Inno Setup installer, with Tor and wireproxy included |

## Performance

Benchmark (`tools/bench`) on Windows: seven sites opened one after another, like someone
browsing, three rounds with fresh profiles:

| | Load time | Private memory | CPU |
|---|---|---|---|
| Brave | 9.5 s | 1608 MB | 32.5 s |
| CID | 9.0 s | 1179 MB (−27%) | 23.6 s (−27%) |
| CID, Chrome extensions turned off | 9.2 s | 1190 MB (−26%) | 20.5 s (−37%) |

With eight tabs restored at startup, CID loads only the visible one: 269 MB, against
1302 MB for Brave, which loads all eight.

## How it works

The design (processes, tabs, Chrome extensions, requests, VPN) is described in
[docs/architecture.md](docs/architecture.md).

| Folder | Contents |
|---|---|
| `src/` | C++/Qt code: window and tabs (`browserwindow`), pages (`webview`, `engine`, `renderer`), ad blocker (`adblock`, `cosmetic.js`), VPN (`vpn`, `relay`), languages (`language`, `uilanguage`) |
| `src/*.html` | Internal pages: start page, history, bookmarks, extensions and settings |
| `i18n/` | English translation of the UI |
| `assets/` | Icons and application menu entry |
| `packaging/` | Packaging for Flatpak, Fedora and Windows |
| `docs/` | How CID is built |
| `tools/bench/` | Benchmark against Brave |

CID starts Chromium with `--renderer-process-limit=6 --no-pings --disable-domain-reliability` and tunes glibc memory allocation to use less memory.
You can add more Chromium options with the `CID_CHROMIUM_FLAGS` environment variable.
