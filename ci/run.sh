#!/usr/bin/env bash
# Runs one CI job, or the gate of a stage, in the pinned container.
#
#   ci/run.sh <job> [selection...]    a job of ci/jobs.txt
#   ci/run.sh stage <n>               the gate of docs/plan.md
#
# Exit codes: 0 all passed, 1 a test failed, 2 no verdict. A selection is handed
# to CTest or pytest, for work on a single test. CI never uses one.
set -euo pipefail
cd "$(dirname "$0")/.."

if [[ -z "${NICT_IN_CONTAINER:-}" ]]; then
    command -v docker >/dev/null || { echo "ERROR: docker is missing" >&2; exit 2; }
    image=$(ci/image.sh) || { echo "ERROR: the project image is not available" >&2; exit 2; }
    if [[ -n "${GITHUB_ACTIONS:-}" ]] && grep -qx "${1:-} code" ci/jobs.txt; then
        ci/code.sh strip
    fi
    # Whatever a job stores for the next run is of use with the same image only.
    cache="build/cache/${image#nict:}"
    mkdir -p "$cache"
    find build/cache -mindepth 1 -maxdepth 1 ! -path "$cache" -exec rm -rf {} +
    # No network: everything a job needs is in the image or in the repository.
    # --init reaps what a killed test leaves behind.
    # The user has no name in the image, and ctcache stores nothing without one.
    code=0
    docker run --rm --init --network none \
        --user "$(id -u):$(id -g)" --env HOME=/tmp --env USER=nict \
        --env NICT_IN_CONTAINER=1 --env NICT_NEEDS --env NICT_PASSED \
        --env NICT_SUMMARY=build/summary.md --env GITHUB_ACTIONS --env "NICT_CACHE=/work/$cache" \
        --env "CCACHE_DIR=/work/$cache/ccache" --env CCACHE_MAXSIZE=500M \
        --volume "$PWD:/work" "$image" /work/ci/run.sh "$@" || code=$?
    # Docker reports its own failures as 125 and more.
    ((code <= 2)) || { echo "ERROR: the container ended with code $code" >&2; code=2; }
    exit "$code"
fi

export PYTHONPATH="$PWD/tools"
exec python3 -m nict.jobs "$@"
