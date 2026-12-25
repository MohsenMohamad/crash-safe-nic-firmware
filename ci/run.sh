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
    mkdir -p build
    # No network: everything a job needs is in the image or in the repository.
    # --init reaps what a killed test leaves behind.
    code=0
    docker run --rm --init --network none \
        --user "$(id -u):$(id -g)" --env HOME=/tmp \
        --env NICT_IN_CONTAINER=1 --env NICT_NEEDS --env NICT_SUMMARY=build/summary.md \
        --env GITHUB_ACTIONS \
        --volume "$PWD:/work" "$image" /work/ci/run.sh "$@" || code=$?
    # Docker reports its own failures as 125 and more.
    ((code <= 2)) || { echo "ERROR: the container ended with code $code" >&2; code=2; }
    exit "$code"
fi

export PYTHONPATH="$PWD/tools"
exec python3 -m nict.jobs "$@"
