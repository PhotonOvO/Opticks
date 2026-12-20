"""Download Opticks_Assets without a Git checkout or Git LFS."""
import argparse
from pathlib import Path

from huggingface_hub import HfApi, snapshot_download

REPO = "PHOTOvO/Opticks_Assets"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("destination", type=Path)
    parser.add_argument("--revision", default="main")
    parser.add_argument("--scene", choices=["Sponza", "GLTF_Sponza", "GLTF_Bistro_ML",
                                            "GLTF_SanMiguel", "CornellBox"])
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    info = HfApi().dataset_info(REPO, revision=args.revision)
    folder = f"scene/{args.scene}/" if args.scene else ""
    expected = [item.rfilename for item in info.siblings if item.rfilename.startswith(folder)]
    if not any(name.startswith("scene/") and name.endswith(".gltf") for name in expected):
        parser.error("Revision does not contain the requested Opticks scene layout")
    print(f"{REPO}@{info.sha}, {len(expected)} files")
    if args.dry_run:
        return
    root = args.destination.resolve()
    snapshot_download(repo_id=REPO, repo_type="dataset", revision=info.sha,
                      local_dir=root, allow_patterns=[folder + "*"] if folder else None)
    for name in expected:
        if not (root / name).is_file():
            raise FileNotFoundError(name)
    print(root)


if __name__ == "__main__":
    main()
