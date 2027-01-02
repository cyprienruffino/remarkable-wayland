# remarkable-wayland-appload

Run desktop GUI apps (GTK, Qt, SDL, anything that speaks Wayland) on the
reMarkable Paper Pro and Paper Pro Move, in an
[AppLoad](https://github.com/asivery/rm-appload) window.

<img src="docs/firefox.png" width="400" alt="Firefox"> <img src="docs/featherpad.png" width="400" alt="FeatherPad, a Qt text editor">
<img src="docs/calculator.png" width="400" alt="GNOME Calculator"> <img src="docs/launcher.png" width="400" alt="The GUI apps launcher">

*Firefox, FeatherPad, GNOME Calculator and the launcher, on a Paper Pro.*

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
address instead of `10.11.99.1`), install the compositor:

```sh
curl -L https://github.com/cyprienruffino/remarkable-wayland-appload/releases/latest/download/remarkable-wayland-appload-aarch64.tar.gz | ssh root@10.11.99.1 'mkdir -p /home/root/.local/share && tar -xzf - -C /home/root/.local/share/'
```

and, for the *GUI apps* launcher, its AppLoad app:

```sh
curl -L https://github.com/cyprienruffino/remarkable-wayland-appload/releases/latest/download/remarkable-wayland-appload-launcher-aarch64.tar.gz | ssh root@10.11.99.1 'tar -xzf - -C /home/root/xovi/exthome/appload/'
```

then tap **Reload** in AppLoad's menu. SSH asks for the tablet's password,
shown in Settings, on the *Copyrights and licenses* page. Each comes with
its libraries: the compositor is in `/home/root/.local/share/remarkable-wayland-appload`.

- **Update**: run the same commands, with the apps closed.
- **Uninstall**: `ssh root@10.11.99.1 rm -r /home/root/.local/share/remarkable-wayland-appload /home/root/xovi/exthome/appload/remarkable-wayland-appload-launcher`.

### With reNix

If you use [reNix](https://github.com/cyprienruffino/reNix), add the flake
to your configuration's inputs, `remarkable-wayland-appload.homeModules.default` to
its modules, and:

```nix
programs.remarkable-wayland-appload.enable = true;
home.packages = [ pkgs.featherpad ];   # GUI apps, listed by the launcher
```

## Use

Open *GUI apps* in AppLoad and tap an app. To quit, use the app's own Quit,
or swipe down from the top of the screen and close the window.

### Settings

*Settings*, in the launcher, changes how every app is shown, at once:

- **Size**: how large apps draw.
- **Screen refresh**: automatic (fast while things move, then clean), or one
  of AppLoad's modes for everything.
- **Clean refresh after moving, after typing**: how long the automatic
  refresh waits before it cleans the screen up. Longer flashes less often,
  but leaves traces meanwhile.
- **Keyboard layout**: for the Type Folio, if it isn't the one it reports.

### Bring your own app

Any Wayland app built for the tablet (aarch64 Linux) runs, with its
libraries. The launcher lists the apps that have a `.desktop` file in
`~/.local/share/applications` on the tablet, e.g. `myapp.desktop`:

```ini
[Desktop Entry]
Type=Application
Name=My app
Exec=/home/root/apps/myapp/bin/myapp
Icon=/home/root/apps/myapp/icon.png
```

Apps installed with Nix (`nix profile install nixpkgs#featherpad`) are
listed too. To make an app built with Nix self-contained, with its
libraries in its folder, see `bundle-nix-app` in
[reNix-devtools](https://github.com/cyprienruffino/reNix-devtools).

### An AppLoad entry for one app

To give an app its own entry in AppLoad, make a folder for it under
`/home/root/xovi/exthome/appload/`, with this `external.manifest.json`:

```json
{
  "name": "FeatherPad",
  "application": "/home/root/.local/share/remarkable-wayland-appload/bin/remarkable-wayland-appload",
  "args": ["--", "/home/root/apps/featherpad/bin/featherpad"],
  "qtfb": true,
  "supportsRotation": true,
  "supportsVirtualKeyboard": true
}
```

With reNix, the module does it:

```nix
programs.remarkable-wayland-appload.apps.featherpad = {
  name = "FeatherPad";
  command = [ "${pkgs.featherpad}/bin/featherpad" ];
};
```

### From a terminal

[reTerm](https://github.com/cyprienruffino/reTerm) can run GUI apps from
its shell: type `featherpad`, and the app takes reTerm's window until it
quits. Its README says how to set it up.

## Building

See [docs/development.md](docs/development.md).

## License

MIT. Started from tinywl, wlroots' example compositor (CC0).
