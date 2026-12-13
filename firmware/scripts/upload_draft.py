"""Upload an offline-approved index and its entire asset set to an existing GitHub draft."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from release_index import ROOT, verify


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--hardware-qualified", required=True, action="store_true",
                        help="confirm hardware qualification for every image and board")
    args = parser.parse_args()
    verify(args.folder, ROOT / "index-public.pem", args.tag)
    gh = ["gh", "release"]
    repo = ["--repo", "Lanephase/firmware"]
    draft = json.loads(subprocess.check_output(
        [*gh, "view", args.tag, *repo, "--json", "isDraft,assets,tagName"]))
    if not draft["isDraft"] or draft["tagName"] != args.tag or draft["assets"]:
        parser.error("Expected an empty, unpublished draft with the exact tag")
    subprocess.run([*gh, "upload", args.tag, *repo, *sorted(args.folder.iterdir())], check=True)
    with tempfile.TemporaryDirectory() as work:
        subprocess.run([*gh, "download", args.tag, *repo, "--dir", work], check=True)
        verify(Path(work), ROOT / "index-public.pem", args.tag)
        for file in args.folder.iterdir():
            if file.read_bytes() != (Path(work) / file.name).read_bytes():
                raise ValueError(f"Uploaded asset mismatch: {file.name}")
    print("Draft verified. Publication remains manual.")


if __name__ == "__main__":
    main()
