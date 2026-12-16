# Sourced by build.sh and flash.sh. Reads LP_BOARD (default: xiao-esp32c5) and
# LP_VARIANT (optional) and sets build_dir and idf_args for idf.py. Board and
# variant builds get separate sdkconfig files, including inside the Nix root.
default_board=xiao-esp32c5
board="${LP_BOARD:-$default_board}"
variant="${LP_VARIANT:-}"

list_names() { for f in "$1"/*.defaults; do basename "$f" .defaults; done | paste -sd' ' -; }
if [[ ! "$board" =~ ^[a-z0-9-]+$ || ! -f "boards/$board.defaults" ]]; then
  echo "Unknown LP_BOARD '$board'. Available: $(list_names boards)" >&2
  exit 2
fi
defaults="sdkconfig.defaults;boards/$board.defaults"
suffix=""
variant_suffix=""
[[ "$board" == "$default_board" ]] || suffix="-$board"
if [[ -n "$variant" ]]; then
  if [[ ! "$variant" =~ ^[a-z0-9-]+$ || ! -f "variants/$variant.defaults" ]]; then
    echo "Unknown LP_VARIANT '$variant'. Available: $(list_names variants)" >&2
    exit 2
  fi
  defaults="$defaults;variants/$variant.defaults"
  variant_suffix="+$variant"
  suffix="$suffix$variant_suffix"
fi
build_dir="build$suffix"
if [[ -n "${LP_BUILD_ROOT:-}" ]]; then
  build_dir="$LP_BUILD_ROOT/$board$variant_suffix"
fi
build_dir="${LP_BUILD_DIR:-$build_dir}"
mkdir -p "$build_dir"
build_dir="$(cd "$build_dir" && pwd)"
idf_args=(-B "$build_dir" -D IDF_TARGET=esp32c5 -D "SDKCONFIG=$build_dir/sdkconfig" -D "SDKCONFIG_DEFAULTS=$defaults")
if [[ "$variant" == production ]]; then
  idf_args+=(-D "LP_PRODUCTION_BOARD=$board")
elif [[ "$variant" == lab ]]; then
  idf_args+=(-D "LP_OPEN_BOARD=$board" -D "LP_LAB_BOARD=$board")
elif [[ "$variant" == open-ota ]]; then
  idf_args+=(-D "LP_OPEN_BOARD=$board")
fi
