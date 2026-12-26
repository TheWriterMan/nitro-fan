#!/bin/sh
# What the fans did before and after is in /run/nitro-fan-start.
{ cut -d' ' -f1 /proc/uptime; /usr/bin/nitro-fan --json; /usr/bin/nitro-fan apply; /usr/bin/nitro-fan --json; } > /run/nitro-fan-start 2>&1
