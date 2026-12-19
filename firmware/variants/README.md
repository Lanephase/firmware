`variants.json` defines every build variant: its sdkconfig fragment (layered on
top of the board fragment), receiver profile, CMake settings, signing product,
release image modes and CI selection. Select one with `LP_VARIANT=<name>`.
Add a variant there and in nothing else. Variants are not catalog entries. See
[Boards and variants](../README.md#boards-and-variants) for their meaning.
