# mgLCD

A board's LCD and keyboard in a window on your PC, over its USB serial port,
for a board that has neither. Linux and Windows.

The board runs [Microgarbage OS](https://github.com/MicrogarbageLabs/MicrogarbageOS).
Today that's the Nucleo-H745ZI-Q (`boards/nucleo-h745`).

## Getting it

[The latest release](https://github.com/MicrogarbageLabs/mgLCD/releases/latest)
has a folder for each system, with nothing to install:

- **Linux** (x86-64, X11): a distribution from 2024 or later, such as Ubuntu 24.04.
- **Windows** (x86-64): 10 or later. Not tried with a board yet.

The board needs Microgarbage OS v0.7.0 or later, and v0.8.0 for character LCDs.

## Using it

```sh
mglcd
```

1. **Pick the port.** Boards come first, by name. On Linux the list leaves out
   the `ttyS` ports that have nothing behind them, and says which program has a
   port open.
2. **Press Open.** The board says what LCD it has, and the window becomes that.

What you type goes to the board. Disconnect takes you back to the list, and gives
the port back to a terminal. Connecting ends whatever was running on that port.

To try a screen that the board doesn't have, or a certain program, pick it before
you press Open.

**Character LCDs** are in the same list: 16x2, 20x4 and others, drawn as they
look. Some programs need pixels and end at once on one; `lcd` is made for them,
and from `shell` anything that prints will do. They need Microgarbage OS
v0.8.0 on the board.

F11 outlines what each frame changed. F12 unplugs the keyboard.

`mglcd --port=/dev/ttyACM1 panel` does it all at once, `--size=128x64` asks for
another screen, `--lcd=16x2` for a character LCD (`--lcd=16x2,0` for one whose
characters can't be redrawn), and `mglcd --help` has the rest.

## Is this port fast?

A screen needs a board's own USB port. A UART behind a USB adapter, such as the
ST-LINK's, looks the same to the PC but carries only 11 KB a second. So mgLCD
asks the port first, and if it's a slow one it says so and goes no further.

Your own programs and scripts can ask too:

```sh
mgport                  # lists the ports, and opens none
mgport /dev/ttyACM0     # /dev/ttyACM0: uart on the Nucleo-H745ZI-Q: slow (UART), 115200 bits/s
```

It exits with 0 for fast, 1 for slow, 2 for no answer, and 3 if the port can't
be opened. In C, it's `port_ask` in `src/ask.h`. The question is 15 bytes:

```
PC to board   FF 'M' 'Q' 0A 00 "mgdisplay1"
board to PC   FF 'M' 'I' 25 00, then 37 bytes:
              1  bits: 1 fast (USB all the way), 2 can be the screen
              4  bits a second, little-endian
              8  the port's name, "usb1"      24  the board's
```

- **Terminals work as before.** PuTTY never sends the question, and a shell or
  a program running on the port never sees it.
- **Look for the answer among other bytes.** A shell may be printing meanwhile.
- **No answer** means it isn't one of these boards, or has older firmware.
- **Ask only a port that somebody picked.** Opening a port can reset what's on
  it, and other devices would take the question for data.

## Building it

With [hxide](https://github.com/MicrogarbageLabs/hxide):

```sh
ci/get-hxci.sh && ci/get-hxui.sh && ci/get-microgarbage.sh
hxide build release -t mglcd        # mglcd-win for mglcd.exe
hxide build release -t mgport       # mgport-win
hxide test san -t lib
```

The link's protocol comes from Microgarbage OS's release. To try a change to it
that isn't in one yet, set `MICROGARBAGE_DIR` to a checkout (the script says how).

Public domain (CC0). No warranty.
