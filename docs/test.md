## Development-host checks

Shareware recognition, CPU texture/mesh, native UI/entity/particle submission, audio
queueing and profiling tests need no SDK or game data. They run against
controlled engine/backend mocks. Alias color checks also use the real CPU
texture sampler to compare cached output with the original color calculation.
The texture tests compare every level of the reduced images with its
definition, for sizes that are halved evenly and for ones that are not, and
follow materials from one map to the next: kept when asked for again,
replaced when their texels differ, released when not, or early when their
memory or their place is needed. A box of texels about a point whose
coordinates are below zero must be the box about that point, to the texel,
at whole and fractional coordinates and for sizes that are not powers of
two.
The SMP tests use a real POSIX worker with controlled CPU counts and startup
failures to check mode selection, queuing, reclaiming of unstarted jobs,
draining, and shutdown; that jobs no frame waits for run after a frame's
own, finish in the order given, are collected once each and can be taken
back; that work shared out is done once, by the two threads between them,
with sound serviced while the caller waits; that the lock the two threads
share keeps each out while the other has it, with or without a worker; and
that a worker counts as having a processor of its own only where a second
is known to be online. The world and entity tests also cover drawing order
by native state, map-load mesh building, the per-frame build limit, detail
eviction and the identity record that lets model caches skip comparisons;
detail placed by contrast and by apparent size; and geometry submitted with
and without normals, including the copies walls keep for dynamic lights;
and that a face wholly outside the view is left out of the frame but found
built when the view turns to it.
The entity tests also draw a model as triangle strips and as separate
triangles and require the same triangles either way, from the serial path
and from the worker's output, and the mesh tests check the loader's two
records of which vertices are one point: on the skin, and in space.
The entity tests require a model drawn from its kept mesh to match the
same model drawn by direct recursion, check that each vertex of a model and
each middle of an edge is placed once, that light at a middle is the mean
of its ends', that nothing is kept for a pose, that a model's normals are
not bent by its scale, that of a face made once for each side only the
side facing the viewer is drawn, and that the weapon in hand is divided as
its own setting says, whatever the other models' setting and allowance,
and takes nothing from that allowance. They share that allowance out among
four models and require the nearest to have it first whatever their order
in the list, from wherever the viewer stands and reckoned in all three
directions; a model too large for what is left to be passed over for a
farther one that fits; models equally far to keep their order; and every
model that had some to keep it until another is half as near again, from
the serial path and with a worker. The flames of torches must keep their
own triangles, take nothing of the allowance and be fitted at no other
depth unless their setting says otherwise; then they must come after every
other model however near, by nearness among themselves, a flame that has
some keeping it from another flame but not from a soldier, and be divided
no deeper than their setting or the other models'.
The fit tests give `xgl_aliasfit.c` made-up skins. A plain skin comes out
plain, and a speck under a corner does not color it. A band of light
between corners is fitted to within 2% of the least misfit there could be,
found the long way by solving every corner's equation outright, and better
than either the texels under the corners or the means around them, at each
depth of subdivision. Triangles and their corners come in the renderer's
order; corners have only the skin's own colors, translated where there is
a translation; a skin repeats beyond its edges; and where nothing can be
fitted, or memory runs out at any request, nothing is written.
The entity tests check what is done with the fits, with the fitting itself
stood in for: that they are made when a map loads, for each skin and each
of its frames at each depth the settings allow, the weapon at its own, from
a copy of the model's commands with sound let go; that a model then drawn
has them corner for corner with no texel read, when first drawn, from its
kept mesh and from a worker; that they outlast the few kept sets of colors
and the map, go when their skin is loaded anew, and are bounded in number
and in bytes with none of a loading map's own giving way to another; and
that a failure, a skin with holes, a player's colors and the setting
changed in play are each dealt with once.
The shape tests examine made-up textures: which have shapes and which do
not, bands, sloping edges, where a repeat begins, and the frames of an
animated texture. A sign 32 texels square must be divided cut for cut as
the same picture at twice the size is, and grain, a swell and a glow must
have no shapes at any size. A block a little darker than its ground must
be cut out as a piece of its own and a fainter one left in. Of five like
bars every step must show all or none, and two sets in one picture each be
kept whole, while bars that do not stand out, or differ in width, or are
too small or too large to be details, are cut out one after another. That
rule is also tried on parts set down by hand: each condition for a match at
the value that just passes and the one that just fails, a part inside
another like it, a band whose two cuts are made together or not at all,
and where a step ends among numbers of cuts that would part a set. How a
part's color runs across it is compared, for every part of every division
made, with the plane nearest its texels found the long way, in each of red,
green and blue; a part of eleven texels must have no run and one of twelve
must; and tilted cuts that pass through the middles of texels must count
every texel on the side it is judged to be. The grain of a texture is
compared with the plain reckoning, texel by texel, for sizes from one texel
to the largest examined. Slabs under grain must have no shapes with the
grain counted and have them with it left out, blotched ones only at a
higher setting, and grain alone at none; the judgement is tried at the
values that just pass and just fail; and a division that ends before the
verdict is looked for, and one taken to its end on the strength of it, must
each go by the judgement asked for. A texture of more blocks than a repeat
may have pieces must have 96. A round lamp must have its four corners cut off at 45
degrees, and a square lamp, a vein across grain and a lamp too dim to be
sure of must have none. They cut faces along the result and check that the pieces
cover the face exactly, have the texture's colors, and share every corner
that lies along a side; that each piece says which repeat of the texture it
lies in, or that it runs across them all, and lies in the part of the
division it names. The world tests then draw such walls: their colors
and baked light, the steps of detail by distance, and the limits; a wall of
a small texture cut from as far as one of the same picture at full size; a
face too small to be allowed any ordinary triangle cut like the rest of its
wall; faces joined into walls and a wall cut at one step all over, made
coarser all together; a wall cut by its nearest face whether the view
reaches that face or not, so that turning toward it builds that face and
changes no other; a face with no cut mesh built before any other; a cut
wall, and a box drawn as an entity, kept cut a margin beyond where it would
first be cut, and beyond the range of detail, then plain at once with its
cut mesh kept for when it is wanted again; a wall or a door too far off
for any cut given the ordinary finer mesh within the ordinary range, with
what it was cut into gone, and left as it is in the ring beyond, when too
small for one, and when it is a box that shares its meshes with a nearer
box; two such walls with building limited to a mesh a frame; a picture of
96 tiles drawn as 96 pieces; the setting for grain, which has textures
examined again when it changes and at no other time; and load a map again
to see that nothing is examined twice. They try the three settings that make more
of such walls, each against a wall, a door and a box, at the ends of its
range and just inside and outside the distances it sets, and with a faint
texture whose cuts are not worth making from far off; the boxes' own
allowances for building and for drawing, which must neither wait for the
walls' nor take from them; and the run of color across a piece: one vertex
by hand, then a wall whose panel climbs in tone drawn in flat pieces and
again with runs, the same triangles, every corner within two levels of the
texture in all four repeats, another frame of the texture with runs of its
own, and a strip the width of the wall left in its one color.
The world tests also build walls with a stand-in for the worker, which runs
what it was given when the test says: between two frames, or in the middle
of one, when the walls have been ranked and are about to be drawn. A mesh
it builds must be the mesh the main thread builds, vertex for vertex,
ordinary and cut along shapes. A wall waits with the mesh it has, is drawn
after the others, and has its new mesh in the frame that asked when the
worker was quick and in the next when it was not: within what is left of
the frame's allowance, the highest in rank first, whether the frame draws
its walls in one pass or in two. The places are bounded, some kept for
boxes and only so many open to faces outside the view. What was built for
a face that now wants the other kind of mesh, or none, or whose cache has
gone, is thrown away and its memory freed. Another map, a changed setting
and a texture loaded again each stop the building first. The scratch space
is never used by both threads: the stand-in scribbles over it whenever the
lock changes hands, and requires the lock to be free when building is
stopped. With one processor the main thread builds as before, and a worker
forced on is given no mesh.
The shape tests examine textures with the worker's own copy of the
examination, alone and turn about with the other, and require the same
divisions; whatever frees a division must first have stopped the building,
while the division is still whole. The fit tests make two fits at once on
two threads and require each to be what it is alone, and the entity tests
that the fits of a loading map are put down, made together as work the
worker may share, and kept in the order they were put down.
The screen tests cover when an unchanged status bar is left in place, and
the UI tests that every picture name draws what it did before with
`xgl_hudpieces` off, and that with it on a picture is drawn from its pixels:
rectangles covering just what is not transparent, in the colors of what
they cover.
Run from `WinQuake/`:

