"""Board and variant selection shared by the build, flash, release and signing tools.

variants/variants.json is the only table of build variants. Each entry names its
sdkconfig fragment, receiver profile and, for signed images, the product, the
CMake identity settings, the board digest prefix and the release image modes.
"""
import json
import os
from pathlib import Path
import re
import shlex
import sys

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BOARD = "xiao-esp32c5"
NAME = re.compile(r"[a-z0-9-]+")


def table(root=ROOT):
    return json.loads((root / "variants" / "variants.json").read_text())


def boards(root=ROOT):
    return sorted(path.stem for path in (root / "boards").glob("*.defaults"))


def signed(entry):
    return "product" in entry


def by_product(product, root=ROOT):
    """Return (variant name, entry) for a signed product such as community."""
    matches = [(name, entry) for name, entry in table(root).items() if entry.get("product") == product]
    if len(matches) != 1:
        raise ValueError(f"Unknown signing product {product!r}")
    return matches[0]


def products(root=ROOT):
    return {entry["product"]: entry for entry in table(root).values() if signed(entry)}


def for_mode(mode, root=ROOT):
    """Return the variant entry that produces a release image mode."""
    matches = [entry for entry in table(root).values() if mode in (entry.get("otaMode"), entry.get("recoveryMode"))]
    if len(matches) != 1:
        raise ValueError(f"Unknown image mode {mode!r}")
    return matches[0]


def ci_variants(board, root=ROOT):
    """Variants the CI matrix builds for one images.json board entry."""
    profiles = board["contract"]["profiles"]
    return [name for name, entry in table(root).items()
            if set(entry["ci"]["requires"]) <= set(profiles)
            and (not entry["ci"].get("releaseEnabled") or board["releaseEnabled"] is True)]


def digest_label(product, board, root=ROOT):
    """Text hashed into the image descriptor; development builds use the bare ID."""
    return (by_product(product, root)[1]["digestPrefix"] if product else "") + board


def fragments(board, variant, root=ROOT):
    entries = table(root)
    if not NAME.fullmatch(board) or board not in boards(root):
        raise ValueError(f"Unknown LP_BOARD '{board}'. Available: {' '.join(boards(root))}")
    if variant not in entries:
        raise ValueError(f"Unknown LP_VARIANT '{variant}'. Available: {' '.join(entries)}")
    result = ["sdkconfig.defaults", f"boards/{board}.defaults"]
    if entries[variant].get("fragment"):
        result.append("variants/" + entries[variant]["fragment"])
    return result


def cmake_args(board, variant, root=ROOT):
    args = []
    for name in table(root)[variant].get("cmake", []):
        args += ["-D", f"{name}={board}"]
    return args


def suffix(board, variant):
    """Directory and image suffix: -<board> unless default, then +<variant>."""
    text = "" if board == DEFAULT_BOARD else "-" + board
    return text + ("" if variant == "development" else "+" + variant)


def logical_cwd():
    pwd = os.environ.get("PWD")
    if pwd and os.path.isdir(pwd) and os.path.samefile(pwd, "."):
        return pwd
    return os.getcwd()


def selection(board, variant, env, root=ROOT):
    defaults = fragments(board, variant, root)
    build_dir = "build" + suffix(board, variant)
    if env.get("LP_BUILD_ROOT"):
        build_dir = os.path.join(env["LP_BUILD_ROOT"], board + ("" if variant == "development" else "+" + variant))
    build_dir = env.get("LP_BUILD_DIR") or build_dir
    build_dir = os.path.normpath(os.path.join(logical_cwd(), build_dir))
    args = ["-B", build_dir, "-D", "IDF_TARGET=esp32c5", "-D", f"SDKCONFIG={build_dir}/sdkconfig",
            "-D", "SDKCONFIG_DEFAULTS=" + ";".join(defaults), *cmake_args(board, variant, root)]
    return {"board": board, "variant": variant, "suffix": suffix(board, variant),
            "build_dir": build_dir, "signed": signed(table(root)[variant]), "idf_args": args}


def shell(env):
    chosen = selection(env.get("LP_BOARD") or DEFAULT_BOARD, env.get("LP_VARIANT") or "development", env)
    os.makedirs(chosen["build_dir"], exist_ok=True)
    lines = [f"{key}={shlex.quote(chosen[key])}" for key in ("board", "variant", "suffix", "build_dir")]
    lines.append(f"signed={int(chosen['signed'])}")
    lines.append("idf_args=(" + " ".join(map(shlex.quote, chosen["idf_args"])) + ")")
    return "\n".join(lines)


def main(argv):
    try:
        if argv == ["shell"]:
            print(shell(os.environ))
        elif len(argv) == 2 and argv[0] == "product":
            print(table()[argv[1]]["product"])
        else:
            print("Usage: variants.py shell | product VARIANT\n"
                  "shell reads LP_BOARD, LP_VARIANT, LP_BUILD_ROOT and LP_BUILD_DIR.", file=sys.stderr)
            return 2
    except (KeyError, ValueError) as error:
        print(error, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
