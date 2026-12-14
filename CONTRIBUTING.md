# Contributing to Lanephase firmware

Use [Lanephase/firmware](https://github.com/Lanephase/firmware) for Lanephase issues
and pull requests. Target `main`, write the title as a Conventional Commit,
and include the affected board profiles and verification results. GitHub squash
merges use that title as the commit subject. Contributions follow the existing
[GPL-3.0 licence](LICENSE).

The original [CITS-to-go repository](https://codeberg.org/sascha8a/cits-to-go)
remains the upstream. Keep reusable fixes separate from Lanephase-specific work
so they can be contributed upstream independently.

From the repository root, install Lefthook and Gitleaks and run
`lefthook install`. See the [firmware guide](firmware/README.md) for builds
and [SECURITY.md](SECURITY.md) for private vulnerability reporting.

## Release and CI policy

The development baseline is 0.9.0. The baseline does not imply publication.
Keep the version in the firmware crate, its lockfile and the Release Please
manifest identical. A version must never decrease relative to the target branch.
Use Release Please for the next version PR. Review the proposed version,
changelog and board compatibility before merging. See the
[hardware gate](docs/FIRMWARE_RELEASE_PLAN.md) before any publication.

The PR title becomes the squash commit subject. Use Conventional Commits and
at most 100 characters. Only dependency bump titles from GitHub Dependabot
may use up to 180 characters. Keep dependency updates separate for review.

The required **CI Success** check verifies version policy, dependency policy,
host tests, formatting, Clippy and at least 80% Rust host line coverage.
Native builds run in parallel on code PRs, in the merge queue, on the weekly
schedule and on manual runs. The catalog supplies every development profile.
The touch board also exercises a separate production signing test and an
RX-only symbol check. CI uses disposable keys. A protected main push repeats
the fast checks after the queue has tested the integrated tree. If the merge
queue is removed, restore native builds on push before changing protection.

From the repository root, run `python3 -m unittest discover -s scripts/ci`
with Python 3.11 or later. From `firmware/`, run the checks below with the
pinned Rust toolchain, LLVM tools, cargo-llvm-cov, a C compiler and OpenSSL 3.

```sh
python3 -m unittest discover -s tests
cargo fmt --check
cargo clippy --locked --all-targets --features firmware -- -D warnings
cargo test --locked --features firmware
cargo llvm-cov --locked --features firmware --fail-under-lines 80
```

The host fixture polls the real Embassy tasks with simulated platform calls.
Timing, NVS durability and physical radio performance still require a device.