```sh
make -f Makefile.XGL check
```

These tests require a modern host compiler and GNU-compatible linker. They
are separate from the native Solaris build. For complete engine compilation
and a host link with native API placeholders, run:

```sh
make -f Makefile.XGL host-check XGLHOME=/path/to/xgl-sdk
make -f Makefile.XGL native-contract-check XGLHOME=/path/to/xgl-sdk
```

The `host-check` target requires Python 3, a modern host C compiler, and the
actual Sun XGL SDK headers supplied separately. Host-only handwritten X11
and Solaris contracts provide declarations needed where native development
headers are unavailable. They are not substitutes for native libraries.
To use real X11 development headers instead, add
`HOST_X11_INCLUDE=/path/to/include` to the host-check command.
The executable generated by `host-check` is linked only, never executed; native API
placeholders abort if called. This catches unresolved engine symbols and
accidental OpenGL dependencies. The check also compares modified existing
shared engine files against `HEAD` under software and `GLQUAKE` preprocessing to
verify that their existing paths remain unchanged. Temporary artifacts and
the compiler log are reported by the script.

The `native-contract-check` target builds and runs mocked backend tests
against the SDK headers; it does not require Python. It captures SDK calls to check projection,
clipping, lighting selection/state changes and their count, gamma and
native font placement/cache behavior, including spaces kept inside text
runs. It also checks view placement after
resizing, strided/prepared vertex colors, cached/direct geometry batches of
points with and without normals, a clear that leaves the status bar's rows
alone and the mapping restored after it, queued UI text and rectangles and
their order and lifetimes, completion waits, and error diagnostics
with missing library message fields.
It does not rasterize those calls.

