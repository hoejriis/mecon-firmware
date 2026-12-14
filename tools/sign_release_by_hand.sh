#!/bin/bash
# Sign a release's update set by hand on the signing host (docs/RELEASE_KEYS.md, "Signing by hand").
#
#   tools/sign_release_by_hand.sh vX.Y.Z <seed file> <token file> [api base]
#
# Run from a checkout of this repository at the tag. It downloads the unsigned images from the tag's draft release
# (left by signed-release.yml's stage-for-hand-signing job), writes and signs every manifest with the seed, writes the
# index with the deflate transfers, verifies the whole set against the published keys, and attaches it to the draft.
# Prints no key, seed or token. The draft stays a draft: a person writes the notes and publishes it.
set -euo pipefail
TAG=${1:?tag}; SEED=${2:?seed file}; TOKEN_FILE=${3:?token file}
API=${4:-https://git.deimos.dk/api/v1/repos/hoejriis/mecon-firmware}
[[ "$TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "not a version tag: $TAG" >&2; exit 2; }
[ "$(git rev-parse HEAD)" = "$(git rev-parse "$TAG^{commit}")" ] || { echo "check out $TAG first" >&2; exit 2; }
auth() { printf 'Authorization: token %s' "$(cat "$TOKEN_FILE")"; }

W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
rel=$(curl -sfS -H "$(auth)" "$API/releases/tags/$TAG" 2>/dev/null || curl -sfS -H "$(auth)" "$API/releases?draft=true&limit=50" |
      python3 -c 'import json,sys; t=sys.argv[1]; print(json.dumps(next(r for r in json.load(sys.stdin) if r["tag_name"]==t)))' "$TAG")
id=$(printf '%s' "$rel" | python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])')
mkdir "$W/images"
printf '%s' "$rel" | python3 -c 'import json,sys; [print(a["name"], a["browser_download_url"]) for a in json.load(sys.stdin)["assets"]]' |
  while read -r name url; do
    case "$name" in *.manifest.json|update-set.json|*.deflate) continue ;; esac
    curl -sfSL -H "$(auth)" -o "$W/images/$name" "$url"
  done
echo "release $id: $(ls "$W/images" | wc -l) images"

KEY_ID=$(python3 tools/mecon_release_key.py public "$SEED" | awk '/^key_id/{print $2}')
python3 tools/mecon_release_set.py manifests "$W/images" "$TAG" "$(git rev-parse HEAD)" "$KEY_ID" "$(git show -s --format=%ct HEAD)" "$W/manifests"
mkdir "$W/signed"
for m in "$W"/manifests/*.manifest.txt; do
  python3 tools/mecon_release_key.py sign "$SEED" "$m" "$W/signed/$(basename "$m" .txt).json"
done
python3 tools/mecon_release_set.py index "$W/images" "$TAG" "$W/signed"
python3 tools/mecon_release_set.py verify "$W/signed"

for f in "$W"/signed/*; do
  curl -sfS -X POST -H "$(auth)" -F "attachment=@$f" "$API/releases/$id/assets?name=$(basename "$f")" > /dev/null
done
echo "attached $(ls "$W/signed" | wc -l) files to draft $id ($TAG)"
