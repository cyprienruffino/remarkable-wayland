# remarkable-wayland-appload, for callPackage. Cross-compiles like any nixpkgs
# package: build tools in nativeBuildInputs, the tablet's libraries in
# buildInputs. $out/bin/remarkable-wayland-appload; its libraries are in the Nix
# store, so the tablet needs Nix, which reNix installs.
{
  lib,
  stdenv,
  meson,
  ninja,
  pkg-config,
  wayland-scanner,
  wlroots_0_19,
  wayland,
  wayland-protocols,
  libxkbcommon,
  pixman,
  libdrm,
}:

stdenv.mkDerivation {
  pname = "remarkable-wayland-appload";
  version = "0.1.3";

  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./meson.build
      ./src
    ];
  };

  strictDeps = true;
  nativeBuildInputs = [
    meson
    ninja
    pkg-config
    wayland-scanner
  ];
  buildInputs = [
    wlroots_0_19
    wayland
    wayland-protocols
    libxkbcommon
    pixman
    libdrm
  ];

  mesonBuildType = "release";

  meta = {
    description = "A Wayland compositor in an AppLoad window, for the reMarkable Paper Pro family";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
    mainProgram = "remarkable-wayland-appload";
  };
}