These host checks do not establish Solaris linking, SPARC ABI compatibility,
native font rendering, Sun ZX correctness, or performance. Validate changes
with a native build and game run on the target Sun, including map startup,
gameplay, audio, fonts, lighting, and transparency. No game assets are bundled
with the host checks, and host test results do not establish hardware FPS.

## Compare the buffer switch on and off its own thread

Since XGLQuake 0.1.26 a thread of its own makes the buffer switch that ends
each frame (`xgl_swapthread`, 1 by default; see
[the buffer switch thread](render.md#the-buffer-switch-thread)). It has been
checked on a development host only, against stand-ins for XGL and X. On the
Sun, start with a short run and watch it:

```sh
./xglquake -winsize 320 240 +_snd_mixahead 0.3 +xgl_profile 0 +timedemo demo1 > demo1-swapthread.log 2>&1
```

The log should have the line `XGL buffer switch: on a thread of its own` and
no `XGL error`. On the screen, look for anything that was not there before:
a frame shown twice or out of order, tearing, a status bar or console that
flickers, text missing for a frame. Then the same with the switch on the
main thread, which draws exactly as 0.1.25 did:

```sh
./xglquake -winsize 320 240 +_snd_mixahead 0.3 +xgl_swapthread 0 +xgl_profile 0 +timedemo demo1 > demo1-swapmain.log 2>&1
```

Compare the two frame rates. For where the time went, repeat both with
`+xgl_profile 1` and other log names: with the thread, `swap` is only the
time the main thread waited for it.

Play a map as well, with the mouse: keys, mouse buttons and turning should
feel as before, the console and menus should open and close, and resizing
the window from the video menu should work.

The game saves `xgl_swapthread` in `config.cfg`. After a run with
`+xgl_swapthread 0`, give `+xgl_swapthread 1` once, or enter
`xgl_swapthread 1` at the console, to have the default back.

### Without the waits within a frame: `xgl_uiwait 0`

From XGLQuake 0.1.28. The setting is described under
[the buffer switch thread](render.md#the-buffer-switch-thread); it is not
saved, so it has to be given with each run. First look at the picture, for
a minute or so of play:

```sh
./xglquake -winsize 320 240 +xgl_uiwait 0 +map e1m1
```

Pick something up and look at the message at the top, the status bar as its
numbers change, the console (pull it down and type) and the menus. Text
that is missing, cut off, flickering or drawn over by the scene means the
ZX does not keep the order, and the setting is to stay at 1. If all is as
it should be, time it against the run without the option:

```sh
./xglquake -winsize 320 240 +_snd_mixahead 0.3 +xgl_uiwait 0 +xgl_profile 0 +timedemo demo1 > demo1-uiwait0.log 2>&1
```

### Measured: XGLQuake 0.1.26

Runs of 3 December 2026 on the SPARCstation 10 with two 60 MHz SM61s and the
ZX, with the two commands above (`demo1`, 320x240, unprofiled):

| | `xgl_swapthread 0` | `xgl_swapthread 1` |
| --- | ---: | ---: |
| `timedemo demo1` | 20.7 FPS | 23.1 FPS |
| Average frame | 48.3 ms | 43.3 ms |

- The thread gained 5.0 ms a frame, about 12%. The estimate made from the
  0.1.23 profile was 4 to 5 ms.
- Reported as working well on the screen; no fault was reported.
- One run each. The `xgl_swapthread 0` figure is a little under the 21.1 FPS
  measured with 0.1.23 and the same settings, which is within what one run
  differs from another.
- Not measured with one processor.

## Compare single-CPU and SMP rendering on the Sun ZX

On the dual-processor machine, run the same executable from the directory
containing `id1/`. Use the same display, demo, game data, and detail settings
for both runs. The 320×240 window matches the supplied `demo1` profile.
On Solaris, `psrinfo` lists the processors and their online state.

```sh
./xglquake -winsize 320 240 +_snd_mixahead 0.3 +xgl_smp 0 +xgl_profile 0 +timedemo demo1 > demo1-serial.log 2>&1
./xglquake -winsize 320 240 +_snd_mixahead 0.3 +xgl_smp 1 +xgl_profile 0 +timedemo demo1 > demo1-smp.log 2>&1
```

Keep the console closed during playback and quit after each result appears.
The `XGL SMP:` status line in each run gives the requested mode,
online CPU count, and whether the worker started. Repeat each mode and
compare median elapsed time for the same frame count. At 15 FPS the frame
budget is 66.7 ms. Compare the same demo scenes for model pose, sampled
colors, lighting, and drawing order.

The game saves `xgl_smp` in `config.cfg`. To restore automatic selection
after testing, enter `xgl_smp auto` at the game console or give
`+xgl_smp auto` on the command line. Check this on both
machines. With both CPUs online, the dual-SM61 should report one worker.
The single-SM61 should report single-threaded rendering.

To locate a timing difference, repeat both commands with `+xgl_profile 2`
and separate log filenames. Use the unprofiled runs for the FPS comparison.
With the worker, the detail report has a line `SMP mesh building` that
says how many wall meshes it built per frame and how long it took over
them; with `+xgl_smp 0` the same building is in the main thread's
`mesh builds` time.

The worker also shares the loading of a map. Each log has the two lines
that say how long that took, `XGL: wall textures examined for shapes:` and
`XGL: model colors fitted to skins:`, for each map that had any to examine
or to fit; compare them between the two runs of the same demo:

```sh
egrep "examined for shapes|fitted to skins" demo1-serial.log demo1-smp.log
```

To see what the worker does for the walls, walk the same way through a
map with each setting and watch walls with clear shapes, such as the
panels and lights of `e1m1`, as they come into view: with the worker they
should be cut along their shapes as they appear, or a frame later, where
one processor fills them in over several frames.

```sh
./xglquake -winsize 640 480 +xgl_smp 0 +map e1m1
./xglquake -winsize 640 480 +xgl_smp 1 +map e1m1
```
The profiled single-CPU run of 19 November 2026, made before the changes
that [Measured on the Sun ZX](hardware.md) led to, recorded 969 frames in
77.3 seconds (12.5 FPS).

### Measured with two processors: XGLQuake 0.1.23

Runs of 3 December 2026 on the project's test machine, the SPARCstation 10
with the Sun ZX (`Sun:LEO`), after a second 60 MHz SM61 was added to it for
these tests (two CPUs online), with the commands above: `demo1` (map `e1m3`), 320×240,
registered game data, one run of each mode. These figures are for version
0.1.23; later versions may differ.

| | `xgl_smp 0` | `xgl_smp 1` |
|---|---|---|
| Wall textures examined for shapes (72, 19 with shapes) | 4.7 s | 2.4 s |
| Model colors fitted to skins (70) | 2.9 s | 1.5 s |
| Both, at map load | 7.6 s | 3.9 s |
| `timedemo demo1`, 969 frames | 49.3 s, 19.7 FPS | 45.9 s, 21.1 FPS |

- Map loading: the two shared passes took 3.7 s less, about half. The
  development host had predicted about 40% less.
- Wall meshes: in a third run with `+xgl_profile 2` (20.5 FPS, 47.2 s; the
  detailed profile costs some speed), the worker built 1.6 meshes a frame
  on average over the reports in which it built any (43 of 52), in 2.4 ms
  a frame of its own time; at most 5.3 meshes and 8.6 ms a frame. None of
  that is in a frame's own time. The main thread's wait for the worker's
  model preparation was never more than 0.5 ms a frame.
- No error was reported in any of the three logs.

What these do not show:

- `xgl_smp 0` switches off the whole worker, including the model
  preparation it has done since before 0.1.22. The 1.4 FPS is therefore
  the gain from the worker as a whole, not from the wall meshes of 0.1.22
  alone.
- Each mode was run once; the method above asks for the median of several.
- Whether walls coming into view are cut along their shapes sooner is a
  matter for the eye, with the `e1m1` walk above. It has not been reported
  yet.
- The machine was not run with one SM61 with this version. `xgl_smp 0`
  uses one of the two processors for the game; the other still takes the
  system's own work, so a machine with one processor may be slower than
  the `xgl_smp 0` column.
