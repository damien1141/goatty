<p align="center">
  <img src="assets/goatty-icon.svg" alt="goatty" width="96">
</p>

# goatty

A minimal terminal emulator written in C. X11 and native Wayland, CPU framebuffer
rendering, no GPU and no language runtime.

<p align="center">
  <img src="assets/screenshot.png" alt="goatty" width="720">
</p>

A fork of [dwmterm](https://github.com/Abs313a/dwmterm).

## Features

- Single-file C implementation, MIT-SHM (X11) or wl_shm (Wayland) presentation
- Backend picked automatically: Wayland when `WAYLAND_DISPLAY` is set, X11 otherwise
- 8192 lines of scrollback by default, configurable up to 262144
- F1 flight recorder: scrub session history, export to asciinema v2
- Truecolor, 256 colors, DEC alternate screen, mouse reporting, SGR/legacy mouse modes
- Kitty keyboard protocol, CSI-u encoding, per-screen flag stacks
- HarfBuzz shaping with ligature support, locale-independent CJK width tables
- Clipboard on both backends: Wayland clipboard + primary selection, X11 selections, OSC 52
- Cursor trail animation, deferred autowrap, CPL/CNL, full pacman multibar compatibility
- Click-to-move cursor via OSC 133 prompt marks
- Config and colors files with SIGUSR1 live reload
- Bundled JetBrainsMono Nerd Font, installed system-wide by `make install`
- WM_CLASS `goatty` / `Goatty` for dwm swallowing and taskbar grouping

## Performance

Measured on one machine, same shell workload:

| Metric | goatty | kitty 0.51 |
|---|---|---|
| Memory (PSS) | ~7 MB | ~98 MB |
| Memory (RSS, typical window) | ~12 MB | ~160 MB |
| Binary | 148 KB stripped | ~35 MB |
| GPU required | no | yes |

## Build

Dependencies: gcc, make, pkg-config, libX11, libXext, freetype2, fontconfig.
Optional for the native Wayland backend: wayland-client, xkbcommon.

Arch:

```sh
sudo pacman -S gcc make pkgconf libx11 libxext freetype2 fontconfig wayland xkbcommon
```

Debian/Ubuntu:

```sh
sudo apt install build-essential pkg-config libx11-dev libxext-dev libfreetype6-dev libfontconfig1-dev libwayland-dev libxkbcommon-dev
```

Fedora:

```sh
sudo dnf install gcc make pkgconf-pkg-config libX11-devel libXext-devel freetype-devel fontconfig-devel wayland-devel libxkbcommon-devel
```

Build and install:

```sh
git clone https://github.com/damien1141/goatty.git
cd goatty
make
sudo make install
```

Remove with `sudo make uninstall`.

## Configuration

User config lives in `~/.config/dwmterm/config`, colors in
`~/.config/dwmterm/colors`. See `config.example` and `colors.example` in the repo.
Send SIGUSR1 to a running goatty to reload the colors without restarting.

Defaults worth knowing:

```
# font_size = 11
# font_family = JetBrainsMono Nerd Font
# cursor_style = bar          # bar, block, underline
# cursor_blink = true
# cursor_trail = 1            # settle ms before a jump animates, 0 = off
# scrollback_lines = 8192
# keybind = super+c = copy
```

## Default keys

| Action | Keys |
|---|---|
| Copy | Ctrl+Shift+C, Super+C, Ctrl+Insert, Super+Insert |
| Paste | Ctrl+Shift+V, Super+V, Shift+Insert, middle click |
| Time machine | F1 or Ctrl+Shift+R, then arrows/hjkl to scrub, e to export |
| Font zoom | Ctrl+Plus / Ctrl+Minus / Ctrl+0 |

## License

MIT. See LICENSE.