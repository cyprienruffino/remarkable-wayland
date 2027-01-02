#!/usr/bin/env bash
# Packs the release archives, to install without Nix: the compositor, in
# /home/root/.local/share/remarkable-wayland-appload, and the launcher's AppLoad
# app, each with its libraries (bundle-nix-app, from reNix-devtools) and
# the data it looks for next to itself.
#
#   tools/pack-release.sh COMPOSITOR LAUNCHER OUTDIR
#
# COMPOSITOR and LAUNCHER: the packages' store paths. Writes
# remarkable-wayland-appload-ARCH.tar.gz and remarkable-wayland-appload-launcher-ARCH.tar.gz,
# ARCH being the programs' architecture (aarch64 for the tablets).
set -euo pipefail
compositor=$1 launcher=$2 out=$3

# The architecture, from the ELF header's machine field
arch_of() {
    case "$(od -An -tx1 -j18 -N2 "$1" | tr -d ' \n')" in
    b700) echo aarch64 ;;
    3e00) echo x86_64 ;;
    *) echo "pack-release: $1: unknown architecture" >&2; return 1 ;;
    esac
}
suffix=$(arch_of "$compositor/bin/remarkable-wayland-appload")
if [ "$(arch_of "$launcher/bin/remarkable-wayland-appload-launcher")" != "$suffix" ]; then
    echo "pack-release: the compositor and the launcher are for different architectures" >&2
    exit 1
fi
compositor_prefix=/home/root/.local/share/remarkable-wayland-appload
launcher_prefix=/home/root/xovi/exthome/appload/remarkable-wayland-appload-launcher

stage=$(mktemp -d)
trap 'chmod -R u+w "$stage"; rm -rf "$stage"' EXIT
in_closure() { nix-store -qR "$1" | grep -m1 -- "-$2-[0-9]"; }

# The compositor, with the keyboard layouts its xkbcommon would look for
# in the store
xkb=$(in_closure "$compositor" xkeyboard-config)/share/X11/xkb
bundle-nix-app --add "$xkb:share/X11/xkb" "$compositor" "$stage/remarkable-wayland-appload" "$compositor_prefix"

# The launcher, with GTK's settings schemas, a fontconfig config for the
# system's fonts, and its AppLoad entry, which runs it in the compositor
schemas=$(echo "$(in_closure "$launcher" gtk4)"/share/gsettings-schemas/*/glib-2.0/schemas)
cat > "$stage/fonts.conf" <<CONF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<fontconfig>
  <include ignore_missing="yes">/etc/fonts/fonts.conf</include>
  <dir>/usr/share/fonts</dir>
  <cachedir>/home/root/.cache/fontconfig</cachedir>
</fontconfig>
CONF
bundle-nix-app --add "$schemas:share/glib-2.0/schemas" --add "$stage/fonts.conf:etc/fonts/fonts.conf" \
    "$launcher" "$stage/remarkable-wayland-appload-launcher" "$launcher_prefix"
cat > "$stage/remarkable-wayland-appload-launcher/external.manifest.json" <<JSON
{
  "name": "GUI apps",
  "application": "$compositor_prefix/bin/remarkable-wayland-appload",
  "args": ["--", "$launcher_prefix/bin/remarkable-wayland-appload-launcher"],
  "qtfb": true,
  "supportsRotation": true,
  "supportsVirtualKeyboard": true
}
JSON

mkdir -p "$out"
tar --owner=0 --group=0 -czf "$out/remarkable-wayland-appload-$suffix.tar.gz" -C "$stage" remarkable-wayland-appload
tar --owner=0 --group=0 -czf "$out/remarkable-wayland-appload-launcher-$suffix.tar.gz" -C "$stage" remarkable-wayland-appload-launcher
