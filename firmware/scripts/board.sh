# Sourced by build.sh and flash.sh. scripts/variants.py validates LP_BOARD
# (default: xiao-esp32c5) and LP_VARIANT against boards/ and
# variants/variants.json and sets board, variant, suffix, build_dir, signed and
# idf_args. Every board and variant gets its own build directory and sdkconfig.
selection="$(python3 scripts/variants.py shell)" || exit 2
eval "$selection"
