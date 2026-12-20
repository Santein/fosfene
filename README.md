# Fosfene

A pocket video synth for the M5Stack CardputerZero. It draws in real time on the built-in screen, you play it from the
keyboard, and it moves with the music around you. Named after
phosphenes, the lights you see when you rub your closed eyes. No internet, no accessories.

![Echo](store/screenshots/echo.png) ![Tunnel](store/screenshots/tunnel.png)

| Key | What it does |
|---|---|
| `1` to `9`, `0` | Scene: plasma, tunnel, echo, stars, fire, kaleidoscope, blobs, spectrum, ridges, aurora |
| Hold `A` `S` `D` `F` `G` | Strobe, invert, mirror, zoom, glitch. They stack |
| Hold `ALT` + `A` `S` `D` `F` `G` | Trails, pixels, tiles, waves, colour cycle |
| `FN` + any of these | The effect stays on by itself; again to turn it off. With `ALT` too, for the second set |
| `BACKSPACE` | All effects off |
| `P` | Next palette, of five |
| `SHIFT`+`P` | Random colours, new ones each time |
| `SPACE` | Tap the tempo, used when the room is quiet |
| `Z` `X` `C` `V` | Move the picture left, down, right, up |
| `T` | Tilt on or off; turning it on re-centres it |
| `M` | Microphone on or off |
| Hold `BACKSPACE` 3 s | Panic: scene, colours, position, tempo, tilt and microphone back to how they start |
| `H` | Help, in four pages: `Z` and `C` (or the left and right arrows) turn them |
| `ESC` | Quit, or close the help |

**Photosensitivity:** the strobe flashes the screen, up to three times a second, and `FN`+`A` leaves it on. The other effects can also change
the picture abruptly. Do not use them near anyone sensitive to flashing light.

**Microphone:** the sound is analysed in memory to follow bass, mids, highs and beats. It is never saved or sent, and
`M` stops the capture.

Tilt needs the CardputerZero's motion sensor; without it `Z` `X` `C` `V` do the same job.

## Build

On the device: `make`. The package, on any computer with Docker: `make deb`, which leaves it in `dist/`.

`tests/screens.py` and `tests/audio.py` run on the device, beside the built program, with simulated keys and sound.

## Licence

GPL-3.0-only. The lettering in `font.h` is Terminus 6x12, under the SIL Open Font License (`packaging/OFL.txt`).
