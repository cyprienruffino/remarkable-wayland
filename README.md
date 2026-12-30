# remarkable-wayland

A Wayland compositor that runs inside an [AppLoad](https://github.com/asivery/rm-appload)
window on the reMarkable Paper Pro and Paper Pro Move. It runs one GUI
application (GTK, Qt, SDL, anything that speaks Wayland) and shows it on the
e-ink screen, with AppLoad's title bar still there.

```
remarkable-wayland [-s scale] [-v] [--] app [args...]
```

The compositor starts the app, and exits when the app does.

## How it works

- wlroots composites the app's windows in software (pixman) on a headless
  output the size of the screen. There is no GPU on these tablets to use.
- Each frame is compared with what is already on screen. Only the
  rectangles that changed are copied into AppLoad's framebuffer and sent for a
  refresh, so a blinking cursor refreshes a cursor, even when the app redraws
  its whole window.
- The app is maximised. Its dialogs are centred above it and its menus
  stay on screen.
- Touch becomes Wayland touch. The pen acts as a mouse: the tip is the left
  button.
- A Type Folio is read directly from its input device, with the layout it
  reports, as AppLoad does not pass keys on.
- `-s` sets the scale (2 by default, 1 to 4).

The compositor sets the usual variables to make toolkits use Wayland
and software rendering (`GDK_BACKEND`, `QT_QPA_PLATFORM`, `SDL_VIDEODRIVER`,
`GSK_RENDERER=cairo`, ...), unless they are already set.

## AppLoad entry

AppLoad starts it with a `qtfb` entry, in a folder of its own under
`~/xovi/exthome/appload/`:

`external.manifest.json`:

```json
{
  "name": "GTK demo",
  "application": "run.sh",
  "qtfb": true
}
```

`run.sh`:

```sh
#!/bin/sh
exec remarkable-wayland -- gtk4-demo
```

## Building

With Nix, `package.nix` builds it with `callPackage`. It needs wlroots 0.19,
wayland, wayland-protocols, xkbcommon, pixman and libdrm (headers only).
Otherwise:

```
meson setup build
ninja -C build
```

`tools/fake-appload.py` stands in for AppLoad on a PC: it serves a Paper
Pro framebuffer, logs the refreshed rectangles, saves the screen as an image,
and sends taps typed on its input.

## Not yet

- Rotation
- An on-screen keyboard
- Choosing the refresh mode per app
- Pen pressure and tilt (the tablet protocol)
- Several apps at once

## License

MIT. Started from tinywl, wlroots' example compositor (CC0).
