# Use the same nixpkgs snapshot as the HOSQ reference build.
let
  src = builtins.fetchTarball {
    url = "https://github.com/NixOS/nixpkgs/archive/27198194e52129ccd8e845e7d5911911e7fea7d7.tar.gz";
    sha256 = "1xhwiwbsxs3dj8kl9410qhh67f95wzrb5dzvdpga0gf7v5dry8rn";
  };
  pkgs = import src {};
in with pkgs; [
  ctre re2.dev re2 abseil-cpp.dev pcre2.dev pcre2.out rure.dev rure vectorscan
]
