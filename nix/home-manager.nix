# remarkable-wayland-appload's home-manager module, for reNix
# (https://github.com/cyprienruffino/reNix), as the flake's homeModules.default:
#
#   programs.remarkable-wayland-appload = {
#     enable = true;
#     apps.gtk-demo = {
#       name = "GTK demo";
#       command = [ "${pkgs.gtk4.dev}/bin/gtk4-demo" ];
#     };
#   };
#
# Each app becomes an AppLoad app, ~/xovi/exthome/appload/<attribute name>,
# which runs it in remarkable-wayland-appload. So does the launcher (launcher.enable),
# which lists the GUI apps installed, home.packages and the Nix profile's.
# With reTerm's module, GUI apps started in reTerm's shell run in the
# compositor too (reterm). reNix builds the compositor and the launcher
# (packages: the flake's renixPackages); the apps come from nixpkgs.
{ packages }:

{ config, lib, options, pkgs, ... }:

let
  cfg = config.programs.remarkable-wayland-appload;

  app = lib.types.submodule ({ name, ... }: {
    options = {
      name = lib.mkOption {
        type = lib.types.str;
        default = name;
        description = "The app's name in AppLoad";
      };
      command = lib.mkOption {
        type = lib.types.coercedTo lib.types.str lib.toList (lib.types.nonEmptyListOf lib.types.str);
        example = lib.literalExpression ''[ "''${pkgs.gtk4.dev}/bin/gtk4-demo" ]'';
        description = "The app's command line: a program and its arguments";
      };
      icon = lib.mkOption {
        type = lib.types.nullOr lib.types.path;
        default = null;
        description = "The app's icon in AppLoad, a PNG; AppLoad's own without";
      };
      scale = lib.mkOption {
        type = lib.types.nullOr (lib.types.numbers.between 1 4);
        default = null;
        description = ''
          The output's scale: how large the app draws. By default the one in
          the launcher's settings, which is 2, or 1.75 on the Paper Pro Move,
          unless changed
        '';
      };
      refresh = lib.mkOption {
        type = lib.types.nullOr (lib.types.enum [ "auto" "ui" "content" "fast" "animate" "ufast" ]);
        default = null;
        description = ''
          How the screen refreshes: auto refreshes as the UI until changes
          keep coming (scrolling, typing), then fast, and cleanly again once
          they stop. The others are AppLoad's modes, for everything. By
          default the one in the launcher's settings, auto unless changed.
        '';
      };
      rotation = lib.mkOption {
        type = lib.types.bool;
        default = true;
        description = "Whether the app turns with the screen";
      };
      keyboard = lib.mkOption {
        type = lib.types.bool;
        default = true;
        description = "Whether AppLoad shows its on-screen keyboard with the app";
      };
      environment = lib.mkOption {
        type = lib.types.attrsOf lib.types.str;
        default = { };
        example = { GTK_THEME = "Adwaita"; };
        description = "Environment variables for the app (and the compositor)";
      };
    };
  });

  manifest = a: {
    inherit (a) name;
    application = lib.getExe cfg.package;
    args = lib.optionals (a.scale != null) [ "-s" (toString a.scale) ]
      ++ lib.optionals (a.refresh != null) [ "-r" a.refresh ]
      ++ [ "--" ] ++ a.command;
    qtfb = true;
    supportsRotation = a.rotation;
    supportsVirtualKeyboard = a.keyboard;
  } // lib.optionalAttrs (a.environment != { }) { inherit (a) environment; };

  folder = id: a: pkgs.runCommandLocal "appload-${id}" {
    manifest = builtins.toJSON (manifest a);
    passAsFile = [ "manifest" ];
  } ''
    mkdir $out
    cp "$manifestPath" $out/external.manifest.json
    ${lib.optionalString (a.icon != null) "cp ${a.icon} $out/icon.png"}
  '';
in
{
  options.programs.remarkable-wayland-appload = {
    enable = lib.mkEnableOption "remarkable-wayland-appload, a Wayland compositor for GUI apps in AppLoad";
    package = lib.mkOption {
      type = lib.types.package;
      default = config.remarkable.packages.remarkable-wayland-appload.package;
      defaultText = lib.literalMD "reNix's build of package.nix";
      description = "The compositor";
    };
    apps = lib.mkOption {
      type = lib.types.attrsOf app;
      default = { };
      description = "GUI apps, each an AppLoad app, by the name of its folder";
    };
    launcher = {
      enable = lib.mkOption {
        type = lib.types.bool;
        default = true;
        description = "Whether AppLoad lists the launcher: the GUI apps installed, to tap";
      };
      name = lib.mkOption {
        type = lib.types.str;
        default = "GUI apps";
        description = "The launcher's name in AppLoad";
      };
      package = lib.mkOption {
        type = lib.types.package;
        default = config.remarkable.packages.remarkable-wayland-appload-launcher.package;
        defaultText = lib.literalMD "reNix's build of launcher/package.nix";
        description = "The launcher";
      };
    };
    reterm = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        Whether GUI apps started in reTerm's shell run in the compositor, in
        reTerm's window until they quit (with reTerm's module)
      '';
    };
  };

  config = lib.mkIf cfg.enable (lib.mkMerge [
    {
      remarkable.packages = packages;
      remarkable.appload.apps = lib.mapAttrs (id: a: { package = folder id a; })
        (cfg.apps // lib.optionalAttrs cfg.launcher.enable {
          remarkable-wayland-appload-launcher = {
            inherit (cfg.launcher) name;
            command = [ (lib.getExe cfg.launcher.package) ];
            scale = null;
            refresh = null;
            rotation = true;
            keyboard = true;
            environment = { };
            icon = null;
          };
        });
    }
    # reTerm's setting is the compositor's path in the profile, not in the
    # store: a generated file mustn't name a content-addressed path (reNix
    # builds the compositor so), which evaluating it would need to know
    (lib.optionalAttrs (options.programs ? reterm) (lib.mkIf cfg.reterm {
      home.packages = [ cfg.package ];
      programs.reterm.settings.wayland =
        "${config.home.profileDirectory}/bin/${cfg.package.meta.mainProgram or "remarkable-wayland-appload"}";
    }))
  ]);
}
