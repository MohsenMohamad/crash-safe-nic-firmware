#!/bin/sh
# Runs one command at a time for the host. tools/nict/agent.py describes the
# protocol. BusyBox init connects this script to the second serial line.
stty raw -echo
echo "nict-agent ready"

while read -r sequence length; do
    head -c "$length" > /tmp/command
    while sleep 1; do echo alive; done &
    heartbeat=$!
    # The output goes through a file, because its length is sent first.
    sh /tmp/command > /tmp/output 2>&1 < /dev/null
    code=$?
    kill "$heartbeat"
    wait "$heartbeat" 2> /dev/null
    echo "$sequence $code $(($(wc -c < /tmp/output)))"
    cat /tmp/output
done
