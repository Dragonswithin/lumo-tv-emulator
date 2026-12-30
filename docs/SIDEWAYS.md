# Sideways movies on the M60-D1

The test runs Lumo Player on a disposable guest with no HDMI source. The
guest reads original MP4 files from a read-only virtual FAT32 drive. It
gets no transcoder, movie server or hints about the correct orientation.

## Run the guest

From the built emulator worktree, select a local Lumo package directory
containing `release.tar`, `release.txt` and a build of Player in the archive.

```sh
~/AIControl/scripts/project_step.py nice -n 15 tools/check-sideways.sh "$OUT"
```

Append movie names without the extension to test a subset. Append
`upright` to run just the positive and negative controls. The controls
always run first. A successful control run returns 0. An incorrect or
refused requested clip returns 1. A failed control or guest setup stops
the check. Each line reports distinct frame numbers over the full clip,
clockwise turn after reflection, mirroring, color, jump and end coverage.
The first occurrence of each fault includes the phase, panel update
number and frame number where readable. A refusal at the title page
leaves orientation, colors and transport untested.

This command is for the private closed guest lab. It needs the installed
M60 rig, clean card maker, test starter, guest command client and reference
card. The [launcher](../tools/check-sideways.sh) names the local defaults.
It makes a disposable login and verifies the package checksum and version
before unpacking, the CPU engine hashes before launch and the unchanged
reference card at shutdown. It also needs the emulator build, Python with
NumPy and PySide6, and FFmpeg with libx264, AAC and display matrix support.
The rig and card stay outside this repository.

## Estimate picture reads

Start the same check with `LUMO_READBACK=1` to include the
[per-picture ARM read estimate](HARDWARE.md#reading-a-decoded-picture).

```sh
~/AIControl/scripts/project_step.py env LUMO_READBACK=1 nice -n 15 tools/check-sideways.sh "$OUT" upright
```

Remove `upright` for the complete set. Each trial lists the number decoded,
how many had uncached CPU reads, and every estimate over 33.3 ms. If no
picture missed, it prints the most expensive one observed. A video that
uses direct scanout can legitimately have zero CPU reads. In that case
the run gives no evidence for software rotation speed. The panel verdict
still refers to orientation, color and delivery. Timing is reported separately.

## What the panel check sees

The [generator](../tools/sideways_clips.py) makes four-second clips with
one reference frame, no B pictures, an independent picture each second
and an 80 ms, 1 kHz tone at seconds 0, 1, 2 and 3. The angle is the
counterclockwise correction FFmpeg reads from the track matrix, modulo 360.
The stored samples have the opposite turn. To generate just the files for
another test in the same private scratch step, run
`python3 -B tools/sideways_clips.py "$TMPDIR/movies"`.

The [guest trial](../tools/sideways_guest.py) observes the completed panel
composition after each change, including graphics and covers. It starts
before opening the title and keeps watching until 450 ms after return.
Once playback reaches 1.85 seconds it asks the guest to jump back to
one second. The control with no correction is a stream copy of the first
90° movie with its matrix removed. It must show up as turned and still
complete the jump and the end.

The [reader](../tools/sideways_panel.py) finds the active rectangle on
a 640 × 360 capture, determines orientation from four gray levels and
checks the four RGB colors repeated inside the transport bar's clear area.
A channel error above 28 fails. The upright picture's aspect ratio must
match the rotated square-pixel source within 5%. Three stripes must agree on 18 cells
encoding the zero-based frame number, clip number and five parity bits.
A single turned, mirrored, discolored, unreadable or foreign chart fails.
The checker allows black transitions and the dark Player menus. It checks
order, an unexpected advance beyond elapsed time plus 250 ms, the jump
target within 200 ms, and coverage of the first and last half-second.
An omitted frame reduces the count. A repeat or replay adds no new number.
This counts images actually composed by the emulator. It cannot see
updates superseded before composition, test the physical display or
speaker, or prove pixel accuracy outside the chart samples.
