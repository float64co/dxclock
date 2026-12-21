# dxclock

![dxclock showing the day/night map, satellite tracks and city clocks](screenshot.png)

A full-terminal world clock for radio amateurs: day/night map with the grey
line, amateur satellites with ground tracks and footprints, and city clocks.

    make && ./dxclock                # from Manchester, UK
    ./dxclock --lat 51.5 --lon -0.13 # or anywhere else; -g IO91 works too
    make test                        # SGP4 against Spacetrack Report #3
    make install                     # to ~/.local; with sudo, to /usr/local

Needs a UTF-8 terminal and `curl`. Colour depth is detected; force it with `-2` (256) or `-T` (24-bit). Use `-a` if tracks show up as boxes (automatic
on the classic Windows console).

While London is on GMT, the default clock row drops the separate UTC clock in
favour of Brasilia; London is highlighted as the UTC reference.

## Keys

| key     | action                          |
|---------|---------------------------------|
| `n` `p` | step to the next farther / nearer satellite |
| `c`     | jump to the closest one |
| `t`     | tracks for all satellites       |
| `l`     | labels                          |
| `]` `[` | time warp faster / slower       |
| `0`     | back to the present             |
| `f`     | fetch fresh elements            |
| `q`     | quit                            |

Satellites are ordered by distance over the ground from your position. The
order holds while you step through it and is retaken after 30 seconds idle.

## Map

`O` sun, `+` your station, `@` selected satellite, `*` other satellites.
The selected track is grey for the past quarter orbit and yellow ahead.

## Data

Elements come from AMSAT (`nasabare.txt`), cached in `~/.cache/dxclock` and
refreshed every 12 hours. Coastlines are from Natural Earth (public domain).

Objects with periods of 225 minutes or more use a simplified J2 orbit instead
of SDP4: fine for the map, not for pointing an antenna.

## License

MIT, copyright 2026 Luke Brooks. See `LICENSE`.
