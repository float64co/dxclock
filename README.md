# dxclock

![dxclock showing the day/night map, satellite tracks and city clocks](screenshot.png)

A full-terminal world clock for radio amateurs: day/night map with the grey
line, amateur satellites with ground tracks and footprints, and city clocks.

    make && ./dxclock                # from Manchester, UK
    ./dxclock --lat 51.5 --lon -0.13 # or anywhere else; -g IO91 works too
    make test                        # SGP4 against Spacetrack Report #3
    make install                     # to ~/.local; with sudo, to /usr/local

Needs a UTF-8 terminal and `curl`. `m` switches between the colour and grey maps; `--grey` starts in grey. Colour depth is detected; force it with `-2` (256) or `-T` (24-bit). Use `-a` if tracks show up as boxes (automatic
on the classic Windows console).

While London is on GMT, the default clock row drops the separate UTC clock in
favour of Brasilia; London is highlighted as the UTC reference.

## Keys

| key     | action                          |
|---------|---------------------------------|
| `→` `↓` `n`, `←` `↑` `p` | step to the next farther / nearer satellite |
| Enter   | details panel (Enter, Esc or Backspace closes) |
| `c`     | jump to the closest one |
| `C`     | follow the closest satellite (`AUTO-C`, `--auto-closest`) |
| `E`     | follow the highest satellite or the next to rise (`AUTO-E`, `--auto-elevation`) |
| `/`     | search by name (Tab next, Esc cancel) |
| `e`     | edit the clock row              |
| `t`     | tracks for all satellites       |
| `l`     | labels                          |
| `m`     | colour / grey map               |
| `]` `[` | time warp faster / slower       |
| `0`     | back to the present             |
| `f`     | fetch fresh data                |
| `q`     | quit                            |

Pressing `C` is like pressing `c` on every frame. `E` follows the satellite
highest above your horizon, or the next to rise within 48 hours. If neither
exists, the selection stays put.

Press the same key again to stop following, or the other key to switch modes.
Stepping, pressing `c` or starting a search turns either mode off. At startup,
the last of `--auto-closest` and `--auto-elevation` wins.

Satellites are ordered by distance over the ground from your position. The
order holds while you step through it and is retaken after 30 seconds idle.

## Clocks

Clocks are white when the sun is up over the city, orange in twilight and blue
at night, to match the map. The UTC reference is yellow.

## Editing the clocks

Press `e`, pick a clock with the left and right arrows and press Enter. Search
by city, country or time zone, then Enter to choose. `q`, Esc or Backspace
leave the editor. The row is saved in `~/.config/dxclock/clocks`; delete that
file to get the default back.

## Map

`O` sun, `+` your station, `@` selected satellite, `*` other satellites.
The selected track is grey for the past quarter orbit and yellow ahead.

## Data

Elements come from AMSAT (`nasabare.txt`), cached in `~/.cache/dxclock` and
refreshed every 12 hours. Coastlines are from Natural Earth (public domain).

Objects with periods of 225 minutes or more use a simplified J2 orbit instead
of SDP4: fine for the map, not for pointing an antenna.

## Frequencies

Uplink, downlink and CTCSS tone (`PL`) come from [SatNOGS DB](https://db.satnogs.org/)
(CC BY-SA 4.0), a community database, cached and refreshed weekly. One link is
shown per satellite, without Doppler correction. Check before you transmit.

## License

MIT, copyright 2026 Luke Brooks. See `LICENSE`.
