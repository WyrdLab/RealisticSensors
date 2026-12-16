r"""thermal_branch_restore.py — the way back from the scene tool of branch mode (thermal_branch_scene.py).

The scene tool backs up every file it changes into its backup folder before it saves, and records in that folder's
manifest.json, per file it backed up, the sha256 of the original and the sha256 the tool LEFT in it, and per file it
made (a copy, a new package), the sha256 it left (recorded before the save, so a save that dies half-way leaves them on
record, without a sha256). This command puts the project back as it was before the tool first changed it.

It checks everything first and changes nothing unless every check passes; a refusal names each file:
  - every path stays inside the project and inside the backup folder;
  - every file the tool changed is in the project and still holds what the tool left (a file edited since is refused:
    `--force` overwrites it, and names it);
  - every file the tool made that is still there holds what the tool left (the same, with `--force`);
  - a save that did not finish left no sha256 of what it wrote: a file it made that is there, and a file it changed
    that is not its original, are refused (the same, with `--force`): nothing tells the tool's half-written file from
    an edit made since;
  - every backup is there and holds the original's sha256.
Then it deletes the files the tool made, copies the backups back, checks each restored file by its sha256, and retires
the manifest with its backups into <backup_dir>/restored-<UTC time>/, so that the tool's next run into the same folder
starts a new manifest (and backs up the files as they are then).

Plain Python, no editor. Close the editor first: it holds the files it loaded, and would save its own copies over the
restored ones.

    python thermal_branch_restore.py <backup_dir> [--project <project dir>] [--force]

`--project` defaults to the project the manifest names (as the editor wrote it: on WSL, give the project's path
there). Writes <backup_dir>/restore_result.json and prints it; exits 0 when every file was restored and checked, 1 when
it refused or a restored file failed its check.
"""

import argparse
import datetime
import hashlib
import json
import os
import shutil
import sys

MANIFEST = "manifest.json"


def sha256_of(path):
    """A file's sha256, hex."""
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def inside(root, rel):
    """The path of rel under root, or None when rel is absolute or leaves root."""
    if not rel or os.path.isabs(rel) or rel.startswith(("/", "\\")) or ":" in rel:
        return None
    root_real = os.path.realpath(root)
    path = os.path.realpath(os.path.join(root, rel))
    return path if os.path.commonpath([root_real, path]) == root_real and path != root_real else None


def load_manifest(backup_dir):
    """The manifest of a backup folder; raise SystemExit when it is missing or not of the tool's form."""
    path = os.path.join(backup_dir, MANIFEST)
    if not os.path.isfile(path):
        raise SystemExit("no %s in %s (nothing to restore, or restored already: see its restored-* folders)"
                         % (MANIFEST, backup_dir))
    with open(path, "r", encoding="utf-8") as fh:
        manifest = json.load(fh)
    files, new = manifest.get("files"), manifest.get("new_files")
    if not isinstance(files, dict) or not isinstance(new, dict) or \
            not all(isinstance(v, dict) and "original" in v and "left" in v for v in files.values()):
        raise SystemExit("%s is not of the scene tool's form (files: {path: {original, left}}, new_files: {path: "
                         "sha256})" % path)
    return manifest


def check(backup_dir, manifest, project, force):
    """Every check before anything is changed. Returns (refusals, forced): each a list of [path, why]."""
    refusals, forced = [], []
    for rel, rec in sorted(manifest["files"].items()):
        dst, src = inside(project, rel), inside(backup_dir, rel)
        if dst is None or src is None:
            refusals.append([rel, "the path leaves the project or the backup folder"])
            continue
        if not os.path.isfile(dst):
            refusals.append([rel, "not in the project %s (is it the project?)" % project])
            continue
        if not os.path.isfile(src):
            refusals.append([rel, "its backup is missing"])
            continue
        if sha256_of(src) != rec["original"]:
            refusals.append([rel, "its backup is damaged: sha256 %s, the original's %s" % (sha256_of(src),
                                                                                         rec["original"])])
            continue
        now = sha256_of(dst)
        if rec["left"] is None and now != rec["original"]:
            (forced if force else refusals).append([rel, "a save of the tool that did not finish: no record of what it "
                                                    "wrote, and the file is not the original (sha256 %s)" % now])
        elif rec["left"] is not None and now != rec["left"] and now != rec["original"]:
            (forced if force else refusals).append([rel, "edited since the tool left it (sha256 %s, the tool left %s)"
                                                    % (now, rec["left"])])
    for rel, left in sorted(manifest["new_files"].items()):
        f = inside(project, rel)
        if f is None:
            refusals.append([rel, "the path leaves the project"])
            continue
        if not os.path.isfile(f):
            continue   # gone already: nothing to delete
        now = sha256_of(f)
        if left is None:
            (forced if force else refusals).append([rel, "a file the tool made in a save that did not finish: no "
                                                    "record of what it wrote (sha256 %s)" % now])
        elif now != left:
            (forced if force else refusals).append([rel, "a file the tool made, edited since (sha256 %s, the tool "
                                                    "left %s)" % (now, left)])
    return refusals, forced


def restore(backup_dir, project=None, force=False):
    """Restore the project from backup_dir (see the module docstring). Returns the result: project, refused, forced,
    removed, restored, failed, retired_to."""
    manifest = load_manifest(backup_dir)
    project = project or manifest.get("project")
    result = {"project": project, "refused": [], "forced": [], "removed": [], "restored": [], "failed": [],
              "retired_to": None}
    if not project or not os.path.isdir(project):
        result["refused"].append([project, "no project folder (give --project)"])
        return result
    result["refused"], result["forced"] = check(backup_dir, manifest, project, force)
    if result["refused"]:
        return result
    for rel in sorted(manifest["new_files"]):
        f = inside(project, rel)
        if os.path.isfile(f):
            os.remove(f)
            result["removed"].append(rel)
    for rel, rec in sorted(manifest["files"].items()):
        src, dst = inside(backup_dir, rel), inside(project, rel)
        shutil.copy2(src, dst)
        got = sha256_of(dst)
        if got != rec["original"]:
            result["failed"].append([rel, "sha256 %s after the copy, the original's %s" % (got, rec["original"])])
        else:
            result["restored"].append(rel)
    if not result["failed"]:
        stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        retired, n = os.path.join(backup_dir, "restored-" + stamp), 1
        while os.path.exists(retired):   # two restores within a second
            n += 1
            retired = os.path.join(backup_dir, "restored-%s-%d" % (stamp, n))
        os.makedirs(retired)
        for rel in manifest["files"]:
            dst = os.path.join(retired, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.move(inside(backup_dir, rel), dst)
        shutil.move(os.path.join(backup_dir, MANIFEST), os.path.join(retired, MANIFEST))
        result["retired_to"] = retired
    return result


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("backup_dir")
    ap.add_argument("--project")
    ap.add_argument("--force", action="store_true",
                    help="overwrite (or delete) a file edited since the tool left it; each is named")
    args = ap.parse_args(argv)
    result = restore(args.backup_dir, args.project, args.force)
    with open(os.path.join(args.backup_dir, "restore_result.json"), "w", encoding="utf-8") as fh:
        json.dump(result, fh, indent=2)
    print(json.dumps(result, indent=2))
    for rel, why in result["refused"]:
        print("REFUSED %s: %s" % (rel, why), file=sys.stderr)
    for rel, why in result["forced"]:
        print("OVERWRITTEN (--force) %s: %s" % (rel, why), file=sys.stderr)
    return 1 if result["refused"] or result["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
