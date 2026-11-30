#!/usr/bin/env bash
# Download DeepStream's sample videos (samples/streams/) into samples/deepstream/
# without Docker and without pulling the whole 6+ GB image.
#
#   tools/fetch_deepstream_samples.sh [tag=9.1-samples-multiarch]
#
# How: anonymous pull from NGC (nvcr.io). The SDK is unpacked in a single
# image layer (the one whose build step runs `tar -xvf deepstream_sdk_*`);
# only that layer (~700 MB) is streamed and only */samples/streams/* is kept
# (~600 MB on disk).
#
# The videos are NVIDIA's, under the NGC container license
# (NGC-DL-CONTAINER-LICENSE): use them for local development/testing only,
# don't redistribute. samples/ is git-ignored.
set -euo pipefail

TAG=${1:-9.1-samples-multiarch}
REPO=nvidia/deepstream
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEST="$ROOT/samples/deepstream"

token() {
  curl -fsS "https://nvcr.io/proxy_auth?scope=repository:$REPO:pull" |
    python3 -c 'import sys, json; print(json.load(sys.stdin)["token"])'
}
get() {  # get <path> [accept]
  curl -fsSL -H "Authorization: Bearer $TOK" ${2:+-H "Accept: $2"} \
    "https://nvcr.io/v2/$REPO/$1"
}

TOK=$(token)
INDEX=$(get "manifests/$TAG" \
  "application/vnd.oci.image.index.v1+json, application/vnd.docker.distribution.manifest.list.v2+json")
# Videos are arch-independent; arm64 is just a smaller image to inspect.
DIGEST=$(python3 -c '
import sys, json
d = json.loads(sys.argv[1])
ms = d.get("manifests")
if not ms: sys.exit("no manifest list for this tag")
print(next(m["digest"] for m in ms if m["platform"]["architecture"] == "arm64"))
' "$INDEX")
MANIFEST=$(get "manifests/$DIGEST" \
  "application/vnd.oci.image.manifest.v1+json, application/vnd.docker.distribution.manifest.v2+json")
CONFIG=$(get "blobs/$(python3 -c 'import sys,json; print(json.loads(sys.argv[1])["config"]["digest"])' "$MANIFEST")")

LAYER=$(python3 -c '
import sys, json
m, c = json.loads(sys.argv[1]), json.loads(sys.argv[2])
layers = iter(m["layers"])
for h in c["history"]:
    if h.get("empty_layer"):
        continue
    layer = next(layers)
    if "deepstream_sdk_" in h.get("created_by", "") and "tar -x" in h["created_by"]:
        print(layer["digest"], layer["size"]); break
else:
    sys.exit("could not find the SDK layer")
' "$MANIFEST" "$CONFIG")
read -r LDIGEST LSIZE <<<"$LAYER"

echo "image  $REPO:$TAG (arm64)"
echo "layer  ${LDIGEST:0:19}  $((LSIZE / 1000000)) MB  -> $DEST"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
TOK=$(token)   # refresh: the download can outlive a short-lived token
get "blobs/$LDIGEST" | tar -xf - -C "$TMP" --include '*samples/streams/*'

mkdir -p "$DEST"
SRC=$(find "$TMP" -type d -path '*samples/streams' | head -1)
[[ -n "$SRC" ]] || { echo "samples/streams not found in layer" >&2; exit 1; }
cp -R "$SRC"/. "$DEST"/
echo "done: $(find "$DEST" -maxdepth 1 -type f | wc -l | tr -d ' ') files, $(du -sh "$DEST" | cut -f1)"
