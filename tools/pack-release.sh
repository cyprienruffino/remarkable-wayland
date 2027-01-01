#!/usr/bin/env bash
# Packs the release archives, to install without Nix: the compositor, in
# /home/root/.local/share/remarkable-wayland, and the launcher's AppLoad
# app, each with its libraries (bundle-nix-app, from reNix-devtools) and
# the data it looks for next to itself.
#
#   tools/pack-release.sh COMPOSITOR LAUNCHER OUTDIR [SUFFIX]
#
# COMPOSITOR and LAUNCHER: the packages' store paths. Writes
# remarkable-wayland-SUFFIX.tar.gz and remarkable-wayland-launcher-SUFFIX.tar.gz
# (SUFFIX: aarch64 by default).
set -euo pipefail
compositor=$1 launcher=$2 out=$3 suffix=${4:-aarch64}
compositor_prefix=/home/root/.local/share/remarkable-wayland
launcher_prefix=/home/root/xovi/exthome/appload/remarkable-wayland-launcher

stage=$(mktemp -d)
trap 'chmod -R u+w "$stage"; rm -rf "$stage"' EXIT
in_closure() { nix-store -qR "$1" | grep -m1 -- "-$2-[0-9]"; }

# The compositor, with the keyboard layouts its xkbcommon would look for
# in the store
xkb=$(in_closure "$compositor" xkeyboard-config)/share/X11/xkb
bundle-nix-app --add "$xkb:share/X11/xkb" "$compositor" "$stage/remarkable-wayland" "$compositor_prefix"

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
    "$launcher" "$stage/remarkable-wayland-launcher" "$launcher_prefix"
cat > "$stage/remarkable-wayland-launcher/external.manifest.json" <<JSON
{
  "name": "GUI apps",
  "application": "$compositor_prefix/bin/remarkable-wayland",
  "args": ["--", "$launcher_prefix/bin/remarkable-wayland-launcher"],
  "qtfb": true,
  "supportsRotation": true,
  "supportsVirtualKeyboard": true
}
JSON

mkdir -p "$out"
tar --owner=0 --group=0 -czf "$out/remarkable-wayland-$suffix.tar.gz" -C "$stage" remarkable-wayland
tar --owner=0 --group=0 -czf "$out/remarkable-wayland-launcher-$suffix.tar.gz" -C "$stage" remarkable-wayland-launcher
