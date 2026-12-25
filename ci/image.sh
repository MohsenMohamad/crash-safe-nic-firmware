#!/usr/bin/env bash
# Builds the project image if this machine does not have it, and prints its tag.
# The tag is a hash of everything the image is made from, so an old image is
# never used for new versions.
#
#   ci/image.sh        build if missing, print the tag
#   ci/image.sh tag    print the tag only
#
# NICT_CA_FILE names the CA bundle for the downloads. The default is the bundle
# of this machine.
set -euo pipefail
cd "$(dirname "$0")/.."

inputs=(ci/Dockerfile ci/install.py tools/versions.toml)
tag="nict:$(cat "${inputs[@]}" | sha256sum | cut -c1-16)"

if [[ "${1:-}" == tag ]]; then
    echo "$tag"
    exit 0
fi

# Reads one string of the [image] table without needing Python on this machine.
pin() {
    local value
    value=$(sed -n '/^\[image\]/,/^$/s/^'"$1"' = "\(.*\)"$/\1/p' tools/versions.toml)
    [[ -n "$value" ]] || { echo "tools/versions.toml: no image.$1" >&2; exit 2; }
    echo "$value"
}

if ! docker image inspect "$tag" >/dev/null 2>&1; then
    base=$(pin base)
    snapshot=$(pin snapshot)
    # The predefined proxy arguments are not stored in the image.
    proxy=()
    if [[ -n "${HTTPS_PROXY:-}" ]]; then
        proxy=(--network host --build-arg HTTPS_PROXY --build-arg NO_PROXY)
    fi
    docker build "${proxy[@]}" --tag "$tag" --file ci/Dockerfile \
        --build-arg "BASE=$base" --build-arg "SNAPSHOT=$snapshot" \
        --secret "id=ca,src=${NICT_CA_FILE:-/etc/ssl/certs/ca-certificates.crt}" \
        . >&2
fi
echo "$tag"
