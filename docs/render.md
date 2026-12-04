## Rendering and tuning

World, brush, alias and sprite materials remain CPU palette data. Geometry
is subdivided and sampled into vertex colors, then submitted to XGL as
smooth-shaded triangles; the
renderer does not upload textures or draw UI image rasters. BSP/PVS
visibility, brush/model transforms, animation and game collision use the
existing engine structures and rules. Sky and water use animated sampled
geometry. Menu, console and image-based labels use native stroke text
and geometric replacements, so their appearance differs from the original
pixel artwork; unknown pictures receive a labelled fallback. The status
bar's pictures are drawn from their own pixels, as rectangles of color.

Texture detail and sprite cutouts are geometric approximations. The XGL
renderer does not implement the OpenGL renderer's optional mirrors, projected
alias shadows or environment-map capture. Those features in the existing
OpenGL target are unchanged.

Several choices below follow from measurements of the target device; see
[Measured on the Sun ZX](hardware.md).

### Quality settings
What each tier sets:

| Setting | `ultralow` | `low` | `medium` | `high` | `ultra` |
| --- | ---: | ---: | ---: | ---: | ---: |
| `xgl_subdivide` | 256 | 256 | 128 | 64 | 32 |
| `xgl_detailerror` | 48 | 32 | 16 | 10 | 6 |
| `xgl_detailedge` | 48 | 32 | 16 | 10 | 6 |
| `xgl_detailface` | 32 | 64 | 192 | 384 | 1024 |
| `xgl_detaildensity` | 30 | 60 | 160 | 320 | 640 |
| `xgl_detailtris` | 256 | 512 | 3072 | 12288 | 32768 |
| `xgl_detaildistance` | 256 | 320 | 512 | 1024 | 2048 |
| `xgl_detailbuild` | 32 | 48 | 192 | 768 | 3072 |
| `xgl_shapes` | 1 | 1 | 1 | 1 | 1 |
| `xgl_shapeworth` | 1 | 1 | .5 | .5 | .5 |
| `xgl_shapedensity` | 1 | 1 | 2 | 2 | 2 |
| `xgl_shapereach` | 1 | 1 | 1.25 | 1.25 | 1.25 |
| `xgl_shapegrain` | 0 | 0 | .6 | .75 | .85 |
| `xgl_alias_subdivide` | 0 | 0 | 1 | 2 | 2 |
| `xgl_weapon_subdivide` | 0 | 0 | 1 | 1 | 2 |
| `xgl_flame_subdivide` | 0 | 0 | 0 | 2 | 2 |
| `xgl_entity_triangles` | 0 | 0 | 512 | 2048 | 16384 |
| `xgl_sprite_cells` | 2 | 4 | 8 | 12 | 16 |
| `xgl_hudpieces` | 4 | 8 | 16 | 32 | 64 |

The hardware names are guesses at what each board can draw. Sun's GBench
figures give the SX about a quarter of the ZX's shaded, Z-buffered
triangles (30,500 a second against 125,000); the CG12, an older board in a
slower machine, is taken as half of the SX again, with no figure behind it. The Creator3D and Elite3D are taken as roughly four and forty times
the ZX, with much faster processors to prepare the meshes. Only the ZX has
been run. On the faster boards the 8 MiB mesh cache, not the board, may be
what limits `ultra`.

### Renderer settings

