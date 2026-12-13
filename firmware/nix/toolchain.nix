{ pkgs }:
let
  downloads = {
    x86_64-linux = {
      arch = "x86_64";
      sha256 = "ace5aae6afe98f754947be043d40173e2e22ace57754b11a394b7238eefa01cf";
    };
    aarch64-linux = {
      arch = "aarch64";
      sha256 = "90cccb3ef035f016836dd7c292528b27333a716d42b9361a68005d178c0f70bf";
    };
  };
  download = downloads.${pkgs.stdenv.hostPlatform.system};
in
pkgs.stdenvNoCC.mkDerivation {
  pname = "riscv32-esp-elf";
  version = "15.2.0_20251204";
  # URLs and SHA-256 values are from tools/tools.json at the pinned IDF revision.
  src = pkgs.fetchurl {
    url = "https://github.com/espressif/crosstool-NG/releases/download/esp-15.2.0_20251204/riscv32-esp-elf-15.2.0_20251204-${download.arch}-linux-gnu.tar.xz";
    inherit (download) sha256;
  };
  nativeBuildInputs = [ pkgs.autoPatchelfHook ];
  buildInputs = [ pkgs.stdenv.cc.cc.lib ];
  dontConfigure = true;
  dontBuild = true;
  installPhase = ''
    runHook preInstall
    mkdir -p "$out"
    cp -a . "$out/"
    runHook postInstall
  '';
  # Patching target ELF objects would corrupt embedded libraries. autoPatchelf
  # processes only ELF files for the host architecture.
  dontStrip = true;
  meta.platforms = [ "x86_64-linux" "aarch64-linux" ];
}
