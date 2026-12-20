# Visuals

A pocket video synth for the M5Stack CardputerZero. It draws in real time on the built-in screen, you play it from the
keyboard, and it moves with the music around you. No internet, no accessories.

![Echo](store/screenshots/echo.png) ![Tunnel](store/screenshots/tunnel.png)

| Key | What it does |
|---|---|
| `1` to `8` | Scene: plasma, tunnel, echo, stars, fire, kaleidoscope, blobs, spectrum |
| Hold `A` `S` `D` `F` `G` | Strobe, invert, mirror, zoom, glitch. They stack |
| `P` | Next palette, of five |
| `SPACE` | Tap the tempo, used when the room is quiet |
| Arrows | Move the picture |
| `T` | Tilt on or off; turning it on re-centres it |
| `M` | Microphone on or off |
| Hold `BACKSPACE` 3 s | Panic: scene, colours, position, tempo, tilt and microphone back to how they start |
| `H` | Help |
| `ESC` | Quit |

**Photosensitivity:** the strobe key flashes the screen, up to three times a second. The other effects can also change
the picture abruptly. Do not use them near anyone sensitive to flashing light.

**Microphone:** the sound is analysed in memory to follow bass, mids, highs and beats. It is never saved or sent, and
`M` stops the capture.

Tilt needs the CardputerZero's motion sensor; without it the arrows do the same job.

## Build

On the device: `make`. The package, on any computer with Docker: `make deb`, which leaves it in `dist/`.

`tests/screens.py` and `tests/audio.py` run on the device, beside the built program, with simulated keys and sound.

## Licence

GPL-3.0-only. The lettering in `font.h` is Terminus 6x12, under the SIL Open Font License (`packaging/OFL.txt`).
