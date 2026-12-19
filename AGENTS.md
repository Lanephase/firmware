# Versioning and workflow

* Follow [CONTRIBUTING.md](CONTRIBUTING.md). Release Please proposes versions; do not bump them by hand in feature changes.
* Keep each fact in one place: boards in `firmware/images.json` and [docs/BOARDS.md](docs/BOARDS.md), wire layouts in `protocol/`, build details in `firmware/README.md`.

# Receiver settings

* Update the Lanephase app when changing an owner-adjustable firmware setting. Update the versioned receiver contract and cross-language wire fixtures in the same change.
* Gate app controls on the negotiated receiver capability. Keep board-specific defaults and limits in the signed board catalog.
* Test the new setting, unsupported receivers and older clients. Keep the existing characteristic compatible when adding an optional extension.
