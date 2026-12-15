#!/bin/sh
# pack-vendor.sh — extract the downstream vendor set from a git ref.
#
# Usage: tools/pack-vendor.sh [git-ref]     (default: HEAD)
#
# Writes dist/vendor/{tsf.h, tsf_playback.h, LICENSE, HARDENING.md} taken
# verbatim from the named commit, plus dist/vendor/PROVENANCE.json holding
# the ref, full commit SHA and sha256/size per file. A downstream app copies
# dist/vendor/ into its tree and pins PROVENANCE.json (verify hashes on every
# build); tag the commit (e.g. kanta-vendor-<short-sha>) for reproducibility.
set -eu
cd "$(dirname "$0")/.."

ref="${1:-HEAD}"
sha=$(git rev-parse --verify "$ref^{commit}")
out=dist/vendor
rm -rf "$out"
mkdir -p "$out"

for f in tsf.h tsf_playback.h LICENSE HARDENING.md; do
    git show "$sha:$f" > "$out/$f" || { echo "error: $sha:$f not found" >&2; exit 1; }
done

python3 - "$sha" "$ref" <<'PY'
import hashlib, json, sys
sha, ref = sys.argv[1], sys.argv[2]
files = {}
for name in ("tsf.h", "tsf_playback.h", "LICENSE", "HARDENING.md"):
    data = open(f"dist/vendor/{name}", "rb").read()
    files[name] = {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}
doc = {
    "engine": "TinySoundFont (KANTA fork: usermalik20-del/tinysoundfont)",
    "ref": ref,
    "commit": sha,
    "files": files,
}
with open("dist/vendor/PROVENANCE.json", "w") as fh:
    fh.write(json.dumps(doc, indent=2) + "\n")
print(f"dist/vendor pinned at {sha} (ref: {ref})")
PY

# Sanity: every pinned file must hash-match the manifest.
python3 - <<'PY'
import hashlib, json
doc = json.load(open("dist/vendor/PROVENANCE.json"))
for name, meta in doc["files"].items():
    data = open(f"dist/vendor/{name}", "rb").read()
    assert hashlib.sha256(data).hexdigest() == meta["sha256"], name
print("manifest verified")
PY
