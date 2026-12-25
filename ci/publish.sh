#!/usr/bin/env bash
# Publishes the project image under the hash of its inputs. A tag that exists is
# left alone, because an old image is never overwritten.
#
#   REGISTRY_TOKEN=... ci/publish.sh
#
# Only the workflow image.yml calls it. GITHUB_REPOSITORY and GITHUB_ACTOR name the
# package and its owner.
set -euo pipefail
cd "$(dirname "$0")/.."

local_tag=$(ci/image.sh tag)
# The registry accepts lower case only.
published="ghcr.io/${GITHUB_REPOSITORY,,}:${local_tag#nict:}"

docker login ghcr.io --username "$GITHUB_ACTOR" --password-stdin <<<"$REGISTRY_TOKEN"
trap 'docker logout ghcr.io' EXIT

if answer=$(docker manifest inspect "$published" 2>&1); then
    echo "$published exists"
    exit 0
fi
# Any other answer, such as a network error, does not show that the tag is free.
if [[ ! "$answer" =~ "no such manifest"|unknown|denied ]]; then
    echo "ERROR: cannot ask for $published: $answer" >&2
    exit 1
fi
ci/image.sh
docker tag "$local_tag" "$published"
docker push "$published"
