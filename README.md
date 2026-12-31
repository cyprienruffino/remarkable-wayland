# remarkable-wayland

Run desktop GUI apps (GTK, Qt, SDL, anything that speaks Wayland) on the
reMarkable Paper Pro and Paper Pro Move, in an
[AppLoad](https://github.com/asivery/rm-appload) window.

## Features

- **One app at a time**, maximised, with its dialogs and menus on screen
  and AppLoad's title bar kept.
- **Fast e-ink refresh**: only what changed is refreshed, and scrolling or
  typing switch to a fast mode, cleaned up once they stop.
- **Touch** works as touch, the **pen** as a mouse.
- **Keyboards**: the Type Folio, in the layout it reports, and AppLoad's
  on-screen keyboard.
- **Rotation**: the app turns with the screen.
- **A launcher**, *GUI apps*, that lists the GUI apps installed and opens
  the one you tap.

Not yet: pen pressure and tilt, several apps at once.

## Install

You need a tablet in developer mode, with
[xovi](https://github.com/asivery/xovi) and AppLoad. The easiest way to get
them is [Vellum](https://github.com/vellum-dev/vellum-cli):
`vellum add appload`.

Then, from a PC, with the tablet connected over USB (or use its Wi-Fi
address instead of `10.11.99.1`):

```sh
curl -L https://github.com/cyprienruffino/remarkable-wayland/releases/latest/download/remarkable-wayland-aarch64.tar.gz | ssh root@10.11.99.1 'tar -xzf - -C /home/root/xovi/exthome/appload/'
```

and tap **Reload** in AppLoad's menu: *GUI apps* appears. SSH asks for the
tablet's password, shown in Settings, on the *Copyrights and licenses*
page.

- **Update**: run the same command, with the app closed.
- **Uninstall**: `ssh root@10.11.99.1 rm -r /home/root/xovi/exthome/appload/remarkable-wayland`.

### With reNix

If you use [reNix](https://github.com/cyprienruffino/reNix), add the flake
to your configuration's inputs, `remarkable-wayland.homeModules.default` to
its modules, and:

```nix
programs.remarkable-wayland.enable = true;
home.packages = [ pkgs.featherpad ];   # GUI apps, listed by the launcher
```

## Use

Open *GUI apps* in AppLoad and tap an app. To quit, use the app's own Quit,
or swipe down from the top of the screen and close the window.

### An AppLoad entry for one app

To give an app its own entry in AppLoad, make a folder for it under
`/home/root/xovi/exthome/appload/`, with this `external.manifest.json`:

```json
{
  "name": "FeatherPad",
  "application": "/home/root/xovi/exthome/appload/remarkable-wayland/bin/remarkable-wayland",
  "args": ["--", "featherpad"],
  "qtfb": true,
  "supportsRotation": true,
  "supportsVirtualKeyboard": true
}
```

With reNix, the module does it:

```nix
programs.remarkable-wayland.apps.featherpad = {
  name = "FeatherPad";
  command = [ "${pkgs.featherpad}/bin/featherpad" ];
};
```

### Options

```
remarkable-wayland [-s scale] [-r refresh] [-v] [--] app [args...]
```

- `-s`: the scale, 2 by default (1 to 4).
- `-r`: how the screen refreshes: `auto` (the default), or one of AppLoad's
  modes for everything: `ui`, `content`, `fast`, `animate`, `ufast`.
- `-v`: verbose logs.

## Building

See [docs/development.md](docs/development.md).

## License

MIT. Started from tinywl, wlroots' example compositor (CC0).