| Setting | Default | Effect |
| --- | ---: | --- |
| `xgl_quality` | medium | A command, not a setting: `ultralow`, `low`, `medium`, `high` or `ultra`, or `cg12`, `sx`, `zx`, `creator` or `elite` for the same five by hardware, sets the detail settings below together. Settings given after it override it one at a time. See the [README](../README.md#quality) for what each tier sets. |
| `xgl_subdivide` | 128 | Edge length, in texels, above which a detailed mesh always splits an edge, clamped to 8–256; smaller is finer. |
| `xgl_detailerror` | 16 | Color difference, of 255, that a new vertex must make to be worth adding, clamped to 1–255; smaller is finer. |
| `xgl_detailedge` | 16 | Edges of this many texels or less are never split, clamped to 4–64; smaller is finer. |
| `xgl_detailface` | 192 | Most triangles in one face's detailed mesh, clamped to 4–1024. |
| `xgl_detaildensity` | 160 | Triangles a face may have for its apparent size: this times its area over its squared distance, up to `xgl_detailface`. Larger gives near faces their limit sooner; 0 gives every face `xgl_detailface`. |
| `xgl_detailtris` | 3072 | Detailed wall and brush-entity triangles per frame; faces beyond the allowance draw their coarse mesh. |
| `xgl_detaildistance` | 512 | Distance within which faces are considered for detail and water uses its finer grid. |
| `xgl_detailbuild` | 192 | Detailed-mesh triangles built per frame; one mesh is always allowed, 0 removes the limit. It does not apply while a worker on a second processor builds them: see [multiprocessor rendering](#multiprocessor-rendering). |
| `xgl_shapes` | 1 | Cut walls along the shapes of their textures where a texture has them; 0 draws every wall as a smooth mesh. See [texture shapes](#texture-shapes). |
| `xgl_shapeworth` | .5 | What a cut along a texture's shapes must gain, as a share of what `xgl_detailerror` and `xgl_detailedge` ask of a split in a smooth mesh, clamped to 1/16–4; smaller makes more cuts, and 1 asks the same of both. |
| `xgl_shapedensity` | 2 | How many times the pieces that `xgl_detaildensity` pays for at its distance a wall cut along shapes is given, clamped to 1–16. Item boxes have at least 4. |
| `xgl_shapereach` | 1.25 | How many times `xgl_detaildistance` a wall with shapes is cut out to, clamped to 1–4. Item boxes have at least 2. |
| `xgl_shapegrain` | .6 | Judge a texture with grain, such as stone blocks, planks or plated metal, with its grain left out as well: the share of a smooth mesh's color error that the texture's pieces may then leave for its walls to be cut along shapes, clamped to 0–.95. Larger passes more textures, for more wall triangles; 0 judges none that way. |
| `xgl_shapeshade` | 1 | Let the color of each piece of a cut wall run across it as its part of the texture does; 0 draws each piece in one color. |
| `xgl_flatwall` | 1 | 1 (the default from XGLQuake 0.1.31): a wall that is not cut along its texture's shapes is drawn in one color, the mean color of its whole texture, instead of the texture's color sampled at each vertex. The wall is lit at every vertex as before; only the texture color is flat, and its triangles are placed by the light alone (see [world detail](#world-detail)). Walls cut along shapes (`xgl_shapes`) are unaffected and still preferred. 0 samples the texture at each vertex, as before 0.1.30. Changing it rebuilds the wall meshes. Not saved in `config.cfg`. |
| `xgl_alias_subdivide` | 1 | Alias subdivision depth, 0–2; distant models use less. The weapon in hand and the flames of torches have their own settings. |
| `xgl_weapon_subdivide` | 1 | How many times the triangles of the weapon in hand are divided in four, 0–2. It is not held to `xgl_alias_subdivide` or `xgl_entity_triangles`, and takes nothing from that allowance. See [view weapon](#view-weapon). |
| `xgl_flame_subdivide` | 0 | How many times the triangles of a torch's flame may be divided in four, 0–2, and never more than `xgl_alias_subdivide`. At 0 flames keep their original triangles; above it they are divided after every other model in view has had its share of `xgl_entity_triangles`. See [animated models](#animated-models). |
| `xgl_alias_strips` | 4 | Fewest triangles a run of a model's triangles must have to be sent as a triangle strip; 0 sends every triangle separately. |
| `xgl_alias_fit` | 1 | Give the corners of a model's triangles the colors that fit its skin best, worked out when a map loads; 0 gives each the texel it lands on. A change takes full effect at the next map load. See [model colors](#model-colors). |
| `xgl_entity_triangles` | 512 | Additional alias subdivision triangles per frame, for every model but the weapon in hand, the nearest models first; original model triangles remain. |
| `xgl_sprite_cells` | 8 | Sample grid per sprite dimension, clamped to 2–16. |
| `xgl_playercolors` | 1 | Apply original player shirt/pants palette translations to sampled skins. |
| `xgl_ambient` | 1 | Ambient contribution, clamped to 0–1; below 1 keeps the world illuminated. |
| `xgl_maxlights` | 4 | Maximum native point lights, clamped to 0–4. |
| `xgl_lightfalloff` | 2 | How fast a dynamic light fades with distance, clamped to 1–64; 1 is the slowest and brightest. |
| `xgl_lightrange` | 4 | Distance, in light radii, beyond which geometry is not illuminated by a dynamic light; 0 removes the limit. |
| `xgl_alias_shade` | 1 | Shade models on the CPU and submit them unlit; 0 uses native illumination. |
| `xgl_hudpieces` | 16 | Rectangles of color a status-bar picture is drawn in, besides those its outline takes; 0 draws labelled stand-ins instead. |
| `xgl_keepbar` | -1 | Leave an unchanged status bar in place instead of clearing and redrawing it: -1 in small windows only, 0 never, 1 whenever possible. |
| `xgl_smp` | -1 | Worker thread on a second processor, which prepares models, shares the work of loading a map and builds wall meshes: -1 or `auto` automatic, 0 or `off`, 1 or `on`. See [multiprocessor rendering](#multiprocessor-rendering). |
| `xgl_swapthread` | 1 | Make the buffer switch on a thread of its own, so that the next frame's computing overlaps the wait for the retrace; 0 makes it on the main thread, as before 0.1.26. See [the buffer switch thread](#the-buffer-switch-thread). |
| `xgl_profile` | 0 | 1 reports graphics timings and native call counts; 2 adds preparation and cache detail. Output goes to the terminal once per second. |
| `_snd_mixahead` | 0.3 | Audio lookahead in seconds for XGL; an existing archived value overrides this default. |
| `r_wateralpha` | 1 | Water opacity; values below 1 request native blending. |

Changing `xgl_subdivide`, `xgl_detailerror`, `xgl_detailedge`,
`xgl_detailface`, `xgl_detaildensity`, `xgl_shapes`, `xgl_shapeworth`,
`xgl_shapedensity` or `xgl_shapeshade` rebuilds the mesh cache. Textures
are not examined again for it. Changing `xgl_shapegrain` rebuilds it too,
and has every wall texture examined again as when the map loaded: which of
them have shapes was settled the other way.

Settings in configuration files or command-line options override these
defaults. In particular, `xgl_entity_triangles` is saved in `config.cfg`, so
an older saved value remains in effect until changed.

The original `r_dynamic`, `r_fullbright`, `r_novis`, `r_drawentities`,
`r_drawviewmodel`, `viewsize`, `fov`, `gamma` and `r_speeds` controls are also
available.

### Lighting

Baked BSP lighting and animated lightstyles are folded into the sampled
vertex colors, so the world needs one shading pass. A small light floor keeps
dark materials from going fully black, which lets native lights, which
multiply the vertex color, still show on them. This intentionally
approximates Quake's additive dynamic lighting.

Dynamic lights are XGL point lights: the `xgl_maxlights` lights nearest the
viewer, at most four. XGL attenuates a light by 1/(C1 + C2·d) and offers
nothing steeper, so a light's strength at distance d is
1/(1 + `xgl_lightfalloff`·d/radius). With the default of 2 that is two thirds
at a quarter of the light's radius, a third at its radius and a ninth at four
radii. Quake's own lights end at their radius; these never quite do. A light
multiplies the vertex color, so it shows most on dim surfaces and cannot
brighten one that is already at full brightness.

Only geometry a light can reach is illuminated: walls that face a light and
lie within `xgl_lightrange` radii of it, and brush entities whose bounds do.
Every other wall, and every wall while no dynamic light is active, is
submitted unlit with identical colors, which the device draws considerably
faster. A light that reaches nothing visible is switched off. At the default
range of four radii the light that is cut off adds about 11% to a surface
facing it directly. A larger `xgl_lightfalloff` draws the light in toward its
source and makes that step smaller, at the price of a fainter light: 8 left a
muzzle flash barely visible. `xgl_lightfalloff 1` with `xgl_lightrange 0` is
the original behavior, a slow falloff applied to every wall facing a light.
`xgl_ambient` below 1 keeps every wall illuminated.

Animated models are shaded on the CPU and submitted unlit. Each vertex color
is multiplied by ambient light plus a fixed directional fill from above,
which is the sum the device used to compute. That light is worked out at the
model's own vertices and runs evenly between them, whether or not the model
is [subdivided](#animated-models). A dynamic light within reach
raises the whole model's light level by its radius less its distance, as
Quake does, instead of lighting the side that faces it. `xgl_alias_shade 0`
returns models to native illumination by the fill and every dynamic light.
The two torch flame models are drawn as sampled. Sky and water are never
illuminated.

Translucent water and screen color effects use native blending; palette
effects appear as native overlay geometry.

### World detail

Every face has a coarse mesh: its own polygon, cut into a zig-zag of
triangles and colored at its corners. Faces near the viewer may also get a
detailed mesh, which starts from the coarse one and adds triangles where they
would show something:

- An edge longer than `xgl_subdivide` texels is always split. That keeps
  baked light adequately sampled across large plain faces.
- Any other edge is split if a vertex at its middle would differ, in any
  color channel, by more than `xgl_detailerror` of 255 from what its two ends
  already interpolate. The comparison is of filtered texture times baked
  light, so texture shapes and shadow edges both attract triangles and even
  areas get none. With `xgl_flatwall` on (the default) the wall shows one
  color, and from XGLQuake 0.1.32 the comparison is of that color times
  baked light: every triangle goes to where the light changes, and none to
  shapes of a texture the wall does not show.
- The difference is judged relative to the light there: divided by the
  brighter of the two baked light levels, as a fraction of full light and
  never less than a quarter. A texture in shadow then earns the triangles
  the same texture earns in the open, where an absolute difference would
  leave dim walls coarse beside bright ones.
- An edge whose middle agrees is not let pass on that alone. It is walked at
  the finest spacing a mesh may reach, up to 16 points, and each triangle is
  looked at in its middle and toward its corners; whatever that finds,
  further splits close in on. Otherwise the same texture is caught on one
  wall and missed on the next, according to where their corners happen to
  fall. These second looks stop once the edges already marked would use all
  the triangles the face may have.
- Edges of `xgl_detailedge` texels or less are never split, and a face never
  gets more triangles than its limit. When that limit binds, the edges with
  the largest differences are split first.
- The limit follows how large the face appears: `xgl_detaildensity` times
  its area over its squared distance, at most `xgl_detailface`. A face is
  built with half as many again in hand, and built again, larger, once the
  viewer has come close enough to double what it may have. Walking away
  keeps the finer mesh. One whose limit would be under 8 triangles keeps its
  coarse mesh. With a density of 0 every face may have `xgl_detailface`
  triangles at any distance, as before; the frame's allowance then goes to
  the first few large faces and the rest of the room stays coarse.

Every triangle that has a split edge uses the same new vertex, so no seam can
open inside a face. Each distinct vertex is colored once and shared by the
triangles around it. Its texture color is the mean of a box of texels about
three quarters as wide as the spacing of the vertices around it, taken from
reduced RGB images. Those share the material memory budget and are never
uploaded as XGL textures. Where a texture's coordinates are below zero the
box lies about the vertex as it does anywhere else; until 0.1.18 it was
taken one texel off there.

A mesh therefore shows a texture's shapes at about the scale of its
triangles: with the defaults, features of roughly 16 texels and more, such as
arches, discs, panels and borders. A pattern finer than that, such as small
bricks, averages to one color and is given no triangles. Colors that run
smoothly from vertex to vertex also soften every edge they cross; textures
with clear shapes are therefore drawn another way, described under
[texture shapes](#texture-shapes).

- Coarse meshes and their texture samples are built while the map loads, up
  to five eighths of the world cache; faces beyond that, on very large maps,
  are built when first seen.
- Detailed meshes are built on demand, at most `xgl_detailbuild` triangles
  per frame, so entering a new area fills in over a number of frames instead
  of stalling one. A face with nothing to show in more detail is examined
  once and keeps only its coarse mesh. On a machine with a second processor
  they are built there instead, outside the frames and without that limit:
  see [multiprocessor rendering](#multiprocessor-rendering).
- Each frame, visible faces within `xgl_detaildistance` are ranked by
  projected size and the largest receive their detailed mesh until
  `xgl_detailtris` triangles are used. A face detailed in the previous frame
  ranks slightly higher, so faces near the cut-off do not flicker between
  their two meshes.
- A face that lies wholly outside the view is left out of the frame. The
  engine tests leaves against the view by their boxes and marks every face
  of a leaf that reaches in, so about half the triangles found that way
  belong to faces the view cannot show: 56%, 49% and 46% in replays of the
  three shareware demos. Each face's own box is therefore tested against the
  planes of the view that its node may cross. A face outside is not drawn,
  colored, lit or animated and takes nothing from `xgl_detailtris`. It is
  still built, after the faces in view and as far as the same allowance
  would reach, so that turning toward it finds its detailed mesh ready.
- When the 8 MiB world cache is full, detailed meshes that have not been
  drawn recently are released to make room. Coarse meshes are kept.
- External brush models such as ammo and health boxes keep meshes of their
  own for the length of the map: up to 16 models of at most 64 faces each.
  Larger or further ones are streamed.

When a mesh cannot be built at all the face is still drawn, streamed as a fan
each frame.

Meshes are stored as XGL color points, a position and a color, without a
normal: illumination is the only thing that reads one, and nearly every wall
is drawn unlit. The device draws such points about a tenth faster and the
meshes are a third smaller. A wall that a dynamic light reaches is drawn
from a second copy that has the face's normal, made the first time it is
needed, kept in step with the wall's colors, and given up when the cache is
short of room and no light has reached the face for a while. Without room
for a copy the wall is illuminated all the same, copied out with its normal
each frame. Sky, water, sprites, particles and CPU-shaded models are color
points too; a native call holds points of one kind.

Light, lightstyle and gamma changes recolor a mesh's distinct vertices from
their stored texture samples with integer arithmetic. The texture is not
sampled again and the mesh keeps its shape, which was decided with every
light style at its nominal level.

### Texture shapes

Some textures are made of a few shapes of nearly one color each: a panel, a
light strip, a door's grooves, a border. A smooth mesh blurs such shapes,
because every triangle fades from one vertex color to the next. A wall of
such a texture is instead cut along the shapes, and each piece is drawn in
its own color, under the baked light at its own corners. `xgl_shapes 0`
turns this off and draws every wall as a smooth mesh.

Each wall texture is examined once, while the map loads:

- The repeat of the texture is divided by the straight cut that most reduces
  its color error, then either part by its best cut, and so on, up to 96
  pieces. Cuts along the texture's axes are tried at every texel, singly and
  in pairs that take out a thin band of 2 to 12 texels, such as a groove or
  a strip.
- Once the texture is known to have shapes (the verdict is below), the
  division goes on until no cut gains what the nearest wall would ask of
  one at the default detail settings. Until 0.1.17 it stopped at four times
  that, and left faint things in their ground and some shapes half cut out,
  the cross on a health box among them. The textures with shapes have 37
  pieces at the median where they had 16. A repeat could have 48 pieces
  until 0.1.18, and 22 of the 62 textures with shapes then had as many as
  they could; with 96, two do. A wall shows more than 48 of them only from
  within about 95 units, and a box from within about 135.
- Where the edge a cut found lies differently in the two halves of a part,
  the cut is tilted to follow it, and kept only if the color really steps
  across the tilted line along its whole length. A part with a tilted side
  is also tried with a cut parallel to that side, since an outline is often
  a thin line of its own color.
- A round or chamfered shape, once upright and level cuts have boxed it
  in, has corners of another color. Each corner of a part's box is tried
  cut off at 45 degrees, 3 to 32 texels a leg, in place of the part's
  upright cut: a round lamp becomes an octagon and not a square or a
  staircase. Such a cut is made only where the color steps clearly across
  it along its whole length and the corner it cuts off is of one color; the
  corner of a square, or a vein across grain, is left alone.
- Tilted cuts must not lose what plain ones had. If, with as many pieces as
  the verdict below looks at, the division with tilts and corners describes
  the texture worse than upright and level cuts alone, the plain division
  is used.
- A piece is drawn in the color of what mostly fills it: the mean of its
  texels without the darkest and the brightest fifth, so that a thin line or
  a few specks not yet cut out do not tint it.
- That color may run across the piece. A panel lit from one side, a pipe or
  a bevel is one shape whose color climbs from edge to edge, and in one
  flat color it is wrong at both edges. For each part of the division the
  plane nearest its texels is found, in each of red, green and blue, and
  its two slopes are kept with the part's color. A piece is then drawn in
  its color at the middle of its texels and lighter or darker toward its
  corners as the plane slopes. This costs no triangles: a piece had a color
  at each corner already, all of them the same. A part of fewer than twelve
  texels has no run; neither has a piece along a way in which it runs
  across every repeat of the texture, since the texture repeats and a run
  cannot; and a run goes on at most two texels past its part, which is
  enough for a line of mortar too thin to be cut off beside a brick.
  `xgl_shapeshade 0` draws each piece in one color.
- The repeat is taken to begin where the picture has an edge, so that the
  border between repeats is not one more line through a shape.
- The texture is drawn this way only if the pieces describe it distinctly
  better than a smooth mesh with as many triangles would: they must leave at
  most 85% of its color error.
- Grain counts in both errors alike, since neither pieces nor a smooth mesh
  can show it, and under much of it the one error is hardly less than the
  other however clear the texture's shapes are. Stone blocks, planks and
  plated metal failed for that, joints and all. A texture is therefore
  judged a second way as well, with its grain left out. The grain is
  measured as what each texel differs by from the mean of the nine texels
  about it, and is taken out of both errors, squared; the texture has
  shapes if the pieces then leave at most `xgl_shapegrain` of what the
  smooth mesh leaves, six tenths at the default. A texture that passes the
  first way is never failed by the second. One whose smooth mesh leaves
  next to nothing but grain, under two levels of 255, is not judged the
  second way: there is nothing to tell by. Rock, brick and most wood and
  rough metal pass neither way and are drawn as before. `xgl_shapegrain 0`
  judges every texture the first way only, as before 0.1.18.
- A small texture is examined at its own scale. A sign 32 texels square has
  as much to show as a panel of 64, but a mesh with a vertex every 16 texels
  has four vertices for it and pays for two pieces, and on two pieces no
  sign passes. Along a side shorter than 64 texels a texture is therefore
  compared with a mesh of four cells, as the same picture drawn 64 texels
  long would be, on the pieces that mesh pays for: nine for a square one.
  A cut is asked for as much less as the texture has fewer texels than a
  square of 64. A picture and the same picture at twice the size are then
  divided alike, cut for cut. Grain, a smooth swell or a glow without an
  edge still has no shapes at any size.

In the shareware episode this selects between none and nearly half of a
map's wall area: about 44% in `e1m1`, 35% in `e1m5`, 18% in `start`, 15% in
`e1m6`, 3% in `e1m2`, 2% in `e1m8` and under 1% elsewhere, and four fifths
of the faces of the ammunition and health boxes. Of the 97 wall textures
with a side under 64 texels, 58 had shapes before grain was left out:
arrows, the exit sign, keys, runes, buttons, small lights, trim strips and
the box faces.

Leaving the grain out adds eight textures at the default of .6: planks,
the sides of platforms, a slipgate's trim and plated metals. Nearly all the
wall area they add is one plated metal that covers an eighth of the walls
of `e1m6`, where 2% were cut before. Higher settings add many more. At .75,
which `high` has, 87 textures have shapes where 62 had, and 63% of the wall
area of `e1m2` is cut, 41% of `start`, 24% of `e1m6` and 22% of `e1m4`; at
.85, 123 textures. The walls so added are cut along their joints and plates
and stay grainy in between, which no mesh can show: in `demo3`, which plays
in `e1m6`, the color error of all the walls against the full textures falls
from 7.2 to 7.1 of 255, for 61% more wall triangles.

A face is cut by the lines of its texture's division, repeated as the
texture repeats. Pieces share their corners along their sides, so no seam
can open between them, and a piece longer than `xgl_subdivide` texels is
halved so that baked light is still sampled along it. How many of the cuts
are made depends on a step of detail that follows the distance:

- A repeat of the texture gets as many pieces as `xgl_detaildensity` pays
  for at that distance, times `xgl_shapedensity`, in steps of 1, 2, 3, 4,
  6, 8 and so on. At the default of 2 a wall has, at any distance, the
  pieces it would otherwise have from seven tenths as far.
- A step shows matched pieces all or none. The bars of one light, four
  lamps in a row, the gaps between the letters of a sign are so many of one
  thing, cut out one after another; a step that made just the cuts it pays
  for would stop among them and show one bar of five, then two. Pieces are
  matched when they are of one size, to within an eighth or a texel, and
  of one color, to within 20 levels of 255; each stands out from what it
  was cut from, by 24 levels in some one of red, green and blue; each has
  at least 12 texels and one part in 250 of the repeat, and under a third
  of it; and none lies inside another. A step may end wherever it parts no
  such set: at the place nearest, as a proportion, to the pieces it pays
  for, and at most at twice as many. Until 0.1.17 a step could end only
  where every cut it made was worth half as much again as any it left out.
  That kept like things together, but it also held a step back among cuts
  that only cost about the same, and many steps made few or none of the
  cuts they had pieces for. Over the shareware textures, divided as they
  now are, 22% of steps showed half or fewer of their pieces under that
  rule, and 4% still showed a matched set in part; now 1% show half or
  fewer and none shows a matched set in part.
- A wall is cut alike all over. Faces in one plane, facing one way, with
  one texture laid one way, that are joined by their edges are one wall,
  found when the map loads. The whole wall is cut at the step its nearest
  face asks for, so that the pattern runs unbroken across it. Left to their
  own distances, more than half of the neighbouring faces of such walls
  were cut differently. The far end of a long wall is in consequence cut
  finer than its distance alone would have it.
- The nearest face is the nearest from where the viewer stands, in view or
  not. Turning the head, which takes the near end of a wall out of view and
  brings it back, therefore changes nothing: only walking does. Counting
  only the faces in view, the rest of a wall went coarser or plain when its
  near end left the view, and was built finer again when it came back. In
  replays of walks through `e1m1`, `e1m5` and `start` this costs 2 to 4%
  more wall triangles and builds up to a fifth fewer meshes.
- A repeat of a small texture gets the pieces that one of 64 texels square
  would. By its own texels a sign 32 texels square would have fewer than
  two pieces from 200 units and stay plain; it is cut out to about 385 by
  `xgl_detaildensity` alone and 545 at the default `xgl_shapedensity`, as a
  panel of 64 is.
- A cut must also be worth its triangles: `xgl_shapeworth` times what a
  split in a smooth mesh must gain (`xgl_detailerror` and `xgl_detailedge`).
  At 1 the two are asked the same, and walls were then not cut until the
  viewer stood close: three in four of the faces 128 to 256 units off, and
  under six in ten of those 256 to 384 off. A shape left out shows more
  than the same error spread through a smooth mesh, and at the default of
  .5 a cut is made for half as much. Nearer than about 160 units, where a
  texel is wider than a pixel, a cut needs to be worth less still. A small
  texture's cut is weighed as the same cut at full size would be. A part
  that would be narrower than a pixel and a half is not cut off, whatever
  the size of the texture: it would only flicker.
- A wall is made finer as soon as the frame's building allows, but coarser
  only when it asks for half the pieces or fewer, and then one wall every
  four frames, all its faces following one another so that it is not long
  cut two ways. A step that would make the same cuts as the mesh a wall has
  does not build it again.
- A face that should be cut and has no cut mesh at all is built before any
  other mesh in the frame. A wall that is plain where it should be cut
  shows more than one a step too coarse, and walking into a room of such
  walls a third of them used to wait their turn, plain, for some frames.
- A wall with shapes is considered for cutting out to `xgl_shapereach`
  times `xgl_detaildistance`: 640 units at the defaults, where other walls
  have 512. A large texture has pieces to show from farther off than the
  detail range, and went plain at the range all at once. No finer mesh is
  built in that ring for a wall without shapes.
- A wall that is cut stays cut until its nearest face is about 1.4 times
  as far off as where it would first be cut, and a cut face stays in range
  of detail as far beyond its range. Stepping back and forth across either
  distance then changes nothing. Beyond that the wall is cut no longer,
  all of it at once.
- A wall too far off for any cut is drawn as a wall without shapes is.
  Within `xgl_detaildistance`, if it is large enough for a finer mesh at
  all, eight triangles or more, it has the ordinary one, and what it was cut
  into gives way to that. Until 0.1.18 it had only its coarse mesh there: a
  large panel some way off was a few flat triangles among finely meshed
  neighbors. In the ring beyond that range, or too small for a finer mesh,
  it has its coarse mesh, and the cut meshes it had wait in the cache and
  serve again if it is cut again before their memory is wanted. At the
  default settings walls are cut from so far off that this changes little:
  under half a percent more wall triangles in the replays. With
  `xgl_shapeworth`, `xgl_shapedensity` and `xgl_shapereach` at 1 and the
  rest as at `medium`, the color error of walls with shapes falls by up to
  .14 of 255 for under 1% more. The boxes are left out of it: every box of
  a model is drawn from the same meshes, and one too far off to be cut must
  not take what a nearer one is drawn from.
- One face has at most 256 triangles. A large face of a busy texture is cut
  at the finest step that fits; that is found out the first time and
  remembered.
- These walls take part in the frame's detail allowance like others, with
  two differences. Their faces rank by nearness alone, so that when the
  allowance runs out it is the far walls that go plain and not the small
  faces of a near one; and they may run a quarter over `xgl_detailtris`
  before any is left plain.
- The boxes of health and ammunition are cut along shapes as walls are, on
  terms of their own: a box is small, few are in view at once, and it is
  what the player is looking for. A box has at least four times the pieces
  for its distance and twice the detail range, whatever the walls have. Its
  faces are built from an allowance of their own, half of `xgl_detailbuild`,
  so that they do not wait behind the walls of a room just entered, and
  drawn from one of their own, a quarter of `xgl_detailtris`, so that they
  are not left plain when the walls have spent theirs. Neither takes
  anything from the walls. Doors and platforms are walls.

An animated texture keeps one division for all its frames, that of the
frame with the most pieces, and each piece takes the color it has in the
frame showing. The mesh is not built again as the texture changes.

Examining the textures adds to the time a map takes to load, and the engine
reports how long it took. On the SM61 the 72 textures of `e1m3` and its
item boxes, the map of `demo1`, took 5.3 seconds. The examination was then
made to do 43% less work for that map, and 35% less over the whole
shareware episode, with the same result for every texture, and took 3.0
seconds on the machine. Examining small textures at their own scale divides
more of them to the end: about 11% more work for that map and 7% more over
the episode, counted on a development host and not yet timed on the
machine. Dividing textures further and working out how each part's color
runs added to it again in 0.1.17: the renderer's work as `e1m1`, `e1m5` and
`start` load takes 11%, 6% and 19% longer on a development host, also not
yet timed on the machine. More pieces to a repeat and the measuring of
grain add to it once more in 0.1.18: 20%, 16% and 17% for the same three
maps at the default settings, and 12% for `e1m6`. `high` and `ultra` pass
more textures and so divide more of them to the end: there the three maps
take 20 to 39% and 55 to 127% longer than in 0.1.17. None of that is timed
on the machine either. With a second processor the textures are examined
two at a time, which takes about four tenths off that work on a development
host: see [multiprocessor rendering](#multiprocessor-rendering).

A texture is examined once for as long as it stays loaded, not once a map.
While a map loads, the textures of the one before are kept; one the new map
asks for again, the same texels under the same name, is the same material
as before, with its reduced images and its division. The others are
released when the map has loaded, or sooner if their memory is wanted. The
same map again, as after a death, therefore examines nothing, and `e1m4`
after `e1m3` examines 49 textures where it would examine 71 from nothing.

Replayed off the machine on the same maps, walls cut this way cost about
what they cost before: in views of `e1m1`, 1725 wall triangles a frame
against 1785, with the mean color error against the full textures down from
9.9 to 9.4 of 255. Those figures are from before faces outside the view
were left out. Small textures were brought in later: in the same views of
`e1m1` the wall triangles stayed at 1017 a frame, and in replays of the
three demos the world's triangles rose by 1 to 3%, mostly on the boxes;
detailed meshes were built 9 to 18% more often.

With 0.1.17, in replays off the machine of walks through `e1m1`, `e1m5` and
`start`, measured against the full textures:

| Faces with shapes drawn cut, by distance | to 128 | to 256 | to 384 | to 512 | to 768 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Walls, 0.1.16 | 96% | 74% | 58% | 37% | 11% |
| Walls, 0.1.17 | 96% | 90% | 82% | 65% | 39% |
| Boxes, 0.1.16 | 79% | 72% | 34% | 6% | 0% |
| Boxes, 0.1.17 | 99% | 100% | 86% | 46% | 46% |

| | `e1m1` | `e1m5` | `start` | the three demos |
| --- | ---: | ---: | ---: | ---: |
| Color error of walls with shapes, of 255, 0.1.16 | 9.1 | 7.4 | 6.9 | |
| The same, 0.1.17 | 8.1 | 7.0 | 6.7 | |
| Wall triangles a frame, 0.1.16 | 944 | 817 | 738 | 689 |
| The same, 0.1.17 | 1362 | 994 | 836 | 702 |
| In the heaviest twentieth of frames, 0.1.16 | 1980 | 1667 | 1313 | 1387 |
| The same, 0.1.17 | 2930 | 2141 | 1752 | 1447 |

Most of the added triangles are the price of `xgl_shapeworth` and
`xgl_shapedensity`: with those and `xgl_shapereach` at 1 the walks draw 2 to
7% more wall triangles than 0.1.16 and the demos the same. A walk passes
slowly along walls; the demos, which are recorded play, pass most of them
at a run before they are built. Meshes are built 6 to 21% more often, and
with more walls to cut more of them are waiting their turn at any moment:
of the faces with shapes between 128 and 768 units off, 4 to 11% are still
plain for want of their first cut mesh, where 1 to 3% were, and others are
a step coarser than their distance asks until they are built again.
`xgl_detailbuild`, then 128, sets how fast that goes: at 256 the same faces
wait 1 to 4% of the time, for a third more building in each frame. None of
this has been timed on the machine.

With 0.1.18 and the default settings, in the same replays; `demo3` plays in
`e1m6`:

| | `e1m1` | `e1m5` | `start` | `demo1` | `demo2` | `demo3` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Wall triangles a frame, 0.1.17 | 1362 | 994 | 836 | 626 | 742 | 732 |
| The same, 0.1.18 | 1448 | 1023 | 880 | 630 | 744 | 1176 |
| In the heaviest twentieth of frames, 0.1.17 | 2930 | 2141 | 1752 | 1095 | 1387 | 1447 |
| The same, 0.1.18 | 3237 | 2214 | 1992 | 1094 | 1422 | 2036 |
| Color error of all walls, of 255, 0.1.17 | 9.10 | 7.73 | 6.39 | 5.45 | 5.23 | 7.22 |
| The same, 0.1.18 | 8.97 | 7.67 | 6.34 | 5.44 | 5.24 | 7.08 |

Three changes are in those figures. Leaving the grain out of the verdict
(`xgl_shapegrain`) is nearly all of `demo3`: its plated metal walls are cut
where they were smooth, and it adds 2% in `start` and under 1% elsewhere.
At the 4.5 microseconds and more that a triangle costs the Sun ZX, the 445
more a frame in `demo3` are two to four and a half milliseconds: perhaps
one to two frames a second there, if that demo runs at about the rate of
`demo1`. `xgl_shapegrain 0` takes them off again. Building meshes half as
fast again (`xgl_detailbuild` 192 where it was 128) is the 6% in `e1m1`:
walls are drawn cut sooner after they come into view. Of the faces with
shapes between 128 and 768 units off, 1 to 6% are still plain for want of
their first cut mesh, where 4 to 11% were, and the color error of walls
with shapes in `e1m1` falls from 8.1 to 7.9; the walks build a fifth to a
third more vertices in each frame. Twice the pieces to a repeat adds under
1% and shows only close to a wall; in `start` the walls with shapes gain a
quarter of a level by it. None of this has been timed on the machine.

### Frame order

Changing between illuminated and unlit drawing is expensive on the Sun ZX,
so a frame is drawn in order of native state rather than kind:

1. the walls and brush entities a dynamic light reaches, illuminated;
2. everything else, unlit: the other walls and brush entities, sky and
   opaque water, sprites, particles, models and the view weapon;
3. translucent water.

Depth testing makes the order of opaque geometry irrelevant to the image.
Most frames have no dynamic light and so no first group and no change of
illumination at all.

### View weapon

The weapon is drawn shrunk toward the eye to one eighth of its size. Every
vertex stays on its line of sight, so the image is unchanged, but the weapon
is nearer than any world geometry and needs no depth clear or extra
completion wait. The near clip plane is at 0.5 units instead of Quake's 4 so
that the shrunken weapon is clipped exactly where it used to be. As a side
effect, other models closer than four units to the eye are no longer cut
away; particles keep the four-unit limit.

How far the weapon's triangles are divided is `xgl_weapon_subdivide`: 0
keeps the original triangles, 1 divides each in four and 2 in sixteen, as `xgl_alias_subdivide`
does for other models. It is a setting of its own because the weapon is in
every frame and the cost is steady: the shareware weapons have 54 to 190
triangles, so one division adds 162 to 570 triangles to every frame and two
add 810 to 2,850. The weapon used to share the other models' setting and to
be given what was left of their allowance, so at the default allowance the
same weapon was divided in some frames and not in others, and the four
largest never were. The `medium` and `high` tiers divide it once and `ultra` twice; `low` and
`ultralow` leave it alone. Until 0.1.20 `medium` left it alone as well.

### Model colors

A model shows its skin only at the corners of its triangles; the device runs
the colors evenly between. The corner colors are found all together, as
those whose run across the triangles differs least from the skin, summed in
squares over every texel under the model (`xgl_aliasfit.c`).

The two simpler choices are both worse. The texel a corner lands on, which
`xgl_alias_fit 0` gives it, depends on the luck of one texel in a skin full
of grain: a corner on a dark speck darkens everything around it, and the
grenade launcher in hand comes out nearly black. The mean of the skin around
a corner is steady but flat, since the run between corners is a blur
already. The fit makes a corner lighter than the skin is there where the
skin is lighter between corners, so that the run between is nearer right.
Drawn as they sit in the view, undivided, the shareware weapons differ from
their skins read at every pixel by 16.6 of 255 on average with one texel a
corner, 12.4 with means and 11.7 with the fit; the nine monsters at 110
units by 18.0, 15.8 and 14.6. The means keep half to three fifths of the
skin's contrast there and the fit about seven tenths, as one texel does.

Corners at one place on the skin have one color, whichever triangles they
belong to. Each is kept as the nearest of the skin's own colors, a palette
index like any texel, so nothing after it changes and no frame is slower.

The fits are made when a map loads, for every skin of every model the map
names, at each depth of subdivision the settings then allow the model: a
weapon in hand (a model named `progs/v_...`) at `xgl_weapon_subdivide`, any
other at depth 0 and at each depth up to `xgl_alias_subdivide` that the
`xgl_entity_triangles` allowance could give it. The console says how many
were made and how long they took; with a second processor they are made
two at a time. A fit lasts as long as its skin stays
loaded, so a later map makes only those of models not met before. One not
foreseen when the map loaded, a player's colors or a depth allowed by a
setting changed since, is made when the model is first drawn so. There is
room for 256 fits in at most 1 MiB; the shareware episode's 61 models take
54 KiB at the default settings. A skin with holes has no fit.

### Animated models

Sampled skin colors are cached per model, skin, subdivision depth and player
colors as palette indices, so lighting, gamma and color changes take effect
at once. The subdivided mesh is kept for each model and depth and shared by
all its poses and skins; nothing is kept for a single pose. Each loaded
model carries an identity record, so a cache lookup compares a few numbers
instead of the model's command list. All of this is bounded: 1 MiB for
colors and 1 MiB for meshes, normal tables and work space. A model whose
caches cannot be built is drawn by direct recursion instead.

`xgl_alias_subdivide` and `xgl_entity_triangles` bound the extra triangles.
The allowance goes to the nearest models first. It is shared out among all
the models in view before any is drawn, so the drawing order and a worker
thread make no difference to it. Until 0.1.18 it went in the order of the
engine's list of visible models, which is no order of nearness: of two
models alike and side by side it was chance which was the finer. A model
that had some of the allowance when it was last shared out counts as half
as far again nearer than it is, and so keeps what it has until another is
clearly nearer; two models about as far off would otherwise change places
with every step the viewer took, and each change shows on both. In replays
of the three demos as many models were divided as before, 34% of those in
range, and a model's depth changed from one frame to the next 1.6% of the
time where it had been 1.8%; without that margin it would have been 2.4%.
The [view weapon](#view-weapon) is apart from both.

The flames of torches are apart from that order since 0.1.19. A room has
several, mostly in view, and nearest first they took more of the allowance
than they had: the large flames were divided 38% of the times they were in
range, where in list order it was 24%, and scrags, armor and backpacks went
without more often. From `medium` down a flame now keeps its original
triangles (`xgl_flame_subdivide 0`) and takes nothing from the allowance. At
`high` and `ultra` flames are divided as other models are, but only after
every other model in view has had its share, however near the flame;
among themselves they go by nearness, and keep what they have, as the
others do. A flame is never divided more than `xgl_alias_subdivide` allows
the others.

At the default settings, in the same replays, the other models are then
divided 37% of the times they are in range, where nearest first with the
flames among them it was 34%: as often as in list order, but the near ones.
Scrags are divided 63% of the time where they were 50%, and armor 57% for
48%. Against list order, gibs, nails, grenades and a scrag's spit are
divided more often, and a key or a zombie's head, which the list happened
to put early, less. A model's depth changes from one frame to the next 1.0%
of the time. The triangles drawn for models in a frame are within 1% of
what they were: the allowance goes to other models and is not saved. With
the model settings of `high`, the other models are divided 84% of the times
they are in range where they were 78%.

A model's drawing commands name most of its vertices several times: once
for each strip or fan that passes through, and again where the skin has a
seam. Subdivision names the middle of an edge once for each triangle on it.
The loader records which of the commands' vertices are one vertex of the
model, and the mesh counts every place once. Its points are the model's
vertices and the middles of the edges between them.

- Every frame each point is placed once from the live pose: a vertex by the
  model's transform, a middle half way between its two ends. For the models
  of the shareware episode the points are 35% of the vertices the commands
  name, and 45% of those named after one subdivision.
- Light is worked out for the same points. A vertex has the light of its
  normal in that pose, worked out once for each normal the pose uses. The
  model's normals are used as they are stored: they are those of its true
  shape, and are not adjusted for the scale its vertices are stored at,
  which bent them badly on the unevenly scaled view weapons. The middle of an
  edge has the mean of its two ends' light. Light therefore runs evenly
  along every edge of the model's own triangles, as it does on a model that
  is not subdivided: subdivision adds detail from the skin and does not
  round the shading.
- Some models have a face made twice over, once for each side: two
  triangles on the same three vertices, wound opposite ways and colored
  from different places on the skin. The nailgun has six such pairs, as
  view weapon and as item, and five monsters one each. Quake hides the side
  turned away; the device here hides nothing, and the two sides fought for
  the same depth. Such pairs are found when a model's mesh is made, and each
  frame only the side facing the viewer is drawn. A model that has any goes
  out as separate triangles, not strips.
- Under native illumination (`xgl_alias_shade 0`) the device needs a normal
  for every point instead. A middle then has the mean of its ends' normals
  brought back to unit length, which is a square root for each middle every
  frame. Where two opposite normals leave a middle no direction of its own,
  it takes the normal of the end that is the earlier vertex of the model.

A model's triangles are sent as triangle strips where they join up. On the
Sun ZX, smooth-shaded strips of eight triangles and more took a third less
time for each triangle than separate ones, and a strip needs one new vertex
for each triangle instead of three, so the CPU also writes fewer than half
as many.

- The loader also records which vertices of a model's command list are at
  the same place on the skin as well as in space. When a model's subdivided
  mesh is first built, its triangles are joined across those vertices, and
  across the middles of the edges between them, into strips of up to 126
  triangles. That is done once for each model and depth; scaled from a
  development host it should take the SM61 a few milliseconds, and some
  tens for the largest model.
- Every corner that a strip shares has the same position, light and skin
  color, so strips draw exactly the triangles that separate triangles
  would. A seam of the skin is one point in space with two colors, and no
  strip crosses it.
- `xgl_alias_strips` is the fewest triangles a run must have to be sent as a
  strip. Shorter runs go out as separate triangles in the ordinary batch.
  The default of 4 is cautious: how short a strip still pays on the Sun ZX
  has not been measured. 0 sends every triangle separately.
- Strips are points without normals. Models the device illuminates
  (`xgl_alias_shade 0`) are therefore still sent as separate triangles, as
  is a model whose skin has holes.

With the default settings the models of the shareware episode come to about
1.3 vertices a triangle near the viewer, where they are subdivided, and 1.6
far off, against 3 before.

### Multiprocessor rendering

`xgl_smp` controls a worker thread that takes work off the thread that
draws: it prepares the vertices of animated models in every frame, shares
the work of loading a map, and builds the detailed meshes of walls. The
default (`-1`) uses the worker when more than one CPU is online, which
means none on a single-processor machine. Use `0` to select the serial path
or `1` to request the worker explicitly; `auto`, `off` and `on` mean -1, 0
and 1, and `auto` is the one to use on a command line, where an option ends
at a minus sign and `+xgl_smp -1` sets nothing. The mode is taken up once
the startup commands have all run, when the first map loads or the screen
is first drawn, and reported in one `XGL SMP:` line: a value saved in
`config.cfg` that the command line overrides is neither acted on nor
reported.

Quake saves nine of the renderer's settings in `config.cfg`: `xgl_smp`,
`xgl_alias_subdivide`, `xgl_entity_triangles`, `xgl_sprite_cells`,
`xgl_hudpieces`, `xgl_playercolors`, `xgl_ambient`, `xgl_maxlights` and
`xgl_swapthread`. The
command line is applied after that file and overrides it, as does
`+xgl_quality` for the settings a tier sets. Any of the nine that is not
at its default and was not given on the command line is named once at
startup, in a line beginning `XGL: saved settings in use, not the
defaults:`.

#### Models, in every frame

While the main thread draws the world, the worker places each model's points
from its pose, works out their light and prepares gamma-adjusted colors. When the
main thread reaches the models it runs any jobs the worker has not started,
waits for the one in progress, and submits the results to XGL in drawing
order. The weapon in hand is prepared the same way, after the other models,
and drawn last (from XGLQuake 0.1.27; before that the main thread prepared
it). Measured on the SPARCstation 10 with two 60 MHz SM61s and the ZX,
`demo1` at 320x240: 23.1 FPS with 0.1.26 (one run); 24.0 FPS with 0.1.27
and 23.5 FPS with 0.1.29, which is the same code. Single runs therefore
differ by about half a frame a second, and the gain is somewhere between
0.4 and 0.9 FPS (0.7 to 1.6 ms a frame). A difference of less than 1 FPS
needs several runs of each to be believed. Models with cold caches use the serial path, and so does the weapon if
its cache is cold or the frame has no room left. If the worker fails to start, the renderer reports the failure and continues
serially.

Up to 32 models and 16,380 output vertices per frame are prepared this way,
using about 0.75 MiB of scratch space allocated on first use plus the
worker's stack. Models beyond these limits draw serially at the detail level
already chosen for them.

#### Loading a map

The wall textures of a loading map are
[examined for shapes](#texture-shapes), and the
[colors of its models fitted](#model-colors) to their skins, by both threads
at once. Each takes the next texture, or the next fit, that neither has
taken; the main thread keeps sound fed while it waits for the worker's
last. The worker has an examination of its own, the same code with its own
scratch space, so what comes of it is what one thread gives: the same
division for every texture and the same color for every corner, which the
host tests require.

On a development host with two processors free, the renderer's work as
`e1m1`, `e1m5`, `start` and `e1m6` load takes 24, 15, 21 and 10
milliseconds where one thread takes 43, 24, 37 and 17, and fitting the
colors of all 61 models of the shareware episode takes 12 where it took 24:
about four tenths less of the one and half of the other. Neither is timed
on the machine. There the examination alone took 3.0 seconds for one map
before it grew to what it is now, so the same share would be more than a
second where the textures of a map are all new to it.

#### Wall meshes

Where a second processor is online, the worker also builds the detailed
meshes: the ordinary finer mesh of a wall, the mesh cut along the shapes of
its texture, those of doors, platforms and item boxes, and the finer grid
of water. The coarse mesh that every face must have is still built by the
main thread, nearly always while the map loads.

- The main thread asks for a mesh when a face first wants one, or wants a
  finer or a coarser one, and goes on drawing the face with the mesh it
  has. It takes the new mesh over when the worker has finished it: at the
  start of the next frame, or in the same frame. Walls that wait for a mesh
  are drawn last of the walls, when the rest of the world has been ranked
  and queued, and whatever the worker has finished by then is taken over
  first. A wall that comes into view is then cut in the frame it is first
  wanted in, if the worker is quick enough, and in the next if not.
- No frame waits for the worker, so `xgl_detailbuild` does not apply: that
  limit keeps building from stalling a frame, and here the building is
  outside every frame. The worker builds as fast as it can.
- The worker may have 32 meshes waiting, in hand or finished and not yet
  taken over. Two of the places are kept for the faces of boxes, which are
  asked for after the walls. Faces outside the view, which are asked for
  last, may fill no more than 16, so that the worker is never long at what
  nobody sees yet when a wall comes into view.
- A frame's models come first. The worker begins a mesh only when no model
  is waiting to be prepared, so the models of a frame wait for one mesh at
  the most.
- There is one set of scratch space for building a mesh, and the worker
  holds it for one mesh at a time. The main thread wants it only for the
  coarse mesh of a face first seen in play, and waits for the worker's
  mesh in hand to be done.
- Whatever would change what a mesh is built from first stops the worker's
  building and throws away what it has in hand: another map, a setting that
  rebuilds the mesh cache, a texture loaded again, or the reduced images of
  textures given up for want of memory. The faces ask again.
- A worker forced on with `xgl_smp 1` where only one processor is online
  builds no meshes. It would only take turns with the main thread, and hold
  up frames for meshes that no frame is waiting for. It prepares models and
  shares the loading of a map as before, and `xgl_detailbuild` applies.

### The buffer switch thread

A frame ends with the buffer switch, and on the Sun ZX that call does not
return until the next vertical retrace: 6.6 ms on average, and time in which
the main thread did nothing. Since XGLQuake 0.1.26 a second thread makes that
one call (`xgl_swapthread`, 1 by default), and the main thread goes straight
on to the next frame. It has nothing to do with `xgl_smp` or the number of
processors: the switch sleeps while it waits, so one processor is enough.
The mode is reported in one `XGL buffer switch:` line.

- XGL is not asked to do two things at once. Until the main thread has
  taken the switch back it makes no XGL call and no X call. When it next
  needs one it waits for the switch thread to return and then for the
  device to complete the switch, as it always did after a switch of its
  own.
- What overlaps the wait is whatever the next frame does before its first
  drawing call: the game's own logic, the sound, and the world's visibility
  and selection. To make that as much as possible, the frame's clear and the
  scene's mapping, camera and lights are not sent to XGL when the frame and
  the scene begin, but with the first drawing call, in the same order as
  before. When the switch thread has already returned they are sent at once.
- A frame that has less computing to do than the wait is long gains only
  that much, and a frame still lasts a whole number of retrace periods. The
  gain is in the frames that the saving carries across a period boundary.
- X input is read just before the switch is handed over, and acted on at the
  start of the next frame as before: reading it is an X call. The pointer is
  put back at the center of the window at the same moment. Input that
  arrives during the wait is read at the end of that frame.
- The profile's `swap` time is the time the main thread spent waiting for
  the switch thread, which is what the switch still costs a frame.
- The waits the main thread makes within a frame, for the device to
  complete the scene before text is drawn over it and to complete the text
  before the switch, stay. XGLQuake 0.1.28 had a setting, `xgl_uiwait 0`,
  that left them out; on the ZX no gain could be measured, and 0.1.29
  removed it.
- `xgl_swapthread 0` makes the switch on the main thread, with the frame
  start sent at once: the sequence of XGL calls of 0.1.25 and before.

The xglbench case `probe/swap/thread` is the measurement this rests on; see
[measured on the Sun ZX](hardware.md#the-buffer-switch-from-a-second-thread).
In the game, with XGLQuake 0.1.26 and two SM61s, `demo1` at 320x240 went
from 20.7 to 23.1 FPS: 5.0 ms a frame
([testing](test.md#measured-xglquake-0126)).

Replayed off the machine with the default settings, on walks through three
maps and on the three demos. How many meshes the worker of a dual SM61
finishes while a frame is drawn is not known, so the replay takes a figure
for it: eight handed over in the frame that asked for them, and the rest by
the next frame. The last row is the same with none handed over in the
frame.

| | `e1m1` | `e1m5` | `start` | demos |
| --- | ---: | ---: | ---: | ---: |
| Faces with shapes 128 to 768 units off still plain for want of their first cut mesh, one thread | 6.1% | 2.0% | 2.6% | 1.5% |
| The same, with the worker | 1.0% | 0.9% | 0.5% | 0.8% |
| The same, with the worker and nothing handed over in the frame | 2.6% | 2.8% | 2.1% | 1.5% |
| Color error of walls with shapes, of 255, one thread | 7.88 | 6.96 | 6.42 | 6.16, 5.82 |
| The same, with the worker | 7.70 | 6.95 | 6.32 | 6.18, 5.91 |
| Wall triangles a frame, one thread | 1419 | 1012 | 868 | 867 |
| The same, with the worker | 1472 | 999 | 874 | 868 |
| Detailed meshes built a frame, by the main thread | 2.3 | 2.1 | 1.4 | 1.4 |
| The same, by the worker instead | 4.1 | 3.3 | 1.9 | 1.6 |

The color errors of the demos are those of `demo1` and `demo3`; `demo2`
shows no wall with shapes near enough to measure. Walls are cut sooner
after they come into view, which is what the first rows and the smaller
error in `e1m1` and `start` show. The worker also builds more: every mesh a
face asks for, finer or coarser, where one thread builds what
`xgl_detailbuild` leaves room for. A wall is therefore made coarser as soon
as the viewer has backed far enough away from it, where one thread often
left it finer than its distance asked for a while. That is the slightly
larger error in `demo3`, and the price of it is a wall drawn with the
triangles its distance pays for and no more.

What a mesh costs the SM61 was not measured when this was written; with
0.1.23 on two SM61s the worker took about 1.5 milliseconds a mesh (2.4 ms a
frame for 1.6 meshes a frame in `demo1`; see
[test.md](test.md#measured-with-two-processors-xglquake-0123)), a little
over the guess that follows. On the development host
one takes 9 to 16 microseconds; if the SM61 is the 55 to 80 times slower
that other work suggests, that is 0.5 to 1.3 milliseconds a mesh. By that
guess the main thread is spared 1.2 to 3 milliseconds a frame on the walks
through `e1m1` and 0.7 to 1.8 in the demos, of the 45.7 that a frame of
`demo1` takes; eight meshes are 4 to 10 milliseconds of the worker's time;
and the 53 more wall triangles a frame in `e1m1` cost the ZX a quarter to
half a millisecond. None of this has been timed on the machine.

Measure the benefit on the target with the
[Sun ZX timedemo comparison](test.md#compare-single-cpu-and-smp-rendering-on-the-sun-zx).

### Sky and water

Sky and water faces are cut on regular grids aligned to the world axes, so
that neighboring faces share every vertex along their common edges: 128 units
for sky and for distant water, 64 units for water within
`xgl_detaildistance`. Each distinct vertex is colored once per frame.

A grid of that size cannot show a liquid texture's own 64-texel pattern, and
a single texel taken at each vertex only flickers. Each water, slime, lava or
teleporter vertex instead moves between the texture's two tones, the averages
of its darker and its lighter half, on a long slow wave with a slight swell
in brightness. On the finer grid a shorter crossing wave is added; it fades
out with distance, so the change to the coarser grid cannot be seen. The
texture is sampled once, when first used. Water in range always uses its
finer grid and is not charged to `xgl_detailtris`.

For sky, each of the two layers is reduced to 16 by 16 cells, the cloud layer
with its coverage. A vertex takes the scrolling cloud layer laid over the
scrolling back layer, interpolated between cells, through GLQuake's sky
projection.

### Native UI

A run of characters is one text call when the font's measured advances keep
every glyph in its fixed cell; otherwise glyphs are placed individually.
Spaces stay inside a run when the font's space is measured to advance exactly
one cell. The digits of a status-bar number are drawn as one centered text
call rather than one per digit, so they sit closer together than the original
24-pixel spacing.

Text is not drawn when it is asked for. It waits until the UI is complete,
or until a rectangle is asked for that would cover part of it, and the
opaque rectangles asked for in the meantime go out in one polygon call
instead of one before every piece of text. The picture is the one the
requests would have drawn in order. Runs of one size and color are then
drawn together, which leaves the fewest attribute changes. A status bar is
one polygon call followed by its dozen text calls.

Each picture Quake draws is told apart by its name once, when first asked
for, and found by its handle after that. A box with an edge is two
rectangles, the edge color under the fill, not a fill and four strips.

### Status bar pictures

The pictures of the status bar, and the other small pictures the game keeps
with them (in Quake, those of `gfx.wad`), are drawn from their own pixels.
Each is divided once, when first drawn, into rectangles of one color: the
most telling upright or level cut first, then the next. Where a picture has
transparent pixels its outline is followed first, up to 64 rectangles, so a
digit has exactly its own shape; after that its colors are told apart until
`xgl_hudpieces` rectangles show. Each rectangle has the mean color of the
pixels it covers. Nothing depends on what a picture is called or shows, so
another game's status bar is drawn from its own art in the same way.

With the shareware pictures a digit takes 8 to 35 rectangles, and at the
default of 16 a face, a weapon or an ammunition box 16 each, as does either
bar: recognisable, not detailed. A full bar comes to some 400 to 500
rectangles, sent in the polygon calls the bar already made, where it had
about 40 and a dozen pieces of text. Their cost has not been timed on the
Sun ZX. In a small window the bar is drawn only when it changes; in a large
one it is drawn every frame, and a lower setting then saves time. 0 draws
the earlier stand-ins, which the menus and the larger pictures still use:
those are told apart by name.

### Status bar

Quake's status bar code already knows when the bar has changed and draws it
only then, once for each of the two buffers; that is how it worked on
page-flipped video modes. The renderer used to clear the whole window every
frame and so had to draw the bar every frame, the largest fixed cost in one.

A frame now asks its clear to stop above the bar and leaves the bar to
Quake. The clear is cut short the way the benchmark's viewport probe did it
on the Sun ZX: XGL's automatic mapping is turned off and a shorter device
viewport set for the clear alone, then XGL's own mapping of the whole window
is restored before anything is drawn. Such a clear is slower than clearing
everything, by about 2 ms at 320x240 and in proportion to the view beyond
that, so `xgl_keepbar` -1 does this only where the view above the bar is at
most 100,000 pixels; 1 does it at any size and 0 never.

The bar's rows have to hold nothing but the bar. A frame with the console
showing, a menu, a dialog, the loading plaque, an intermission, a chat line
or a center message clears and draws everything as before, and so do the two
frames after one, since each buffer still holds what that frame left. The
bar is also drawn again when the window is moved, mapped or exposed, and
every 128 frames whatever the game says. If the device's viewport is not the
window's rows counted from the top, or the window is scaled, the bar is not
kept at all; a line on the terminal says so.

### Display mapping

The 3D context uses the benchmark's automatic full-raster VDC mapping.
Quake's view rectangle is selected through the VDC window and view clipping,
so geometry is drawn with XGL's own device viewport. This preserves
`viewsize` and the space reserved for the status bar. The one explicit
`XGL_CTX_DC_VIEWPORT` is the shorter one a clear uses to leave the status
bar alone, described above. Native UI uses device coordinates.

While the opaque console slides over the view, the 3D clip boundary follows
its lower edge without changing the camera or scaling the exposed scene.
One device pixel overlaps beneath the panel to avoid seams. Fully covered
views submit no 3D geometry; simulation continues normally.

### Memory limits in detail

The [README](../README.md#memory-limits) has the summary and an approximate
total.

The existing Solaris main allocates a 16 MiB engine heap. World geometry
cache storage is capped at another 8 MiB, CPU material pixels and optional
filter levels at another 8 MiB, and alias color caches at 1 MiB. The alias
mesh cache, its fixed entry table, the normal tables and the reusable work
array together are capped at another 1 MiB. The XGL audio ring is 32 KiB,
building world meshes uses about 0.35 MiB of fixed scratch space, and a
multiprocessor worker adds about 0.9 MiB, besides the meshes it has built
and the main thread has not yet taken into the world cache, 32 at the most.
Cutting walls along
[texture shapes](#texture-shapes) uses another 0.25 MiB of
fixed scratch space and keeps about 3 KiB for each texture that has shapes;
examining a texture borrows memory while a map loads, 0.3 MiB for one of 64
texels square and about 4 MiB for the largest examined, 256 square; with a
worker two are examined at a time.
Native contexts, window buffers, program data and
library allocations are additional. These limits are not a measurement of
total process memory.
A full world cache releases detailed meshes that have not been drawn recently
and otherwise falls back to complete coarse faces; exceeding the CPU material
limit reports an error rather than silently dropping assets. While a map
loads, the textures of the map before are still held within that limit, so
that those both maps have need not be prepared twice; they are released
first if the limit is reached.
