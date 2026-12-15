r"""thermal_branch_restore.py — the way back from the scene tool of branch mode (thermal_branch_scene.py).

The scene tool backs up every file it changes into its backup folder before it saves, and records in that folder's
manifest.json each backed-up file with its sha256 and each file it made (a copy, a new package). This command puts
the project back as it was before the tool first changed it:

  1. deletes every file the tool made;
  2. copies every backed-up file back over the project's;
  3. checks each restored file against the sha256 the manifest recorded.

Plain Python, no editor. Close the editor first: it holds the files it loaded, and would save its own copies over the
restored ones.

    python thermal_branch_restore.py <backup_dir> [--project <project dir>]

`--project` defaults to the project the manifest names (as the editor wrote it: on WSL, give the project's path
there). Writes <backup_dir>/restore_result.json and prints it; exits 0 when every file was restored and checked, 1
otherwise.
"""

import argparse
import hashlib
import json
import os
import shutil
import sys


def sha256_of(path):
    """A file's sha256, hex."""
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def restore(backup_dir, project=None):
    """Restore the project from backup_dir (see the module docstring). Returns the result: removed, restored, failed."""
    with open(os.path.join(backup_dir, "manifest.json"), "r", encoding="utf-8") as fh:
        manifest = json.load(fh)
    project = project or manifest["project"]
    if not os.path.isdir(project):
        raise SystemExit("no project folder %s (give --project)" % project)
    result = {"project": project, "removed": [], "restored": [], "failed": []}
    for rel in manifest["new_files"]:
        f = os.path.join(project, rel)
        if os.path.isfile(f):
            os.remove(f)
            result["removed"].append(rel)
    for rel, want in sorted(manifest["files"].items()):
        src, dst = os.path.join(backup_dir, rel), os.path.join(project, rel)
        if not os.path.isfile(src):
            result["failed"].append([rel, "no backup"])
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)
        got = sha256_of(dst)
        if got != want:
            result["failed"].append([rel, "sha256 %s, the manifest says %s" % (got, want)])
        else:
            result["restored"].append(rel)
    return result


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("backup_dir")
    ap.add_argument("--project")
    args = ap.parse_args(argv)
    result = restore(args.backup_dir, args.project)
    with open(os.path.join(args.backup_dir, "restore_result.json"), "w", encoding="utf-8") as fh:
        json.dump(result, fh, indent=2)
    print(json.dumps(result, indent=2))
    return 1 if result["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
