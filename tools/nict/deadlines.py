"""The deadlines of docs/automation.md, in seconds. NICT_TIME_SCALE scales them
for slow machines (AUT-21)."""

import os

_SCALE = float(os.environ.get("NICT_TIME_SCALE", "1"))

STEP = 10 * _SCALE
GUEST_BOOT = 120 * _SCALE
AGENT_HEARTBEAT = 10 * _SCALE
TERMINATION = 5 * _SCALE
