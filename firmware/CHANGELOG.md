# Changelog

## [0.25.0](https://github.com/Lanephase/firmware/compare/v0.24.0...v0.25.0) (2026-12-19)


### Features

* **firmware:** add Lab GeoNetworking transmission, hop feedback and DCC telemetry ([#18](https://github.com/Lanephase/firmware/issues/18)) ([8628832](https://github.com/Lanephase/firmware/commit/862883280ab4c4a18dc967d2601edca6ac034c69))
* **firmware:** add receiver RGB settings, harden DCC timing and export host traces ([#19](https://github.com/Lanephase/firmware/issues/19)) ([b017a8e](https://github.com/Lanephase/firmware/commit/b017a8e56fa7f68c10e9af274b04c9a086cae06e))
* **firmware:** add Waveshare touch UI and session-scoped CTG1 replies ([#7](https://github.com/Lanephase/firmware/issues/7)) ([d122382](https://github.com/Lanephase/firmware/commit/d1223821d46fb5b9938acf631a65d9892a18527c))
* **firmware:** deliver authenticated signed BLE OTA ([#5](https://github.com/Lanephase/firmware/issues/5)) ([23a461e](https://github.com/Lanephase/firmware/commit/23a461e0e9167c8bcd5d4dacbc911358b1c620da))
* **firmware:** derive signed board contracts and device controls from the catalog ([#16](https://github.com/Lanephase/firmware/issues/16)) ([1eb543e](https://github.com/Lanephase/firmware/commit/1eb543ea6468f49566d727921df277d555e63b11))
* **firmware:** enable the Waveshare ESP32-C5-LCD-1.47 for releases ([#31](https://github.com/Lanephase/firmware/issues/31)) ([bf780b1](https://github.com/Lanephase/firmware/commit/bf780b109b46bebc4b0144b956227da1d5264ed5))
* **firmware:** negotiate CTG1 capabilities and separate signed OTA profiles ([#13](https://github.com/Lanephase/firmware/issues/13)) ([b920ef7](https://github.com/Lanephase/firmware/commit/b920ef7f8a0b4fe9b3685dc6dbba9bc4740fd712))
* **firmware:** offer the Lab profile on every board ([#28](https://github.com/Lanephase/firmware/issues/28)) ([1175944](https://github.com/Lanephase/firmware/commit/1175944da68fcbe410b95e840a7dd0bcb7377400))
* **firmware:** package signed releases by board and profile ([#15](https://github.com/Lanephase/firmware/issues/15)) ([c83b755](https://github.com/Lanephase/firmware/commit/c83b755f1672e08de6c431febc27afef6d3516fd))
* **firmware:** share 128 KiB NVS, scale OTA slots and separate the receiver repository ([#9](https://github.com/Lanephase/firmware/issues/9)) ([27cc7b4](https://github.com/Lanephase/firmware/commit/27cc7b40b257b9bd6a4a46fcbbf12d148a88a3be))
* **firmware:** support Waveshare LCD 1.47 and classify signed receive traffic ([#17](https://github.com/Lanephase/firmware/issues/17)) ([ded4430](https://github.com/Lanephase/firmware/commit/ded44309ab3ad506a8da350ce1baa5737d0bb80c))
* **receiver:** add localized touch controls and board-specific BLE settings ([#14](https://github.com/Lanephase/firmware/issues/14)) ([0c4df2f](https://github.com/Lanephase/firmware/commit/0c4df2fc4eb451306c500b9f5d049c090d10065c))
* **release:** package signed firmware indexes with board artwork ([#8](https://github.com/Lanephase/firmware/issues/8)) ([a9a9048](https://github.com/Lanephase/firmware/commit/a9a9048cb5181b7ac29128a4eb216a5a00a04b91))


### Bug Fixes

* **firmware:** deliver the received MPDU without the ESP32-C5 trailer ([#20](https://github.com/Lanephase/firmware/issues/20)) ([74014fa](https://github.com/Lanephase/firmware/commit/74014fa24a8d927fce8ff12441484086eca09172))
