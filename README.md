# mgConsole

A board's LCD and keyboard in a window on your PC, or a text terminal to its
shell, over a serial port, for a board that has neither. Take a laptop to the machine and plug it in. It can be
[encrypted, and closed to everyone else's laptop](#keeping-others-out). Linux
and Windows.

The board runs [Microgarbage OS](https://github.com/MicrogarbageLabs/MicrogarbageOS).
Today that's the Nucleo-H745ZI-Q (`boards/nucleo-h745`).

## Getting it

[The latest release](https://github.com/MicrogarbageLabs/mgConsole/releases/latest)
has a folder for each system, with nothing to install:

- **Linux** (x86-64, X11): a distribution from 2024 or later, such as Ubuntu 24.04.
- **Windows** (x86-64): 10 or later. Not tried with a board yet.

The board needs Microgarbage OS v0.7.0 or later, and v0.8.0 for character LCDs.

## Using it

```sh
mgconsole
```

1. **Pick the port.** Boards come first, by name. On Linux the list leaves out
   the `ttyS` ports that have nothing behind them, and says which program has a
   port open.
2. **Pick Display or Terminal.** A slow port, such as the ST-LINK's, starts as a
   terminal, and its displays are the character LCDs. mgConsole knows most slow
   ports before it connects; if the board says so only then, and you hadn't
   picked a character LCD, it goes on as a terminal.
3. **Press Open.** For a display, the board says what LCD it has, and the window
   becomes that.

What you type goes to the board. Disconnect takes you back to the list, and gives
the port back to a terminal. Connecting ends whatever was running on that port.

To try a screen that the board doesn't have, or a certain program, pick it before
you press Open.

**Character LCDs** are in the same list: 16x2, 20x4 and others, drawn as they
look. Some programs need pixels and end at once on one; `lcd` is made for them,
and from `shell` anything that prints will do. They need Microgarbage OS
v0.8.0 on the board.

**A terminal** (`mgconsole --terminal`) is the board's shell in this window, with the mouse in the programs that use it, and encrypted once
you've [paired](#keeping-others-out). It works as PuTTY does:

| | |
|---|---|
| Drag | selects, and copies. Hold Shift if the program has the mouse |
| Right button | pastes. So does Ctrl+Shift+V |
| Wheel, Shift+Page Up | looks back |
| Ctrl and `+`, `-`, `0` | bigger letters, smaller, as they were |

It understands what Microgarbage OS's programs send, and isn't a terminal for
other systems. It tells the board how big the window is, which each program
takes up as it starts, up to 80x30.

F11 outlines what each frame of an LCD changed. F12 unplugs the keyboard.

`mgconsole --port=/dev/ttyACM1 panel` does it all at once, `--size=128x64` asks for
another screen, `--lcd=16x2` for a character LCD (`--lcd=16x2,0` for one whose
characters can't be redrawn), and `mgconsole --help` has the rest.

## Keeping others out

A board lets in anyone with a cable until you pair with it:

1. Press its button (the Nucleo's blue one). A red LED blinks for a minute.
   Without a button, `secure pair` on a debugger's console does the same.
2. Press Open in mgConsole, or run `mgport --pair PORT`.

From then on the board lets in only this computer, on all its ports, and
everything is encrypted. The window's bottom line says `encrypted`, or
`NOT encrypted`; `--secure` refuses to go on without it.

```sh
mgport --terminal PORT    # a terminal in the one you're in, as PuTTY can't get in any
                          # more. Ctrl-] leaves
mgport --key              # this computer's public key: another that's in adds it
                          # with the board's command, secure add KEY NAME
mgport --trust KEY NAME   # then here, with the board's key, which that command shows
mgport --forget PORT      # a board that was opened up again on purpose
```

This computer's key is in `~/.config/mgconsole/key` (`%APPDATA%\mgConsole\key` on
Windows). A copy of it gets in too, so treat it as a password. Pairing tells the
board this computer's name.

It needs a Microgarbage OS with the secure channel, whose
[docs](https://github.com/MicrogarbageLabs/MicrogarbageOS/blob/dumpsterfire/docs/secure-channel.md)
say what it stops and what it doesn't. Above all, a debugger on the chip gets
round it.

## Is this port fast?

A UART behind a USB adapter, such as the ST-LINK's, looks the same to the PC as a
board's own USB port, but carries only 11 KB a second. That's enough for a
character LCD or a small black and white screen, and not for a big one in
colour. The window offers a terminal and the character LCDs there; for a small
black and white one, ask on the command line: `mgconsole --port=PORT --size=128x64`.

Your own programs and scripts can ask too:

```sh
mgport                  # lists the ports, and opens none
mgport /dev/ttyACM0     # /dev/ttyACM0: uart on the Nucleo-H745ZI-Q: slow (UART), 115200 bits/s
```

It exits with 0 for fast, 1 for slow, 2 for no answer, and 3 if the port can't
be opened. In C, it's `port_ask` in `src/ask.h`. The question is 15 bytes:

```
PC to board   FF 'M' 'Q' 0A 00 "mgdisplay1"
board to PC   FF 'M' 'I' 2D 00, then 45 bytes (older firmware: 25 00, and 37):
              1  bits: 1 fast (USB all the way), 2 can be a screen,
                 4 only for computers it knows, 8 letting one pair now,
                 16 a terminal can say how big it is
              4  bits a second, little-endian
              8  the port's name, "usb1"      24  the board's
              8  a hint of which key it has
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
hxide build release -t mgconsole        # mgconsole-win for mgconsole.exe
hxide build release -t mgport       # mgport-win
hxide test san -t lib
```

The link's protocol comes from Microgarbage OS's release. To try a change to it
that isn't in one yet, set `MICROGARBAGE_DIR` to a checkout (the script says how).

Public domain (CC0). No warranty. The secure channel's cryptography is
Monocypher (CC0) and Noise-C (MIT): see [THIRD-PARTY.txt](THIRD-PARTY.txt).
