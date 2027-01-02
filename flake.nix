{
  description = "remarkable-wayland: a Wayland compositor inside an AppLoad window, for GUI apps on the reMarkable Paper Pro family";

  inputs.nixpkgs.url = "github:nixos/nixpkgs/nixos-26.05";

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      forAllSystems = lib.genAttrs [
        "x86_64-linux"
        "aarch64-linux"
      ];
    in
    {
      overlays.default = final: prev: {
        remarkable-wayland = final.callPackage ./package.nix { };
        remarkable-wayland-launcher = final.callPackage ./launcher/package.nix { };
      };

      # What reNix builds (remarkable.packages entries): the compositor and
      # the launcher
      renixPackages = {
        remarkable-wayland.recipe = ./package.nix;
        remarkable-wayland-launcher.recipe = ./launcher/package.nix;
      };

      # programs.remarkable-wayland, for reNix's home-manager configurations:
      # import it alongside reNix's modules
      homeModules.default = import ./nix/home-manager.nix { packages = self.renixPackages; };

      packages = forAllSystems (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          pkg = pkgs.callPackage ./package.nix { };
        in
        {
          # On a PC too, with reNix-devtools' qtfb-run standing in for AppLoad
          remarkable-wayland = pkg;
          remarkable-wayland-launcher = pkgs.callPackage ./launcher/package.nix { };
          default = pkg;
        }
      );

      devShells = forAllSystems (system: {
        default = nixpkgs.legacyPackages.${system}.mkShell {
          inputsFrom = [ self.packages.${system}.default ];
        };
      });
    };
}
