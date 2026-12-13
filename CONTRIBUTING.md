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
