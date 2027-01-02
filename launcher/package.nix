# remarkable-wayland-appload-launcher, for callPackage: the GUI apps installed, as a
# list to tap, run in remarkable-wayland-appload. A package of its own: the
# compositor needn't bring GTK.
{
  lib,
  stdenv,
  meson,
  ninja,
  pkg-config,
  gtk4,
}:

stdenv.mkDerivation {
  pname = "remarkable-wayland-appload-launcher";
  version = "0.1.3";

  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./meson.build
      ./launcher.c
      ./settings.c
      ./settings.h
    ];
  };

  strictDeps = true;
  nativeBuildInputs = [
    meson
    ninja
    pkg-config
  ];
  buildInputs = [ gtk4 ];

  meta = {
    description = "The GUI apps installed, as a list to tap, in remarkable-wayland-appload";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
    mainProgram = "remarkable-wayland-appload-launcher";
  };
}
