"""The tools behind docs/automation.md, Entry points: `python3 -m nict <command>`."""

import sys

from nict import timeline

COMMANDS = {"trace": timeline.main}


def main() -> int:
    name, *arguments = sys.argv[1:] or [""]
    if name not in COMMANDS:
        print(f"usage: nict {{{','.join(COMMANDS)}}} ...", file=sys.stderr)
        return 2
    return COMMANDS[name](arguments)


if __name__ == "__main__":
    sys.exit(main())
