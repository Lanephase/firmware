"""Skip the native build only for explicitly recognized documentation changes."""
from pathlib import PurePosixPath
import subprocess
import sys


def documentation(path: str) -> bool:
    return path in {"README.md", "CONTRIBUTING.md", "SECURITY.md", "CODE_OF_CONDUCT.md"} or (
        path.startswith("docs/") and PurePosixPath(path).suffix == ".md"
    )


def main(base: str, head: str) -> None:
    if not base or not head:
        print("build=true")
        return
    diff = subprocess.check_output(
        ["git", "diff", "--no-renames", "--name-only", "-z", f"{base}...{head}", "--"]
    )
    paths = diff.decode(errors="surrogateescape").split("\0")[:-1]
    print("build=false" if paths and all(map(documentation, paths)) else "build=true")


if __name__ == "__main__":
    main(*sys.argv[1:])
