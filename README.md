# nitro-fan

Fan control for the **Acer Nitro 5 AN515-52** (and AN515-53) on Linux that can also make the fans **slower** than Acer does, down to standing still.

![The window: speeds, temperatures, four modes, and a curve for each fan that you drag with the mouse](docs/window.png)

Acer's fan chip starts at about 2,000 RPM, and runs both fans at 4,100 RPM from the moment the graphics card reaches 55 °C until it is back at 45 °C.
NitroSense, and the Linux tools we looked at, use the chip's "manual" mode. On this laptop that mode can only make the fans faster than Acer's curve.
nitro-fan switches the chip's automatic part off and gives it the speed itself, so 10 % really is 10 %: about 600 RPM.

## Which laptops

| Model | |
|---|---|
| Nitro 5 **AN515-52** | works, tested on one |
| Nitro 5 **AN515-53** | should work: Acer ships it the very same BIOS file. Not tested on one yet; please report |
| every other Nitro | refuses to start |

It needs fan-chip firmware 1.26, which comes with BIOS 1.28, and refuses anything else, because it writes to addresses that belong to this firmware.
The AN515-42, 43, 51, 54 and 55 have a related firmware with the same switch in it, so support is possible with somebody who owns one:
[docs/fan-chip.md](docs/fan-chip.md#other-models). For newer Nitros, look at
[Linuwu-Sense](https://github.com/0x7375646F/Linuwu-Sense), [Div Acer Manager Max](https://github.com/PXDiv/Div-Acer-Manager-Max),
[Acer Nitro Perfect Fan](https://github.com/Kaspral1/Acer-Nitro-Perfect-Fan) or [nbfc-linux](https://github.com/nbfc-linux/nbfc-linux).

## Install

You need a C compiler, `make` and systemd. Secure Boot must be off: with it on, Linux locks the memory the chip is reached through.

    make
    sudo make install
    sudo systemctl enable --now nitro-fan

Two optional parts:

- `sudo make install-gui`: the window. It needs GTK 4.10 and libadwaita 1.4 for Python, and `pkexec`
  (Ubuntu 24.04 and later: `sudo apt install python3-gi-cairo gir1.2-gtk-4.0 gir1.2-adw-1 pkexec`).
- `sudo make install-early`, on systems with dracut: sets the fans about 4 seconds earlier at every start. The early boot image keeps its own copy of the
  settings, so run it again after changing them.

Don't run it beside another fan tool: they would write to the same place in the chip at the same time.

`sudo make uninstall` gives the fans back to Acer's curve and removes it.

## Use

    nitro-fan                     what the fans are doing
    sudo nitro-fan set 10         both fans at 10 %
    sudo nitro-fan set 10 30      processor's fan at 10 %, graphics card's at 30 %
    sudo nitro-fan curve          follow the curves in the settings
    sudo nitro-fan curve "60:10 80:50 90:100"             a new curve for both fans, temperature:percent
    sudo nitro-fan curve "60:10 80:30" "60:10 80:20"      processor's fan, graphics card's fan
    sudo nitro-fan off            both fans still
    sudo nitro-fan auto           Acer's own curve

A choice stays, also after a restart. The settings are in `/etc/nitro-fan.conf`, each with an explanation. 10 % is the slowest speed both fans hold, so 1 to 9
become 10.

## Heat

Slower fans mean a warmer laptop. You use this at your own risk.

- The next three are the service's work, so keep it running. Without it, and in early boot, 0 % and `off` become 10 %.
- At 90 °C, of the processor, the graphics card or the board, the fans go back to Acer's curve until it has cooled by 10 degrees (`rescue_at`).
- When the service stops, the fans go back to Acer's curve (`on_exit`).
- `slow_cpu_at` lowers the processor's top speed when it gets warm, for a laptop that stays quiet and gets slower instead.
- With the automatic part off, the chip still switches the laptop off at 100 °C (processor), 102 °C (graphics card) or 108 °C (board). That is in its
  firmware; we haven't let it get that hot.
- If the program is killed and can't start again, the fans stay at their last speed. Only the switch-off above is left then.

How warm it got on our laptop (i5-8300H without turbo, 2.3 GHz, `slow_cpu_at = 80`), 7 minutes of full load on all threads, one run each, not from the same
starting temperature:

| Fans | Processor | Its speed at the end |
|---|---|---|
| off | 80 °C | 1.4 GHz |
| 10 % | 80 °C, reached after 6 minutes | 2.0 GHz |

## What it can't do

- Until Linux is there, the chip runs the fans itself. On our laptop that is the first 8 seconds after the power button with `install-early`, about 12
  without it, and up to 7 seconds after waking from sleep. After a restart the fans were at about 2,700 RPM until then. No way around that was found.
- It doesn't touch keyboard lights, power profiles or the battery limit.

## Tested

On one AN515-52 with Ubuntu 26.04: sleep, restart, and a full power-off. The service had the fans back on its curve each time. Not tested: whether the fans
stand still while the laptop is off.

## Development

`make test` runs the whole program against a simulated chip, without the laptop and without root.

MIT license. Not made or supported by Acer.
