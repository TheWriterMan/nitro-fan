#!/bin/bash
# Sets the fans before the disk is mounted.
check() { [ -x @PREFIX@/sbin/nitro-fan ]; }
depends() { echo base; }
install() {
    inst_binary @PREFIX@/sbin/nitro-fan /usr/bin/nitro-fan
    inst_simple /etc/nitro-fan.conf
    inst_hook cmdline 00 "$moddir/nitro-fan-early.sh"
}
