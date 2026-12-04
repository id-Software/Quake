# XGLQuake

XGLQuake ports WinQuake 1.06 to Sun XGL on Solaris, targeting a SPARCstation
10 with a 60 MHz SM61 processor, 128 MB RAM, and Sun ZX (Leo) graphics. It
approximates textures with sampled-color polygons and draws the HUD and menus
with native XGL text and geometry. A similar approach can be seen at
[testglobe.dev](https://testglobe.dev/web). XGLQuake originated as a port
specifically for the ZX graphics card, so texture mapping is not supported yet 
but it will be added for Sun hardware that supports it.

The approximation done on the ZX with smooth-shaded polygons is very imperfect
compared to true texture mapping. This is inevitable to a degree but is being refined.
The intent here is provide software demonstrating 3D hardware that has very little
other software available. That it runs in a playable manner would be a bonus. It
does achieve approximately 17 FPS at 640x480 and 22 FPS at 320x240 on the test system.

## Quick start

### Build

Tested on Solaris 2.6. Install GNU make (tested on 3.8.2), GCC (tested on 4.3.6, for example from [tgcware](https://jupiterrise.com/tgcware/sunos5.6_sparc/stable/)), the [Sun XGL SDK](https://archive.org/details/xgl-solaris2.6), and OpenWindows development files.
From the repository root:

```sh
cd WinQuake
make -f Makefile.XGL
```

Run the same make command after source updates; it rebuilds affected files
using generated `.d` dependencies. See [build details](docs/build.md) for
SDK paths and when a clean build is needed.

Makefile.XGL assumes a SuperSPARC or better processor with `-mcpu=supersparc`.

### Game data and launch

Place the resulting `xglquake` executable in your Quake directory, alongside
`id1/`. Shareware uses `id1/pak0.pak`; registered Quake 1.06 uses `id1/pak0.pak`
and `id1/pak1.pak`. Game data is not included.

Run from that Quake directory:

```sh
./xglquake -winsize 320 240 +_snd_mixahead 0.3 +map e1m1
```

Official Quake 1.00, 1.01, and 1.06 shareware PAK directories are recognized.
See [game data and display setup](docs/setup.md) for alternate
locations and shareware restrictions.

### Quality

`+xgl_quality` sets the renderer's detail settings together, as one of five
rough tiers. Without it the renderer runs at **medium**. Only **medium** has
been tested on real hardware (Sun ZX) and the others are pure guesses as to
what might work, provided here as a starting point for your convenience. See [quality settings](docs/render.md).

```sh
./xglquake -winsize 640 480 +_snd_mixahead 0.3 +xgl_quality high
```

| Tier | Also called | In short |
| --- | --- | --- |
| `ultralow` | `cg12`, `cg` | The coarsest walls the renderer makes, detail only close by, a twelfth of medium's detail allowance. For a Sun CG12 (in theory if supported). |
| `low` | `sx` | Coarse walls near the viewer only, original model triangles, a sixth of medium's detail allowance. For a Sun SX, or for the highest frame rate on a ZX. |
| `medium` | `zx` | The default settings. The intended settings for a Sun ZX and SM61 processor. |
| `high` | `creator`, `creator3d` | Finer wall meshes to twice the range, four times the detail allowance, models subdivided twice. For a Creator3D. |
| `ultra` | `elite`, `elite3d` | The finest meshes the renderer makes, to four times the range, with ten times the detail allowance. For an Elite3D in theory. Note that this does not take advantage of hardware texture mapping at this time. |

A tier named after a board is a guess at settings for it, not a statement
that the board works. Which boards are expected to run XGLQuake at all, which
will not, and what each needs is listed under
[other Sun graphics hardware](docs/hardware.md#other-sun-graphics-hardware):
in short the ZX, SX and Creator3D work, the Elite3D should assuming XGL support, and the
CG12 is unknown.

`+xgl_quality sx` is the same as `+xgl_quality low`, and so on.

Options take effect in the order given, and the last word wins. A setting
after the tier changes that one setting and keeps the rest of the tier; a
setting before it is replaced by the tier's value:

```sh
./xglquake +xgl_quality high +xgl_detailtris 4096
```

is `high` with a detail allowance of 4096. The same works in the console:
`xgl_quality low`, and `xgl_quality` alone names the tiers.

The tiers are first approximations and have not been timed on any machine.
Quake saves four of a tier's settings in `config.cfg`: `xgl_alias_subdivide`,
`xgl_entity_triangles`, `xgl_sprite_cells` and `xgl_hudpieces`. Options on the
command line are applied after `config.cfg` and override it, `+xgl_quality`
included; a saved setting that is in use and is not the default is named in
one `XGL: saved settings in use` line at startup. So after a
run at another tier give `+xgl_quality` again, `medium` included, rather
than leaving it out.

### Common options

Most useful first. Everything else is in the
[full settings table](docs/render.md#renderer-settings).

| Command-line option | Purpose |
| --- | --- |
| `-winsize 640 480` | Set the window size. Smaller is faster. |
| `+_snd_mixahead 0.3` | Buffer 0.3 seconds of audio, which low frame rates need; see [audio](#solaris-audio-and-hardware-interfaces). |
| `+xgl_quality low` | Set all the detail settings together; see [quality](#quality). |
| `+xgl_detailtris 3072` | Set the allowance of detailed wall triangles a frame (3072 is the default). Larger shows more of the textures and costs frame rate. |
| `+xgl_alias_subdivide 0` | Keep the original triangles of models. By default near models are divided once; 2 divides them twice. |
| `+xgl_weapon_subdivide 0` | The same for the weapon in hand, which has its own setting. |
| `+xgl_shapes 0` | Draw every wall as a smooth mesh. By default walls whose textures have clear shapes are cut along them; see [texture shapes](docs/render.md#texture-shapes). |
| `+xgl_flatwall 0` | Sample the texture at each vertex of a wall that is not cut along shapes. By default such a wall is drawn in the one mean color of its texture, still lit across its triangles. |
| `+xgl_smp off` | Do without the helper thread on a machine with two or more processors; see [SMP](#smp). |
| `+xgl_profile 0` | No profiling, for measuring FPS. 1 prints summary timings, 2 detail. |

More detail draws more triangles and costs frame rate. The detail allowance
is not a cap on all drawn triangles; see
[world detail](docs/render.md#world-detail) for how triangles are placed.

### Measure performance

Measure FPS without profiling:

```sh
./xglquake -winsize 640 480 +_snd_mixahead 0.3 +xgl_profile 0 +timedemo demo1 > xglquake-timedemo.txt 2>&1
```

Then collect a detailed profile with the same resolution and detail settings:

```sh
./xglquake -winsize 640 480 +_snd_mixahead 0.3 +xgl_profile 2 +timedemo demo1 > xglquake-profile.txt 2>&1
```

Keep the console closed during playback and quit after each timedemo finishes.
See [profiling details](docs/profile.md#profiling-details) for interpreting the
results. According to AI analysis, in the Sun ZX the frame rate moves in
steps of whole retrace periods (12.7, 15.2, 19.1 FPS), so small savings may not
change the result, however this stepped behavior is not observed directly in real results:

Approximate XGLQuake 0.1.8 - 0.1.18 +timedemo 1 results at medium/normal quality (there was some variance
between testing parameters in these runs so these aren't all analogous results to each other). This may not reflect
current performance on the latest build and is for rough comparison only. There have been modest improvements
to performance in some circumstances since then.

| Machine | CPU | SMP | Graphics | 320x240 | 640x480 |
| --- | --- | --- | --- | --- | --- |
| SS20 | 2x 125 MHz HyperSparc | off | SX | 10.3 | |
| SS20 | 2x 125 MHz HyperSparc | on | SX | 10.6 | |
| SS20 | 200 MHz HyperSparc | off | SX | 12.6 | |
| SS10 | 60MHz SuperSparc | off | ZX | 22.3 | 15.7 |
| SS20 | 200 MHz HyperSparc | off | ZX | 25.2 | 17.6 |
| U1 | 200 MHz UltraSparc | off | Creator3D | 38 | 29 |

SMP may not make much if any difference at this time. 

## Hardware

### XGL benchmark

[xglbench](xglbench/README.md) tests basic graphics-card functionality and
performance and generates reports independently of the game. What it measured
on the Sun ZX, and how the renderer uses it, is in
[Measured on the Sun ZX](docs/hardware.md).

### Memory limits

Minimum system memory has not been determined.

Measured during a game on the SPARCstation 10 with the ZX (one reading,
3 December 2026): **about 28 MiB in RAM**, and 95 MiB of address space.

The game's own storage is limited to **about 40 MiB**, the sum of the table
below, with up to 8 MiB more for a moment while a map loads. RAM in use is
less than that until the caches fill, and Quake's heap takes RAM only as it
is used. The address space is larger because it also counts the XGL and X
libraries and whatever the ZX maps into the process; how that 95 MiB divides
has not been examined. The game has not been regularly tested with less than
the current test machine's 512 MB of memory.

| What | At most |
| --- | ---: |
| Quake's own heap, taken whole at startup | 16 MiB |
| World meshes | 8 MiB |
| Texture pixels | 8 MiB |
| Model colors and model meshes, 1 MiB each | 2 MiB |
| Program and fixed work space (estimated from a build on another machine) | about 4 MiB |
| Helper thread on a multiprocessor, with meshes waiting to be taken | about 1 to 2 MiB |
| **Total** | **about 40 MiB** |
| Examining textures for shapes, only while a map loads | up to 8 MiB |

The mesh, texture and model limits fill only as far as a map needs. When the world mesh
limit is reached, detailed meshes not drawn recently are released and faces
fall back to their coarse meshes; when the texture limit is reached, the
textures kept from the map before are released first, and beyond that the
game stops with an error rather than drop textures silently. The smaller
items are listed under
[memory limits in detail](docs/render.md#memory-limits-in-detail).

To see what the running game uses on Solaris, in kilobytes (address space,
then RAM); the reading above was 97756 and 28972:

```sh
/usr/bin/ps -e -o vsz,rss,comm | grep xglquake
```

### Solaris audio and hardware interfaces

Solaris audio uses `/dev/audio`, 11,025 Hz 16-bit stereo, and the original
mono fallback. The XGL-specific `xgl_snd_sun.c` retains those device interfaces
with a larger mixing buffer and corrected nonblocking submission. CD audio
remains the existing null driver. System services and BSD/UDP networking use
the original Solaris source files and libraries.

The original Solaris submission path writes at most 1,024 bytes per update,
only about 23 ms of stereo audio. The XGL path submits all available mixed
sound, retains unwritten data on partial writes/backpressure, and services
the mixer during rendering and cache preparation, at most every 25 ms. Its
default 0.3-second lookahead trades some sound latency for tolerance of long
frames. A single blocking graphics call longer than the queued audio can
still cause a gap; this is not an independent audio thread.

### SMP

A second processor is used by default if one is detected online. This may
be disabled by `+xgl_smp off` and requested by `+xgl_smp on`; `auto` restores
the default. The setting is saved in `config.cfg`. One helper thread is
started, however many processors there are, and it does three things:

- shares the work of loading a map: finding shapes in wall textures and
  fitting model colors to skins;
- prepares models and the weapon in hand (triangle preparation) while the main thread draws the
  world;
- builds the detailed and cut wall meshes, so that walls coming into view
  need not wait for the main thread to get to them.

Measured with XGLQuake 0.1.23 on the SS10 with two 60 MHz SM61s and the ZX,
`demo1` at 320x240: the shared map-loading work took about half as long
(7.6 s to 3.9 s) and the frame rate rose modestly, by about 7% (19.7 to
21.1 FPS). On one processor `on` starts the helper but it builds no wall
meshes, and is not expected to help. Details and method are in
[testing](docs/test.md#measured-with-two-processors-xglquake-0123).

Apart from that helper, and on any number of processors, the buffer switch
that ends each frame is made on a thread of its own since XGLQuake 0.1.26:
the switch waits for the display's next retrace, and the main thread now
starts on the next frame meanwhile. `+xgl_swapthread 0` puts the switch back
on the main thread; the setting is saved in `config.cfg`. Measured with
XGLQuake 0.1.26 on the SS10 with two SM61s and the ZX, `demo1` at 320x240:
20.7 FPS with the switch on the main thread, 23.1 FPS with the thread, about
12% more. See
[testing](docs/test.md#measured-xglquake-0126). With the weapon in hand
prepared by the helper as well (0.1.27), the same run gave 24.0 FPS and,
repeated with the same code, 23.5: single runs differ by about half a frame
a second.

## More documentation

- [Rendering and tuning](docs/render.md): how the renderer works and every setting.
- [Measured on the Sun ZX](docs/hardware.md): device timings behind those choices.
- [Profiling details](docs/profile.md): reading `xgl_profile` reports.
- [Build details](docs/build.md) and [testing](docs/test.md).
- [Game data and display setup](docs/setup.md).
