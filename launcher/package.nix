# remarkable-wayland-launcher, for callPackage: the GUI apps installed, as a
# list to tap, run in remarkable-wayland. A package of its own: the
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
  pname = "remarkable-wayland-launcher";
  version = "0.1.0";

  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./meson.build
      ./launcher.c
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
    description = "The GUI apps installed, as a list to tap, in remarkable-wayland";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
    mainProgram = "remarkable-wayland-launcher";
  };
}
