#!/bin/sh
# Early boot has few programs, so this uses only the shell's own commands. What the fans did before and after is in /run/nitro-fan-start.
( read -r up _ < /proc/uptime; echo "$up"; /usr/bin/nitro-fan --json; /usr/bin/nitro-fan apply; /usr/bin/nitro-fan --json ) > /run/nitro-fan-start 2>&1
