# Fosfene

A pocket video synth for the M5Stack CardputerZero. It draws in real time on the built-in screen, you play it from the
keyboard, and it moves with the music around you. Named after
phosphenes, the lights you see when you rub your closed eyes. No internet, no accessories.

![Echo](store/screenshots/echo.png) ![Tunnel](store/screenshots/tunnel.png)

| Key | What it does |
|---|---|
| `1` to `9`, `0` | Scene: plasma, tunnel, echo, stars, fire, kaleidoscope, blobs, spectrum, ridges, aurora |
| `ALT` + `1` to `0` | Ten more: orbit, solids, rain, drops, cells, flow, scope, city, fractal, storm |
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
| `ENTER` `TAB` `E` | Add a step to the sequence, play or stop it, open its steps |
| `H` | Help, in seven pages: `Z` and `C` (or the left and right arrows) turn them |
| `ESC` | Quit, or close the help |

**Let it play:** pick a scene and the colours, press `FN` with the effects you want (`FN`+`ALT` for the second set), then
take your hands off. The combination goes on by itself until you quit; a sequence of one step keeps it.

## Sequences

Make a picture you like and press `ENTER`: scene, locked effects, colours and position become a step. Add up to 16, then
`TAB` plays them round and round. They follow the tempo tapped with `SPACE`. `E` opens the steps:

| Key | In the steps |
|---|---|
| `F` `X` | Pick a step; with `SHIFT` move it |
| `Z` `C` | Length, from 4 to 64 beats |
| `T` | How it comes in: cut, fade, wipe, melt (little blocks) or through (zooming into the old picture) |
| `S` `R` `BACKSPACE` | Show it, replace it with the picture on show, delete it |
| `1` to `4` | Four separate sequences |

They are saved by themselves in `~/.local/share/fosfene/sequences`, a text file.

**Photosensitivity:** the strobe flashes the screen, up to three times a second, and `FN`+`A` leaves it on. The other effects can also change
the picture abruptly, and the storm scene (`ALT`+`0`) lights the sky with lightning, at most once a second. Do not use them near anyone sensitive to flashing light.

**Microphone:** the sound is analysed in memory to follow bass, mids, highs and beats. It is never saved or sent, and
`M` stops the capture.

Tilt needs the CardputerZero's motion sensor; without it `Z` `X` `C` `V` do the same job.

## Build

On the device: `make`. The package, on any computer with Docker: `make deb`, which leaves it in `dist/`.

`tests/screens.py` and `tests/audio.py` run on the device, beside the built program, with simulated keys and sound.

## Licence

GPL-3.0-only. The lettering in `font.h` is Terminus 6x12, under the SIL Open Font License (`packaging/OFL.txt`).
