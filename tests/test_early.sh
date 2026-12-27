#!/bin/sh
# The early boot script, with no other program to be found and a stand-in for nitro-fan: sh tests/test_early.sh
out=$(mktemp)
script=$(sed "s|/usr/bin/nitro-fan|echo|g; s|/run/nitro-fan-start|$out|" "$(dirname "$0")/../data/dracut/nitro-fan-early.sh")
(PATH=/nowhere; eval "$script")
got=$(cat "$out"); rm "$out"
case "$got" in
    [0-9]*.[0-9]*"
--json
apply
--json") echo "early boot: all good";;
    *) echo "early boot: FAILED"; echo "$got"; exit 1;;
esac
