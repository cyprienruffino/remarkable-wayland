# remarkable-wayland

A Wayland compositor that runs inside an [AppLoad](https://github.com/asivery/rm-appload)
window on the reMarkable Paper Pro and Paper Pro Move. It runs one GUI
application (GTK, Qt, SDL, anything that speaks Wayland) and shows it on the
e-ink screen, with AppLoad's title bar still there.

```
remarkable-wayland [-s scale] [-r refresh] [-v] [--] app [args...]
remarkable-wayland [-s scale] [-r refresh] [-v] -L fd
```

The compositor starts the app, and exits when the app does. With `-L`, it
serves the clients of a listening socket it was given instead, and exits
once the last one is gone: that's how a terminal runs the GUI apps started
in its shell (see reTerm below).

## How it works

- wlroots composites the app's windows in software (pixman) on a headless
  output the size of the screen. There is no GPU on these tablets to use.
- Each frame is compared with what is already on screen. Only the
  rectangles that changed are copied into AppLoad's framebuffer and sent for a
  refresh, so a blinking cursor refreshes a cursor, even when the app redraws
  its whole window.
- The app is maximised. Its dialogs are centred above it and its menus
  stay on screen. Apps are told the compositor draws their decorations,
  which it doesn't: AppLoad's title bar is the window's.
- Touch becomes Wayland touch. The pen acts as a mouse: the tip is the left
  button.
- A Type Folio is read directly from its input device, with the layout it
  reports, as AppLoad does not pass keys on.
- AppLoad's on-screen keyboard types too, as a US keyboard.
- The output turns with the screen, when AppLoad says it rotated.
- `-s` sets the scale (2 by default, 1 to 4).
- `-r` sets how the screen refreshes: `auto` (the default), or one of
  AppLoad's modes for everything: `ui`, `content`, `fast`, `animate`,
  `ufast`. In `auto`, changes are refreshed as the UI is, until they keep
  coming for a while (scrolling, typing): those are refreshed fast, and once
  they stop, the area is refreshed again cleanly.

The compositor sets the usual variables to make toolkits use Wayland
and software rendering (`GDK_BACKEND`, `QT_QPA_PLATFORM`, `SDL_VIDEODRIVER`,
`GSK_RENDERER=cairo`, ...), unless they are already set, and removes
xochitl's own Qt settings, which AppLoad passes on.

## AppLoad entry

AppLoad starts it with a `qtfb` entry, in a folder of its own under
`~/xovi/exthome/appload/`:

`external.manifest.json`:

```json
{
  "name": "GTK demo",
  "application": "/path/to/remarkable-wayland",
  "args": ["--", "gtk4-demo"],
  "qtfb": true,
  "supportsRotation": true,
  "supportsVirtualKeyboard": true
}
```

`supportsRotation` lets AppLoad tell the compositor when the screen turns,
and `supportsVirtualKeyboard` adds AppLoad's keyboard to the window.

## With reNix

The flake's home-manager module makes AppLoad apps of GUI apps, alongside
[reNix](https://github.com/cyprienruffino/reNix)'s modules
(`remarkable-wayland.homeModules.default`):

```nix
programs.remarkable-wayland = {
  enable = true;
  apps.featherpad = {
    name = "FeatherPad";
    command = [ "${pkgs.featherpad}/bin/featherpad" ];
  };
};
```

Each app takes `name`, `command`, and optionally `icon` (a PNG), `scale`,
`refresh`, `rotation` (true), `keyboard` (AppLoad's, true) and
`environment`.

The module also adds a launcher to AppLoad, "GUI apps" (`launcher.enable`,
`launcher.name`): it lists the GUI apps installed (their `.desktop` files,
from `home.packages` or `nix profile install`), and the app tapped takes
its place, so only the app is in memory.

## In reTerm

With [reTerm](https://github.com/cyprienruffino/reTerm)'s module too, GUI
apps started in reTerm's shell run in the compositor (`reterm`, true): reTerm
listens on a Wayland socket, and the first app to connect starts the
compositor on it, in reTerm's window. The app takes the window until the
last app quits; then reTerm is back, with the shell where it was. The keys
are the app's meanwhile.

```
$ nix profile install nixpkgs#featherpad
$ featherpad
```

## Building

With Nix, `nix build` here, or `package.nix` with `callPackage`
(`launcher/package.nix` for the launcher). The compositor needs wlroots
0.19, wayland, wayland-protocols, xkbcommon, pixman and libdrm (headers
only), the launcher GTK 4. Otherwise, in each folder:

```
meson setup build
ninja -C build
```

`tools/fake-appload.py` stands in for AppLoad on a PC: it serves a Paper
Pro framebuffer, logs the refreshed rectangles, saves the screen as an image,
and sends the taps, keys and rotations typed on its input.

## Not yet

- Pen pressure and tilt (the tablet protocol)
- Several apps at once

## License

MIT. Started from tinywl, wlroots' example compositor (CC0).
