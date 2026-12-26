# The fan chip of the Nitro 5 AN515-52

What decides the fans, and how to be the one who decides. Worked out from the chip's firmware 1.26 (inside Acer's BIOS 1.28), the BIOS's ACPI code and
NitroSense. "Read" means it is in the code; "seen" means it was also checked on a running laptop.

## In short

- The chip gives both fans one speed: the highest of what the processor, the graphics card and the board ask for.
- NitroSense's Custom mode ends in the chip's "manual" mode. The motor power becomes the *higher* of that number and the chip's own, so it never makes
  the fans quieter (seen).
- Bit 3 of byte `0xAB` switches the automatic part off. Then each fan does what its order says, and 0 is standing still (seen).

## Reaching it

The controller is an ENE 8051 (KB9022 by the schematic of this board family). Byte *n* of its "EC space" is chip address `0xF400 + n`, and shows up in the
laptop's physical memory at `0xFC7E0800 + n` (seen).

| Byte | Meaning |
|---|---|
| 0x13-14, 0x15-16 | speed of the processor's and the graphics card's fan, RPM |
| 0x21 bits 4-5, 0x22 bits 2-3 | NitroSense's mode, graphics card and processor: 1 automatic, 2 full, 3 manual |
| 0x37, 0x3A | NitroSense's "custom" speed, % |
| 0x10 | CoolBoost: picks tables that start 5 °C earlier |
| 0xAB bit 3 | automatic part on |
| 0x12B (`0xFC7E092B`) | the order the processor's fan has, in 100 RPM. The graphics card's isn't in the window |
| 0xB1, 0xB4, 0xB3 | temperature of processor, graphics card, board |
| 0x5D, 0x5E, 0x5F | address low, address high, and value, for the mailbox commands B0 and B1 |

**The mailbox** at `+0x580` starts with the mark `5A A5`. Set bit 0 of `+0x582`, write the command to `+0x58B` and its data from `+0x58C`, set bit 1 of
`+0x582`, and wait until the chip clears it (about 4 ms). The answer is in `+0x583`. The ACPI method `ERCD` does the same.

| Command | Does |
|---|---|
| `46 nn` | automatic off, both fans to *nn* x 100 RPM (0 to 3B hex) |
| `46 85 nn`, `46 86 nn` | the same for one fan: processor's, graphics card's |
| `46 84` | automatic on |
| `B0 5F`, `B1 5F vv` | read, write the byte at the address in 0x5D/0x5E |

**Don't send `59 77` or `59 F2`.** Both give full speed, and the second then waits for a firmware update until the chip is reset (read).

**Each fan's own values** are at `0x81nn` (processor's) and `0x82nn` (graphics card's), through B0 and B1:

| Offset | Meaning |
|---|---|
| +02 | motor power, % |
| +2B | the order, in 100 RPM |
| +07 onwards | a copy of the chip's table. Changing it does nothing |

Write the order first and the power second: while the order is 0, the chip sets the power back to 0 on every round (seen).

## Orders and speeds

With the automatic part off, the chip compares the measured speed with the order and moves the power by 2 % at a time. Both fans, seen unless marked:

| Power | Speed |
|---|---|
| under 8 % | stall, or crawl at 100 to 200 RPM |
| 8 % | about 400 RPM; the graphics card's fan doesn't hold it |
| 10 % | about 600 RPM, steady |
| 14 % | about 1,000 to 1,070 RPM |
| 20 % | about 1,600 RPM |
| 30 % | about 2,400 RPM |
| 57 % | about 4,100 RPM |
| 100 % | 5,900 RPM is the highest order the chip takes (read) |

## Acer's curve

| Processor: up at °C | 45 | 55 | 60 | 65 | 70 | 75 | 80 | 85 | 90 |
|---|---|---|---|---|---|---|---|---|---|
| RPM | 2000 | 2400 | 2800 | 3200 | 3600 | 4100 | 4600 | 5200 | 5200 |
| down again at | 38 | 45 | 50 | 55 | 60 | 65 | 70 | 75 | 80 |

Graphics card: 4,100 RPM from 55 °C, and off again only at 45; 4,600 from 65; 5,200 from 80. Board: only from about 90 °C. The firmware has several of these
tables, a few degrees apart. The wide gap for the graphics card is why the fans seem stuck at high speed: a video keeps the card between 45 and 55.

## What brings the automatic part back

- Every arrival in the running state, from off or from sleep, and once more when the chip reads the processor's temperature limit shortly after (read; the
  wake-up seen). Hence a service that keeps looking, not one write.
- A change of byte 0x10 or 0xBD (read).
- For a moment after each start or wake-up the motors get 30 %, whatever anyone orders (read).

## Safety

The chip switches the laptop off at 100 °C (processor), 102 °C (graphics card) or 108 °C (board), three readings in a row. That doesn't depend on the
automatic part (read, not tried). It also has a way to be fed false temperatures; leave that alone, because it blinds this switch-off.

## Other models

From the chip images inside Acer's BIOS downloads (December 2026). Read only; nothing here was tried on these laptops.

| Model, BIOS | Firmware | Same as the AN515-52's |
|---|---|---|
| AN515-53, 1.28 | identical file | everything |
| AN515-51, 1.22; AN515-42, 1.18 | same family (`ENE Haru`) | the switch in 0xAB; both fans' orders and power are used at the same addresses |
| AN515-43, 1.12; AN515-54, 1.33; AN515-55, 2.06 | same family | the switch in 0xAB; both fans' power at the same addresses, at least one order somewhere else |
| AN515-57, 1.20; AN515-58, 2.22 | a different program | code that clears the same bit exists, but what it does there wasn't looked into |

To add one: read its firmware for the routine that writes the motor power, the bit that makes it skip the temperature tables, where that bit is set again,
and the addresses of the orders. The ACPI tables (`ERCD`, `FANG`, `FANW`) show the mailbox and the window's address. Check every address by reading before you
write to one.
