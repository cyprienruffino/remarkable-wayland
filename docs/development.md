# Developing remarkable-wayland-appload

## Options

```
remarkable-wayland-appload [-s scale] [-r refresh] [-v] [--] app [args...]
```

- `-s`: the scale, 1 to 4. By default 2, or 1.75 on the Paper Pro Move.
- `-r`: how the screen refreshes: `auto` (the default), or one of AppLoad's
  modes for everything: `ui`, `content`, `fast`, `animate`, `ufast`.
- `-v`: verbose logs.

## Settings

The launcher's settings page writes
`~/.config/remarkable-wayland-appload/settings.ini` (or under
`$XDG_CONFIG_HOME`). The compositor reads it when it starts and whenever it
changes, so a change applies to the app on screen. `-s`, `-r` and the
`XKB_DEFAULT_LAYOUT` variable win over it.

```ini
[settings]
scale=1.5
refresh=auto
cleanup-delay=1000
typing-cleanup-delay=2000
keyboard-layout=fr
```

- `scale`: `auto`, or as `-s`.
- `refresh`: as `-r`.
- `cleanup-delay`, `typing-cleanup-delay`: in `auto`, the time before the
  clean refresh, in milliseconds (100 to 60000), after the last change and
  after the last letter typed.
- `keyboard-layout`: `auto`, or an XKB layout, for attached keyboards. The
  on-screen keyboard is always `us`.

A key left out has its default, and a value that isn't valid is ignored.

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
- `-s` sets the scale (1 to 4). Apps that support fractional scaling
  (Firefox, GTK 4, Qt 6) draw sharply at a scale like 1.75; others draw at
  the next whole scale and are scaled down, a little blurry. By default it is
  2, or 1.75 on screens narrower than 1200 pixels: on the Move, that gives
  apps 545 pixels of width instead of 477, and Firefox needs about 500.
- `-r` sets how the screen refreshes: `auto` (the default), or one of
  AppLoad's modes for everything: `ui`, `content`, `fast`, `animate`,
  `ufast`. In `auto`, changes are refreshed as the UI is, until they keep
  coming for a while (scrolling, typing): those are refreshed fast, and once
  they stop, the area is refreshed again cleanly. Changes that cover much of
  the screen go fast from their second frame (a scroll animation, a page
  sliding in): a large first frame waits 150 ms for a second one before
  it's refreshed as the UI is. What changes within 1.5 s of typing a letter
  is refreshed fast at once, and cleanly 2 s after the last letter (by default).
  Updates as small as a blinking cursor are sent in the mode there is, and
  start nothing. What flashes is a large area refreshed as the UI is; small
  ones and changes of mode don't.

The compositor sets the usual variables to make toolkits use Wayland
and software rendering (`GDK_BACKEND`, `QT_QPA_PLATFORM`, `SDL_VIDEODRIVER`,
`GSK_RENDERER=cairo`, ...), unless they are already set, and removes
xochitl's own Qt settings, which AppLoad passes on.

## Building

With Nix, `nix build` here, or `package.nix` with `callPackage`
(`launcher/package.nix` for the launcher). The compositor needs wlroots
0.19, wayland, wayland-protocols, xkbcommon, pixman and libdrm (headers
only), the launcher GTK 4. Otherwise, in each folder:

```
meson setup build
ninja -C build
```

To try it on a PC, [reNix-devtools](https://github.com/cyprienruffino/reNix-devtools)'
`qtfb-run` stands in for AppLoad: it gives the compositor a Paper Pro's
framebuffer, prints the refreshed rectangles, takes screenshots, and sends the
taps, keys and rotations typed on its input:

```
qtfb-run --screenshot screen.png build/remarkable-wayland-appload gtk4-widget-factory
```

`tools/typing-test.sh` uses it to type in Firefox, and adds up what was
refreshed in each mode.

## Serving a socket

```
remarkable-wayland-appload [-s scale] [-r refresh] [-v] -L fd
```

With `-L`, the compositor serves the clients of a listening socket it was
given instead of starting an app, and exits once the last one is gone.
reTerm uses it to run the GUI apps started in its shell.
