{
  description = "Development tools for rexc";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

  outputs = { nixpkgs, ... }:
    let
      systems = [ "aarch64-darwin" "x86_64-darwin" "aarch64-linux" "x86_64-linux" ];
    in {
      devShells = nixpkgs.lib.genAttrs systems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in {
          default = (pkgs.mkShell.override { stdenv = pkgs.clangStdenv; }) {
            packages = with pkgs; [
              clang-tools
              cmake
              ninja
              git
              (python3.withPackages (ps: [ ps.markdown ps.pygments ]))
            ];
            CMAKE_EXPORT_COMPILE_COMMANDS = "ON";
            # Local benchmarks deliberately target the host CPU.
            shellHook = "unset NIX_ENFORCE_NO_NATIVE";
          };
        });
    };
}
