#!/usr/bin/env bash
# Tells code from documents, for the short run (AUT-50). Everything in the repository is
# code, except Markdown files that no job marked `code` in ci/jobs.txt reads.
#
#   ci/code.sh hash     print the hash of all code, by name, mode and content
#   ci/code.sh strip    delete the documents from the working tree
set -euo pipefail
cd "$(dirname "$0")/.."

# `gcc`, `clang` and `sanitize-1` read the first one, `rv32` the second one.
read_by_code=(docs/verification/witnesses.md docs/timing.md)
git ls-files --error-unmatch -- "${read_by_code[@]}" >/dev/null

case "${1:-}" in
    hash)
        {
            git ls-files --stage -- . ':(exclude)*.md'
            git ls-files --stage -- "${read_by_code[@]}"
        } | sha256sum | cut -c1-32
        ;;
    strip)
        git ls-files -z -- '*.md' "${read_by_code[@]/#/:(exclude)}" | xargs -0 rm -f --
        echo "The documents are deleted, because this job must not need them (AUT-50)."
        ;;
    *)
        echo "usage: ci/code.sh hash|strip" >&2
        exit 2
        ;;
esac
