# Pushbuffer Executor

> Part of the [Documentation Index](../INDEX.md)

A title that statically links the XDK's Direct3D never calls the toolkit's
D3D8 layer. It writes NV2A methods into a pushbuffer and kicks the GPU, and the
only way to see its frames is to execute that pushbuffer. `RECOMP_PB_SCAN`
surveys it; `RECOMP_PB_EXEC` executes it, on the NV2A poll thread, into guest
memory with a CPU rasteriser or into a render back end the game project
registers (`nv2a_backend.h`).

The rasteriser itself — vertex programs (`nv2a_vsh_interp.c`), register
combiners (`nv2a_combiner.c`), four texture stages, near-plane clipping and a
threaded fill (`nv2a_pb_exec.c`) — arrived in v0.13.0. This page covers what
sits around it, in the order the problems appeared while bringing up
*X-Men Legends*: reading the ring, answering the title while it runs,
fixed-function transform and lighting, anti-aliased surfaces, and the back-end
interface.

## Reading the Pushbuffer Like the DMA Engine

The executor used to walk the bytes between the previous and the current
`DMA_PUT` in a straight line, following `CALL`s since v0.13.0 but still treating
each PUT-to-PUT span on its own:

| Case | Straight-line behaviour |
|---|---|
| `JUMP` | ended the span; the target was read only if it was a `CALL`'s |
| PUT below the last PUT (the ring wrapped) | the ring's bounds were learned from the PUTs seen, so the first lap lost a segment and every later wrap scanned "a little short of the end" |
| the title writes `DMA_GET` | not noticed |

XDK D3D sends state blocks as CALLs into pre-built pushbuffers and the ring
wraps many times a second, so every lost segment is state the executor never
saw: wrong textures, world-space geometry pushed through D3D's
two-instruction pre-transformed program (`mov oPos, v0; mov oT0, v9`).

`nv2a_pb_scan.c` now keeps its own GET — a physical address, like the register
— and walks the way the DMA engine does: it follows `JUMP` (old and new style),
`CALL` and `RETURN` (one level of subroutine, as on NV2A), and stops when GET
reaches PUT. The ring's wrap is itself a JUMP back to the start, so following
it replaces learning the ring's bounds. A jump or call outside RAM means the
walk is out of step; it snaps GET to PUT and logs `[PB] bad target ...` with
the last commands it decoded. If the title moves GET itself (XDK D3D resets the
ring by writing `DMA_PUT` and `DMA_GET` together) the walker resyncs, and it
starts at the title's first GET, so device state sent before the first
kickoff — the depth function, for one — is not lost.

A title can also make a second device, with a ring of its own. D3D starts any
ring by leaving a `JUMP` to it at physical 0 and kicking `DMA_PUT` to its first
word. With `RECOMP_DEVICE_RESTART=1` the executor recognises that kick, for this
walk and for the segment scan, and starts over from 0. Without it the executor
goes on from the old `DMA_PUT` and can run the first device's commands again. If
those hold a flip that `RECOMP_PGRAPH_TRAP=1` delivers, D3D counts it against the
new device, and its next `Present` waits forever. The log says when a title makes
another device: `[PB] the title made another graphics device`.

`tests/nv2a_pb_walk` checks the walk with a stubbed executor: `CALL` and
`RETURN`, `JUMP`, non-increasing methods, a resync, a second ring, and a bad
target.
`tests/device_restart` starts second rings against the real poll thread, with the
switch on and off.

## Answering the Title While It Runs

XDK D3D asks the GPU questions while it submits, and the executor has to
answer them from inside the walk, because the thread that executes the ring is
the thread that would otherwise answer.

- **Kickoff.** Every kickoff sets `0x100410` bit 16 and spins until it clears.
  With the bits cleared only between passes of the poll loop, one pass can be a
  whole rendered frame, so a level load — thousands of kickoffs — looked
  frozen. The walker now clears them every 256 words
  (`xbox_Nv2aAckBusyBits`).
- **No work.** Between passes the thread polls without a pause: a register is
  plain memory, so a store to it wakes nobody. That takes a whole host core, in
  a menu or a loading screen as much as in a game. `RECOMP_GPU_REST=1` lets the
  thread sleep. After 0.2 ms without GPU work it makes the register pages it
  answers read-only; the next store to one of them faults, wakes the thread,
  waits until it polls again and then runs, so the title sees no other
  difference (`nv2a_gpu_rest.h`). A kickoff does not wait: the fault handler
  makes its two stores itself, and wakes the thread only if there is work in
  it. Titles kick off over and over while they wait for a flip, and those
  kickoffs carry none. An idle runtime went from 100 % of a core to 1 % on
  Linux. The first kickoff after a sleep took the title 15 to 50 µs instead of
  less than one, and one without work 2 to 6 µs. With every core of the host
  busy it is the other way round: a kickoff often waits milliseconds for the
  polling thread's turn, and the sleeping one is mostly up within 0.6 ms.
- **Fence mirrors.** A project that registers `xbox_Nv2aMirrorFence` has the
  poll thread copy the title's "submitted" fence into its "consumed" one. The
  walk now follows every CALL and JUMP, so a pass can be long, and a mirror
  ticked only between passes lags the title by a whole walk. D3D then takes its
  fence wait, which a mirrored fence cannot satisfy (Burnout 3 hung there at its
  first menu). `xbox_Nv2aAckBusyBits` ticks the mirrors as well, so they keep
  pace from inside the walk.
- **Semaphore.** `BACK_END_WRITE_SEMAPHORE_RELEASE` (`0x1D70`) writes its value
  where `nv2a_pb_set_semaphore_target()` was told, once everything before it
  has run. `SET_SEMAPHORE_OFFSET` is not added: in *X-Men Legends* it held
  `0xFF000000` at times. With `RECOMP_D3D_CAUGHT_UP_FILL=1`, once
  `GET == PUT` the runtime also fills the D3D GPU-read word to the write
  sequence, only when it stays unchanged across the confirmation reads, and
  carries that word's fence bits into the `0x400B10` latch. How a title's
  fence wait uses it is in
  [D3D8LTCG Device Context](d3d8ltcg-device-context.md#when-something-does-read-the-pushbuffer).
- **Method `0x0310` on subchannel 5.** D3D's `KickOff` ends every kick with it,
  carrying `((pushbuffer address * 8 | fence & 0x1F) << 2) | wrap & 3`. The
  GPU latches it in PGRAPH `0x400B10`, and D3D waits for the fence bits there.
  The executor latches the value. Without it `0x400B10` read 0 and the wait
  ended only when the semaphore was a multiple of 32.
- **`DMA_GET`.** It is the GPU's fetch pointer — nothing at or past it has been
  read — and D3D's fence wait relies on that: when its fence is far enough
  ahead of GET it patches a "wake me" software method into the pushbuffer at
  the fence and sleeps on an event. GET used to move only when a walk reached
  PUT, so it lagged the executor by up to a whole kick; D3D then patched
  commands the executor had already passed and slept for good. The walker now
  publishes its position before every command, and finishes on PUT. A GET that
  is not the value it last wrote means the title moved it (the ring reset), and
  the walk follows it rather than overwriting it.

## The 2D Engine's Copy

D3D's `CopyRects` is not a draw. It goes to the 2D engine: the two surfaces as
`NV_CONTEXT_SURFACES_2D` on subchannel 3 and the rectangle as `NV_IMAGE_BLIT`
on subchannel 2, where writing `SIZE` makes the copy. With `RECOMP_IMAGE_BLIT=1`
the executor makes it in guest memory, or a registered back end makes it
itself (`Nv2aBackend.blit`; the Direct3D 11 one does). Without the copy a title that draws a
glow from its finished scene paints an empty picture over the screen: the 3D
world is black and only the HUD, drawn after, is there. The switch is off by
default, because it changes what a title that uses the copy shows.

Only `SRCCOPY` is done. Another operation or colour format, and a rectangle
that is not guest memory, is counted as unhandled. A source that was drawn as
a depth buffer is copied as guest memory has it. With a back end that has no
`blit`, `present_sync` is called before each copy, on the executor's thread, and
what the back end drew elsewhere is copied as guest memory has it.
`tests/nv2a_image_blit` has the cases, and `tests/gpu_d3d11_image_blit` runs
them on the Direct3D 11 back end too.

## Switches Read Once

The NV2A poll thread paid for `getenv()` on every method — it scans the whole
environment, and a 3D frame is millions of methods. Debug switches are read
once, and the answer "not set" is cached as well as "set": a cache that only
remembered "set" ran `getenv` on every pass of the default path, where neither
`RECOMP_PB_SCAN` nor `RECOMP_PB_EXEC` is set. The method inventories (the
survey's and the unhandled-method ranking) are indexed by method instead of
searched: the survey's search was about 40% of the thread in a *X-Men Legends*
level.

## Log Lines Written by Their Own Thread

The title waits on the poll thread: D3D spins on `DMA_GET`, and GET moves as
the walk goes. Where stderr is a redirected file or a console window, one
write can cost milliseconds, and every line the executor printed held the
thread that long: the periodic `[GPU]` report (`RECOMP_PB_REPORT_MS`, about a
hundred lines) gave the title a 250-400 ms frame every report, and the
`[GPU] draw #N` line every 200 draws took about a tenth of the thread in a
race. So the executor's `fprintf`, `fputc` and `fflush` to stderr go to a
writer thread instead. A report is built whole between `report_begin()` and
`report_end()` and handed over in one piece; any other line is handed over as
it is printed. At most 1 MB waits to be written (text past that is counted
and dropped); if the thread cannot be made, lines are written in place as
before. An exit drains the writer for up to 2 s; a line handed over just
before a crash can be lost. Code elsewhere on the GPU path hands its
occasional lines over the same way, from any thread, through
`nv2a_pb_exec_log()`: the D3D11 back end's 5 s counts, printed at a flip.
`tests/nv2a_report_writer` checks it against a sink that takes 150 ms a
write.

## Fixed-Function Transform

Batches drawn with `SET_TRANSFORM_EXECUTION_MODE` (`0x1E94`) on "fixed" used to
count as "not screen-space" and be skipped unless their positions already
happened to be pixels:

```
rasterised 0 triangles; 8073 batches skipped as not screen-space
```

D3D uploads a composite matrix — world × view × projection × viewport — with
methods `0x0680`–`0x06BC`, and a viewport offset with `0x0A20`–`0x0A2C`, which
the executor keeps in the constant file at `c[59]`. With a composite matrix
uploaded and a fixed-function mode, `ffp_vertex()` transforms attribute 0,
divides by w and adds the offset, and hands the result on in the shape a vertex
program produces. So a fixed-function batch shares everything after the
transform with a program batch: near-plane clipping, the four texture stages,
the combiners and the depth buffer. The divide is done as D3D's programs end,
the interpreter's `RCC` of w and then a multiply-add with the offset, so a
program pass over a fixed-function pass's vertices gets the same depths
(a title may draw its lights so, with a depth test of `EQUAL`). The 16 floats apply as
`clip[i] = Σ M[4i+j] · pos[j]` (translation in `M[3]`, `M[7]`, `M[11]`),
**not** as a row vector times the matrix; the other order puts every vertex
near `(0, 0)`. `RECOMP_FFP_TRACE` prints the matrix and a few raw and
transformed vertices, which is how the order was found.

Texture coordinates are taken from the attribute streams, through the stage's
texture matrix where `SET_TEXTURE_MATRIX_ENABLE` says so (laid out as the
composite matrix). Before that, `SET_TEXGEN_S`, `T`, `R` and `Q` may replace one
by what OpenGL's modes make of the vertex:

- the eye-space normal, the view direction reflected about it, or a sphere map's
  coordinate (S, T and R; R has no sphere map). The normal goes through the
  inverse model-view matrix. The view direction runs from the eye to the vertex,
  or along z everywhere with `SET_TEXGEN_VIEW_MODEL` (`0x09CC`) at 1. A batch
  without normals keeps the stream's coordinates;
- the linear modes, a plane against the position in eye space (`0x2400`) or the
  vertex's own (`0x2401`). The planes are at `0x0840`, `0x40` a stage and `0x10` a
  coordinate, four floats each.

The linear modes, Q and the infinite viewer need `RECOMP_FFP_TEXGEN=1`. They are off by
default, because they change how a title that uses them looks.

Reflection is checked by eye on a game's windows, the others by
`tests/nv2a_ffp_backend` and `tests/nv2a_ffp_texgen` alone.

Fog, the rest of the lighting and skinning have switches of their own, below.

### Lighting

With `SET_LIGHTING_ENABLE` on, the diffuse colour is computed per vertex from
the normal and up to eight lights, and the vertex's own colour stream is
ignored unless `SET_COLOR_MATERIAL` routes it in. Using the colour stream
anyway is what drew every lit mesh — characters, streets — black. XDK D3D
pre-multiplies the material into the light colours and folds emission and
ambient into `SCENE_AMBIENT_COLOR`, so the hardware sum is

```
colour = scene_ambient + Σ atten_i · (ambient_i + diffuse_i · max(0, N·L_i))
```

in eye space, alpha from `SET_MATERIAL_ALPHA`. The registers are read from a
mirror of the last value written to every 3D-class method (`s_reg`), because
lights and material colours are the kind of state the executor does not model
one field at a time.

The points below need `RECOMP_FFP_LIGHTING=1`. Without it a vertex gets the sum above
alone, with its normal through the model-view matrix: no highlights, no spot
cone and no back colours. It is off by default, because it changes how a lit
title looks.

- **Normals** go through the inverse model-view matrix (`0x0580`; the
  model-view matrix itself for a title that never sent one) and are made unit
  vectors only with `SET_NORMALIZATION_ENABLE` (`0x03A4`). A title that scales a
  mesh and leaves that off gets the brighter or darker light it gets on the
  console.
- **Colour sources:** `SET_COLOR_MATERIAL` (`0x0298`) has two bits each for
  emission, ambient, diffuse and specular, and the same again from bit 8 for the
  back: 0 the light's colour as it is, 1 multiplied by the vertex's diffuse
  colour, 2 by its specular one. With emission and ambient both from the vertex
  the scene's ambient register is not used.
- **Highlights** need `SET_SPECULAR_ENABLE` (`0x03B8`), without which the
  specular colour is (0, 0, 0, 1). Each lit light adds its specular colour times
  `(x + L) / (M x + N)`, where x is N·H and L, M, N are `SET_SPECULAR_PARAMS`
  (`0x09E0`): a rational fit to the power the title asked for, held to 0..10000.
  H is the light's own half vector (`0x1028`) or, with bit 16 of
  `SET_LIGHT_CONTROL` (`0x0294`), taken to `SET_EYE_POSITION` (`0x0A50`). Bit 0
  keeps the sum in the specular colour; without it the sum joins the diffuse
  colour and the specular one is the vertex's own. Bit 17 keeps the vertex's
  specular alpha, which is otherwise 1.
- **Spot lights** scale all three terms by their cone: `s = D · L + w` with
  `SET_LIGHT_SPOT_DIRECTION` (`0x104C`, four floats) is outside at 0 and below,
  inside at 1 and above, and goes through the same curve with
  `SET_LIGHT_SPOT_FALLOFF` (`0x1040`) in between.
- **Two-sided lighting** (`SET_TWO_SIDE_LIGHT_EN`, `0x17C4`) lights each vertex a
  second time with the normal turned round, the back light colours (`0x0C00`,
  `0x40` a light), scene ambient (`0x17A0`), alpha (`0x17AC`), emission
  (`0x17B0`) and specular curve (`0x1E28`). Unlit, a two-sided back is black. A
  vertex program gives its own in `oB0` and `oB1`. `raster_xf_emit()` picks a pair
  for each triangle from its projected area and `SET_FRONT_FACE`, before any
  clipping, so a back end sees only the pair that shows.

`tests/nv2a_ffp_lighting` checks each term on the vertex and the two sides on
drawn pixels.

### Fog

`RECOMP_FFP_FOG=1` gives a fixed-function vertex the distance
`SET_FOG_GEN_MODE` (`0x02A0`) asks for:

| Value | Distance |
|---|---|
| 0 | the specular colour's alpha (attribute 4) |
| 1 | radial: the length of the eye-space position |
| 2, 3 | the eye-space position against `SET_FOG_PLANE` (`0x09D0`); 3 takes its absolute value |
| 6 | the fog coordinate, attribute 5's x |

An attribute with no array is read from its current value. The distance goes
where a vertex program's `oFog` goes, so `SET_FOG_MODE` and `SET_FOG_PARAMS` turn
it into the factor the combiners read in the same way.

Without the switch every fixed-function vertex is at distance 0, as before. That
is no fog with the parameters most titles set. It is a switch because it
changes how a title with such fog looks. `tests/nv2a_ffp_fog` checks the modes.

### Normals facing away

Some meshes store normals that face away from the camera, and that is
authentic: a write watch traced the road normal `(0, -1, 0.03)` to the title's
file reader (*X-Men Legends*), and it equals `(v1-v0)×(v2-v0)` of the first
triangle. The model-view matrix mirrors (determinant −1) and culling is off, so
with `max(0, N·L)` those surfaces got only the ambient term.

What makes such a mesh look right on hardware is not established:
the title writes `0x17C4` (two-sided lighting) as 0, so the front colours are
used. By default the executor lights the normal as stored.
`RECOMP_FFP_FLIP_NORMALS` flips an eye-space normal that points away from the
eye instead — two-sided lighting with the back material equal to the front, per
vertex and not per face. It is a compatibility option, not hardware behaviour:
a game project sets it for a mesh it has seen need it, so it cannot change how
another title is lit. Check against xemu or hardware if a surface ever looks
lit from the wrong side.

### Vertex Blending

`RECOMP_FFP_SKINNING=1` turns this on. It is off by default, because it changes how a title
that uses it looks; without it the executor draws as before.

`SET_SKIN_MODE` (`0x0328`) makes the unit blend up to four model-view matrices
for each vertex, with the weights in attribute 1:

| Mode | Matrices | Weights |
|---|---|---|
| 0 | | off |
| 1 | 2 | `x`, `1 - x` |
| 2 | 2 | `x`, `y` |
| 3 | 3 | `x`, `y`, `1 - x - y` |
| 4 | 3 | `x`, `y`, `z` |
| 5 | 4 | `x`, `y`, `z`, `1 - x - y - z` |
| 6 | 4 | `x`, `y`, `z`, `w` |

The matrices are the four from `0x0480`, and the four from `0x0580`, their
inverses, for the normals. The composite matrix then holds the projection alone,
and applies to the blended eye-space position. A character's limbs drawn this
way were read as object space through a projection before, and landed far off the
surface.

`ffp_skinned_vertex()` puts the weighted sums where the model-view matrix and
its inverse are read from and runs `ffp_vertex()` as for any other vertex, so
lighting and texture generation see the blended ones and need no skinning of
their own. The weights may come in any vertex format; with no attribute 1 array
its current value is every vertex's. An array that cannot be read, or mode 7,
leaves the first matrix the whole vertex: what the hardware does there is not
established. Weights need not sum to 1; the sum ends up in the position's w and
is divided out with it. `tests/nv2a_ffp_skinning` checks each mode by
hand-worked positions.

## Shadow Maps

A title draws a light's shadow map into a depth buffer with no colour surface,
then samples that buffer as a depth texture (`D24S8`, `D16`, swizzled or
linear) in a projective stage, comparing the coordinate's r/q with the depth
there as `SET_SHADOW_COMPARE_FUNC` says. The CPU rasteriser keeps its depth
buffers on the host, so a depth texture at a depth buffer's address is read
from that buffer; any other is read from guest memory. A stage with a linear
magnification filter weights the four texels' results as a bilinear tap. The
result is 0 or 1 for each texel, in all four channels. Before this the stage
had no format to read and sampled white, so every light lit everything.
A title may also copy its map, reading the depth buffer as a linear 32-bit
colour texture (`LIN_A8R8G8B8`, `LIN_X8R8G8B8`) and sampling the copy as a
depth texture later. Read so, a host `D24S8` buffer gives the hardware's word,
depth in the top 24 bits and the stencil below. Float depths (`F24S8`, `F16`)
are not read, and the host buffer holds z, so a map drawn into a w-buffer
(`SET_CONTROL0`'s `Z_PERSPECTIVE_ENABLE`) holds other numbers than the hardware's. `tests/nv2a_shadow_map` checks it.

## Stencil on the CPU

`RECOMP_STENCIL=1` turns this on. It is off by default, because it changes how a title
that uses it looks; without it the executor draws as before.

The CPU rasteriser keeps a byte of stencil beside each `Z24S8` depth buffer and
runs the test before the depth test, with the operation for a failed stencil,
a failed depth or a pass (`SET_STENCIL_OP_FAIL`, `_ZFAIL`, `_ZPASS`) applied
through `SET_STENCIL_MASK`. The alpha test and a clip-plane stage come first: a
pixel they cut leaves the stencil alone. While the test is on, a pixel on an edge
two triangles share is drawn by one of them only (the top-left rule), so that a
count stays right. `CLEAR_SURFACE` clears the stencil inside the clear's
rectangle, and the depth of the whole buffer. A `Z16` surface has no stencil.
`tests/nv2a_stencil` checks all of it.

## Points

A point is drawn as a square of `SET_POINT_SIZE` eighths of a pixel around its
position. The rules are the console's, read off the pictures published with
`nxdk_pgraph_tests`:

- **Size.** With `SET_POINT_PARAMS_ENABLE` a vertex program's `oPts.x` is the
  size. The fixed function has `range * (1 / sqrt(A + B*d + C*d*d) + bias) + min`,
  no smaller than `min` and no larger than `min + range`, where `d` is the
  distance from the eye, not the depth. No point is larger than 63.875 pixels.
- **Pixels.** Every pixel with its middle in the square or on its edge. The far
  edge does not count for the sizes 1, 2, 4, 8, 16 and 32. So a size of 5 on the
  middle of a pixel covers 5 pixels, 6 covers 7 and 8 covers 8.
- **Sprites.** With `SET_POINT_SMOOTH_ENABLE` the fourth stage's coordinate runs
  from 0 to 1 across and down the square. It does so for a linear texture too,
  which is addressed in texels and so shows its first one. The other stages keep
  the vertex's coordinate.

Points are not culled, use their own polygon offset switch, and reach a render
back end as two triangles with whole-pixel corners, also one that runs vertex
programs itself. Lines, and triangles drawn as
points by `SET_FRONT_POLYGON_MODE`, are not done. `tests/nv2a_points` has the
measured sizes.

`RECOMP_POINTS=0` leaves points out.

## Bump Environment Maps

Stage programs `BUMPENVMAP` (6) and `BUMPENVMAP_LUMINANCE` (7) read an
earlier stage's texel as a signed (du, dv) from its blue and green bytes:
`V8U8` and `X8L8V8U8` are the bytes of `G8B8` and `X8R8G8B8`, read as two's
complement over 127. The stage's matrix (`SET_TEXTURE_SET_BUMP_ENV_MAT`,
0x1B28, m00 m01 m10 m11) moves its coordinates by
(m00 du + m10 dv, m01 du + m11 dv), in the units the stage is addressed in,
and the moved coordinate is sampled. Mode 7 then scales the colour by
`_SCALE` (0x1B38) times the input's red byte plus `_OFFSET` (0x1B3C), not
clamped. Stage 1 reads stage 0; `SET_SHADER_OTHER_STAGE_INPUT` names the input
of stages 2 and 3. The moved coordinate is sampled without the anisotropic
gradient. Titles draw water, heat haze and screen blurs this way.

The CPU rasteriser draws them with `RECOMP_BUMP_ENV=1`; without it both modes
read zero, which is black. The D3D11 back end always draws them. The rules and
the rasteriser's part are moff3tt's (upstream #403).
`tests/nv2a_bump_env` checks it.

### Who had these first

Visibility tests, polygon offset, border colour and mip limits were written for
this back end without code from elsewhere, but others had them in their own
renderers before (upstream pull request, date of the commit):

- visibility tests with D3D11 occlusion queries: Nico-D (#287, e4c81d6c,
  1 October 2026), then apexJCL (#184, af5f4a84, 10 October). Answering them at
  the end of a walk and before a semaphore release is apexJCL's idea (79ad12bc,
  15 October);
- border colour in a D3D11 sampler: Nico-D (#287, 0894af89, 29 September 2026),
  then vladislavdonchev (#196, 79fa062c, 7 October), apexJCL (#184, 7fa26fec,
  16 October) and ThePhilosophicalOne (#346, ffcacaad, 14 November);
- polygon offset, and the mip level's bias, limits and anisotropy:
  vladislavdonchev (#196, 79fa062c, 7 October 2026). apexJCL had polygon offset
  on Metal and D3D11 (#184, 4e4e0b37, 6 November), and rtaranu put it on the CPU
  rasteriser (#375, 27 November).

The same goes for the opt-in parts, on the CPU rasteriser and in this back end:

- lines: vladislavdonchev (#196, 79fa062c, 7 October 2026), then apexJCL (#184,
  af5f4a84, 10 October), both on the GPU;
- volume textures: Nico-D (#287, efdf84e1, 1 October 2026), Ondrej Vanka (in
  #196, 832c5de2, 4 October), vladislavdonchev (#196, 874f36b4, 7 October) and
  apexJCL (#184, af5f4a84, 10 October);
- w-buffers: apexJCL on Metal and D3D11 (#184, 4e4e0b37, 6 November 2026). That w
  is interpolated in perspective is also what coldhex measured for xemu (xemu
  pull request 1937);
- flat shading: vladislavdonchev (#196, 79fa062c, 7 October 2026), the last vertex's
  colour;
- colour keys handed to a back end: vladislavdonchev (#196, 79fa062c);
- window clip: vladislavdonchev in D3D11 (#196, 79fa062c, 7 October 2026), then
  LeandroSSB (#222, f764d387, 16 October). Here the far side of a
  rectangle belongs to it, as console pictures show.

What a console does was read off the pictures and numbers abaire publishes with
[nxdk_pgraph_tests](https://github.com/abaire/nxdk_pgraph_tests).

## Anti-Aliased Surfaces

With multisampling on, the surface is 2× (or 2×2) the logical size, and
`SET_SURFACE_FORMAT` bits 12–15 say which. The executor used the logical
640-pixel width with the real 5120-byte pitch, got 8 bytes per pixel, and wrote
`0 pixels`. The clip rectangle is now scaled by that factor, and so are the
positions that come out of a vertex program or the composite matrix (the
viewport the title programs is in logical pixels). The near-plane clipper takes
its viewport scale and offset from the same place, so clipped triangles land
where unclipped ones do. The framebuffer window takes every other pixel of a
2×-wide surface instead of showing it black, and the host-side depth buffer is
wide enough for 1280×960.

## Index Width

The index list was `uint16_t` and held 4096 entries, but `DRAW_ARRAYS` starts
are 24-bit, so vertices past 65535 wrapped to the start of the buffer and big
batches were cut short. Indices are 32-bit now, batches may hold 65536, and
`ARRAY_ELEMENT32` (`0x1808`) is handled. An index comes from the pushbuffer, so
`fetch_attr` checks every vertex read against guest memory (ordinary RAM and the
contiguous window); a read outside it returns no vertex and the batch is dropped.
`SET_VERTEX_DATA_ARRAY_FORMAT` size 7
(`3W`) reads as three components.

## Shared Vertices

An indexed mesh names most vertices more than once: a grid vertex sits in six
triangles, a strip repeats each one two or three times. Within one batch every
use of an index gives the same result (the batch is transformed at `END`, with
one program, one set of constants and matrices, and the same vertex memory), so
`transform_vertex()` runs the program or the fixed-function transform once per
index and copies that output for the later uses: the same bytes, without the
work. The exception is a program that writes `c[]`
(`_PROGRAM_CXT_WRITE_EN`, `0x1E98`), where each vertex sees what the ones
before it wrote; such a batch runs every index, as before. The periodic report
shows the split:

```
[GPU] vertices: 81 transformed, 303 copied from an earlier use in the same batch
```

`tests/nv2a_vertex_reuse` draws indexed grids against expanded copies of the
same triangles and requires identical pixels.

## Dot-Product Stages

A texture stage in a dot-product mode multiplies its coordinate (s, t, r) by the
colour an earlier stage read, a normal map as a rule, and two or three such
stages in a row multiply a normal by a matrix. The last one reads its texture
there: `DOT_ST` at the point, `DOT_STR_CUBE` in the direction,
`DOT_RFLCT_SPEC` and `DOT_RFLCT_SPEC_CONST` in the direction the eye is
reflected about the normal, with `DOT_RFLCT_DIFF` in the stage before them for
the normal itself. `DPNDNT_AR` and `DPNDNT_GB` take two channels of the colour
as coordinates. `SET_SHADER_OTHER_STAGE_INPUT` names the earlier stage and
`SET_DOT_RGBMAPPING` how its bytes stand for 0 to 1 or -1 to 1, or that they are
two 16-bit numbers (`HILO`). The formulas are those of OpenGL's
`NV_texture_shader`, which describes the same unit. The cube map modes and the
six mappings agree with the console pictures published for `nxdk_pgraph_tests`,
also in that a direction of zero reads the first texel of the +X face; `DOT_ST`
and the two `DPNDNT` modes are not checked against a console. A stage whose row
is not complete reads zero.

`DOT_STR_3D` reads a volume with `RECOMP_VOLUME_TEXTURES=1` and a 2D texture
without. `DOT_ZW` gives the pixel its depth with `RECOMP_DEPTH_REPLACE=1`: the
dot product of the stage before it over its own, in steps of the depth buffer and
rounded down, which is what a console prints in `nxdk_pgraph_tests`' "DotZW
gradient"; without the switch it reads zero. Not done: `BRDF` reads zero, because
what a console computes there is not known.
`RECOMP_DOT_STAGES=0` leaves these stages out of the CPU rasteriser.
`tests/nv2a_dot_stages` checks each mode. The D3D11 back end does the same in
its pixel shader, and `tests/gpu_d3d11_dot_stages` compares its pictures with the
CPU rasteriser's.

## Interpolation

The CPU rasteriser interpolates texture coordinates, colours (diffuse and
specular) and the fog factor in perspective, weighted by 1/w, as a GPU does.
Colours and fog used to be linear on the screen. That is close for small
triangles, but a triangle with clipped near corners far off the surface took
its colour from the far corner alone: light beams coloured at the window and
black at their far end came out black. `tests/nv2a_persp_color` checks it.

## Render Back Ends

`nv2a_backend.h` is the interface. A game project registers `clear`, `draw` and
`flip`, and receives:

- the colour surface, its anti-aliasing factor and its `SET_SURFACE_FORMAT`
  word (swizzled or not, Z16 or Z24S8), the clip rectangle (origin and size)
  and the rectangle a clear fills, as the CPU rasteriser fills it. A pass that draws a
  shadow map has no colour surface: `color_va` is 0 and `pitch` is the depth
  surface's. `tests/nv2a_backend_depth_only` checks it;
- triangle lists in surface pixels, **already clipped at the near plane** by the
  executor, with per-vertex colour, `1/w`, and texel-space UVs — whichever path
  produced them (program, fixed-function or pre-transformed);
- the texture the batch samples (`nv2a_backend_decode_texture` decodes every
  format the executor can sample), with its mip level count and filter word
  (`nv2a_backend_texture_level` gives each level as a texture of its own);
- blend, alpha, depth, colour-mask, cull and stencil state in the NV2A's own
  enum values, and polygon offset in depth steps.

All calls come from the NV2A poll thread, one at a time, so a back end can
create its window and device lazily and pump messages from `flip`.

Things a back end should get right. These come from a Direct3D 11 back end
written against this interface for one title; that back end is not in this
tree, so treat them as advice from one implementation, not as tested behaviour
of the code here:

- **Window z is compared as it is.** `SET_CLIP_MIN`/`MAX` only clip. A title
  narrows the range for a low-detail layer so it is cut off near the eye; a back
  end that rescales each draw's z over its own range makes that layer about 237
  times deeper (the figure from that back end's title) and puts it in front of
  everything near.
- **Stencil.** A title can mark pixels with a stencil-writing mesh and then draw
  a full-screen quad that only the marked pixels pass. A back end that ignores
  `stencil_*` draws that quad over the whole surface.
- **Scissor to the clip.** The CPU rasteriser draws nothing outside
  `clip_x`, `clip_y`, `width`, `height`. A title can narrow the clip to a
  window of a bigger surface and draw text that runs past it, counting on the
  clip to cut it off.
- **Cull from projected positions.** D3D11 decides facing after clipping, so a
  triangle that reaches behind the eye keeps its true winding; the NV2A decides
  from the projected, mirrored one. Decide culling per triangle from the
  projected screen positions and draw with the rasteriser's culling off.

By default a back end sees stage 0 and the diffuse colour. `Nv2aBackend.flags`
asks for more, and the executor builds the extra data only for a back end that
sets the bit, so every other path is unchanged:

| Flag | The back end gets |
|---|---|
| `NV2A_BACKEND_WANT_PIPELINE` | `Nv2aBatch.ex` (per vertex: both colours, the fog factor, the four stages' coordinates, texel-addressed ones already divided by the texture size), `stages[4]` (each stage's texture, `NULL` when its shader stage takes none) and `comb` (the combiner registers plus the fog colour and `SHADER_OTHER_STAGE_INPUT`): what it needs to run the NV2A's pixel pipeline itself. |
| `NV2A_BACKEND_CLIPS_HOMOGENEOUS` | triangles that reach behind the eye whole, with the signed `1/w` in `rhw` (negative behind the eye), instead of cut at the near plane. A vertex with w = 0 still drops its triangle. |
| `NV2A_BACKEND_GPU_VERTEX_PROGRAMS` | vertex-program batches untransformed, through `draw_vp` (`Nv2aVpBatch`): the distinct vertices' program inputs (only the inputs the program reads; an input with no array at its current value), an indexed triangle list in the order the CPU route draws (so `RECOMP_STRIP_ALT_WINDING` applies to both), the microcode up to its FINAL instruction, the 192 constants, the fog registers, the stage textures and the combiners. A batch with no program loaded or with indices past 64 K takes the CPU route. |
| `NV2A_BACKEND_CUBE_MAPS` | cube-map stages (`Nv2aTexture.cube`, `face_stride`: the six faces, each with its levels, that many bytes apart) instead of the stage left off. Coordinates of a cube stage are the direction, not normalised. |

P8 textures carry their palette (`Nv2aTexture.palette`, `palette_len`), and
`nv2a_backend_decode_texture` reads it. `d3d8_mip_level` (`d3d8_swizzle.h`)
gives a swizzled or DXT texture's mip level offsets for a back end that uploads
the levels. `Nv2aTexture.pitch` is set for a texel-addressed (linear) texture
only: `SET_TEXTURE_CONTROL1` keeps the last linear texture's pitch, and a
swizzled or DXT texture bound after it arrives with pitch 0 and its mip
levels, as the CPU sampler reads it. `tests/nv2a_backend_pipeline` checks each
of these. Extend
`Nv2aBatch` when more is needed rather than adding callbacks.

### Visibility Tests

A title can ask how many pixels of what it draws could be seen
(`SET_ZPASS_PIXEL_COUNT_ENABLE`, `CLEAR_REPORT_VALUE`, `GET_REPORT`; D3D's
`BeginVisibilityTest`), and leave out what is hidden or dim a lens flare by it.
The CPU rasteriser counts as it draws. When a back end draws, the executor has
nothing to count, and every answer used to be 0: nothing can be seen.

A back end that can count calls `nv2a_backend_set_zpass_result` after it
registers. Each draw then carries the number of the count it adds to
(`Nv2aRenderState.zpass_id`), and the executor asks for a count later: at the
end of a stretch of pushbuffer, before a semaphore release, or at a flip,
whichever comes first. On the console the GPU writes a report before anything
later in the stream, so these are the points where the title could miss one. All
tests of a stretch then cost one wait for the GPU, and no draw costs one.
`tests/nv2a_backend_state` checks it with a back end that draws nothing.

### The Direct3D 11 back end (`RECOMP_GPU_BACKEND=d3d11`)

`src/video/gpu_d3d11.c` is a back end in this tree, Windows only and off unless
`RECOMP_GPU_BACKEND=d3d11` is set. It registers when the title first sets a
display mode or clears (`xbox_FramebufferWindowStart`), asks for all three
flags above and draws on the host GPU (WARP, the software device, when there
is no hardware one). If no device can be made, or the device is lost later,
the CPU rasteriser draws as before.

- **Shaders** come from `gpu_hlsl.c`: one shader interprets the register
  combiners (`nv2a_combiner.c`'s rules, with the executor's stage fetch), and
  each vertex program becomes its own vertex shader, cached by its microcode.
  `tests/gpu_hlsl` runs the program decode and arithmetic against
  `nv2a_vsh_run` on random programs and, when `glslangValidator` is found,
  compiles every entry point.
- **Surfaces** stay on the GPU, one render target per address and shape, so
  a title reusing one block of memory for targets of several sizes keeps
  them all. The one the window will show (the executor's drawn surface) is
  read back into guest memory before the window copies it, so the window,
  frame dumps and the overlay path see the same bytes as with the CPU
  rasteriser. A texture inside a target, in its layout, samples the target
  (a part of a linear one through a coordinate scale and offset); one that
  reads it in another layout reads it back first. A surface the title's CPU
  wrote is uploaded again before it is drawn on.
- **Copies by the 2D engine** (`be_blit`, only with `RECOMP_IMAGE_BLIT=1`) go
  from target to target on the GPU when the source is one. Any other copy is
  made in guest memory, after the targets over both rectangles are read back.
- **Textures:** DXT goes up compressed (BC1-3), 32-bit formats are copied,
  the rest decoded by `nv2a_backend_decode_texture`, with every mip level the
  title stored. Cube faces the title drew as targets are copied in on the GPU.
- **Volume textures** (only with `RECOMP_VOLUME_TEXTURES=1`): uploaded with
  every mip level, each decoded by `nv2a_backend_decode_texture`, and sampled by
  s, t and r over q with the third axis's own wrap mode. A render target read as
  a volume is read back first. The CPU route reads level 0 only.
  `tests/gpu_d3d11_volume` checks both routes against what each pixel has to
  show.
- **Shadow maps:** a pass with no colour surface (`Nv2aSurface.color_va` 0)
  draws into a depth surface as wide as its own pitch says. A stage with a
  depth texture at that address compares with the surface by the rules under
  [Shadow Maps](#shadow-maps), and a linear 32-bit colour texture of the same
  pitch reads its words, for a title that copies its map. When a colour target
  was drawn over the address since, or no pass drew there, the depths come from
  the target or from guest memory. `tests/gpu_d3d11_shadow_map` draws 63
  pictures with the CPU rasteriser and with this back end on D3D's software
  device, and they have to match.
- **One depth buffer, surfaces of different heights:** D3D wants the two
  equally high, so there is a depth surface for each height, and the depths last
  written go along when the title changes from one to another. The stencil goes
  along to a higher surface only. `tests/gpu_d3d11_depth_resize` checks it.
- **[W-buffers](#w-buffers)** (only with `RECOMP_WBUFFER=1`): D3D interpolates a
  depth linearly over the screen and w is not linear there, so the pixel shader
  `ps_comb_w` writes it, and a geometry shader works out the one slope the whole
  triangle has. The graphics card cannot skip hidden pixels early in such a
  batch. A triangle that reaches behind the eye can get another slope than on the
  CPU route, which cuts it in two first, and `SET_ZMIN_MAX_CONTROL`'s clamping is
  not done: w outside the limits is cut. `tests/gpu_d3d11_w_buffer` checks both
  routes against what each pixel has to show.
- **Matches the CPU route:** drawing cut at the clip rectangle, clears over
  the same rectangle, window z compared as it is, depth written whenever the
  depth mask is on, no culling unless `RECOMP_STRIP_ALT_WINDING` is on, alpha
  test on 8-bit values, a stage with no texture reads (1,1,1,1).
- **Per-draw uploads:** vertex and index data are appended to two ring
  buffers, each draw after the last (`WRITE_NO_OVERWRITE`), and a ring is
  discarded only when it is full (`gpu_ring.h`, `tests/gpu_ring`). A
  constant buffer is written only when its bytes change. Mapping one buffer
  with `WRITE_DISCARD` for every draw made the driver hand out a fresh copy
  each time, about an eighth of the executor thread in a race.
- **Visibility tests** are occlusion queries, one per count
  (see [Visibility Tests](#visibility-tests)). A pixel that the alpha test or a
  clip plane drops is not counted, and neither is a clear.
- **Polygon offset:** the slope part is the rasteriser state's, the bias the
  vertex shader's, so a bias of half a depth step is not rounded away.
- **Filtering** follows the title: the mip level's bias and limits, the
  anisotropy, and the border colour (or a clamp when the title gave none). The
  CPU rasteriser reads level 0 only.
- **Bump environment maps** are drawn as [above](#bump-environment-maps),
  without a switch of their own. `tests/gpu_d3d11_state` compares them, the
  borders, polygon offset and visibility tests with the CPU rasteriser on D3D's
  software device.
- **The [opt-in parts](#opt-in-parts-of-the-pixel-stage)** of the pixel stage, each
  only with its switch: the pixel shader drops pixels for the window clip, alpha
  kill and colour keys, and `ps_comb_z` writes a replaced depth. D3D has logic ops
  for integer targets alone, so the shader works them out from a copy of the
  target made on the graphics card before the batch: where triangles of one batch
  lie over each other, the later one does not see the earlier. Each such batch
  costs a copy. All this is in versions of the pixel shader that are compiled
  when a title first needs one, which takes some seconds: without the switches
  the shader is the one without these parts. `tests/gpu_d3d11_pixel_opt_in`
  compares them with the CPU rasteriser.
- **Not done yet:** `BRDF` stages, as on the CPU route. A vertex program that
  writes constants sees only its own vertex's writes.
- **Its 5 s lines** say what it drew, why targets were read back or uploaded,
  which textures were re-made most, and the milliseconds spent decoding,
  reading back, uploading and hashing: where to look when a title runs
  slower on the GPU than on the CPU. The first line also counts constant
  buffers written and left alone, and how often the rings went round.

## Lines

With `RECOMP_LINES=1` the software rasteriser draws `LINES`, `LINE_LOOP` and
`LINE_STRIP`, and outlines triangles, quads and polygons whose
`SET_FRONT_POLYGON_MODE` or `SET_BACK_POLYGON_MODE` is "line". Without the
switch lines draw nothing and outlines are filled. The rules are a console's,
read off the pictures published with `nxdk_pgraph_tests` ("Line width"):

- **Shape.** A rectangle around the segment, square at both ends, with the ends
  cut to sixteenths of a pixel. A pixel is drawn when its middle is inside.
- **Width.** `SET_LINE_WIDTH` eighths of a pixel, but the hardware takes
  `max(|dx|, |dy|) + min(|dx|, |dy|) / 2` for the length of the segment, so a
  slanted line is a little wider. Width 0 draws nothing. A value over nine bits
  changes nothing.
- **On a side.** A middle exactly on a side counts on the right, or on top of a
  level line.
- **Outlines.** A quad and a polygon have no inner lines. The triangles of a
  strip or fan each have all three.

Colours and coordinates run along a line and do not change across it. Lines have
their own polygon offset switch and are never culled; an outlined polygon is.
A back end gets a line as two triangles, culling off. Smooth lines and edge flags
are not done. `tests/nv2a_lines` checks it against the console's pictures.

## Opt-In Parts of the Pixel Stage

Each has a switch of its own, off by default, and its rules from console pictures
of `nxdk_pgraph_tests`. A back end finds them in `Nv2aRenderState` and
`Nv2aTexture`, 0 with the switch off.

- **Flat shading**, `RECOMP_FLAT_SHADING=1`. One vertex's colours for a whole
  primitive: `SET_FLAT_SHADE_OP` 0 the last, 1 the first, which in a fan is the one
  after the hub. Quads always take the last, polygons the first. A back end
  gets triangles with three equal colours and need not know. Lines stay smooth.
- **Window clip**, `RECOMP_WINDOW_CLIP=1`. Eight rectangles to draw in, or only
  outside of. The far pixel belongs to a rectangle. Clears ignore them.
- **Logic ops**, `RECOMP_LOGIC_OP=1`. They take the place of blending.
- **Alpha kill and colour keys**, `RECOMP_TEXEL_KILL=1`. A dropped pixel leaves no
  depth either. The key is held against the nearest texel, also when filtering.
- **Depth replacement**, `RECOMP_DEPTH_REPLACE=1`, see
  [Dot-Product Stages](#dot-product-stages).
- **Depth clears of a part**, `RECOMP_DEPTH_CLEAR_RECT=1`. Without it every depth
  clear fills the whole buffer.

Not done: polygon stipple, smooth lines and polygons, edge flags, mip levels.

## Switches

| Variable | Does |
|---|---|
| `RECOMP_PB_SCAN` | read-only survey of the pushbuffer; ranks what is not implemented |
| `RECOMP_PB_EXEC` | execute it |
| `RECOMP_PB_WALK=dma` | walk the pushbuffer like the DMA engine (JUMPs, wraps, GET per command, the `0x0310` latch) instead of scanning each submitted segment; see [The DMA Walk Is Opt-In](#the-dma-walk-is-opt-in) |
| `RECOMP_DEVICE_RESTART=1` | start the pushbuffer over when the title makes another graphics device, instead of going on from the last one's commands |
| `RECOMP_PB_EXEC_VERBOSE` | per-batch trace |
| `RECOMP_FFP_TRACE` | composite matrix and sample vertices of the first fixed-function batches |
| `RECOMP_RASTER_SPANS` | the CPU rasteriser gathers a triangle's visible pixels, up to 64 of them, and takes them through each step together (interpolation, textures, combiners, tests, blending), instead of one pixel at a time through all of it. The combiner words are turned into a short list of operations once per change. The same picture to the last bit, several times faster. A batch it does not know is drawn the usual way: stencil test, bump-mapping stages, no combiners, a texture that is the surface being drawn to. Off by default |
| `RECOMP_TEX_BILINEAR` | the CPU rasteriser blends the four nearest texels of every textured pixel instead of taking the nearest one, whatever `SET_TEXTURE_FILTER` asked for. All three sampling paths: pixel-position batches, the perspective path and the register-combiner stages. Off by default: nearest texel. No mip levels, so a minified texture is not blurred by level. A GPU back end has its own filtering and is not affected |
| `RECOMP_TEX_ANISO` | `8` or `16`: anisotropic filtering on the CPU rasteriser, implies `RECOMP_TEX_BILINEAR`. Up to that many bilinear taps along the longer of a pixel's two texel gradients, so a floor or wall seen at a slant averages along its stretched axis instead of aliasing. Any other value leaves it off. Gradients are exact per triangle for pixel-position batches and taken one pixel over on the perspective path, which costs two more texture-coordinate evaluations per pixel, so it is slower. No mip levels. Off by default |
| `RECOMP_FFP_FLIP_NORMALS` | light the side of a fixed-function mesh that faces the viewer, even when the title left two-sided lighting off. Not hardware behaviour: a compatibility option for a game project to turn on, off by default |
| `RECOMP_FFP_FOG` | fog for fixed-function batches, from the distance `SET_FOG_GEN_MODE` asks for; see [Fog](#fog). Off by default |
| `RECOMP_STRIP_ALT_WINDING` | emit every odd triangle of a triangle strip with its first two vertices swapped, so all of a strip's triangles wind the same way, as a strip does on hardware. Off by default: the executor emits `(i, i+1, i+2)` for every `i`. A back end that culls, or lights two-sided, from the winding drops or back-lights every second strip triangle without it |
| `RECOMP_VSH_BATCH=1` | run a batch's vertex program for 8 vertices at a time instead of one. The program is turned into a list of operations on single channels, each done for all 8 before the next, so swizzles, masks and `MOV`s cost nothing and what no output needs is left out. An index that occurs again takes the vertex the first one made. The vertices are the same to the bit; a program that may write `c[]` still runs one vertex at a time. Off by default |

## W-Buffers

With `SET_CONTROL0` bit 16 (`Z_PERSPECTIVE_ENABLE`, Direct3D's `D3DZB_USEW`) the
depth buffer holds the clip w. `RECOMP_WBUFFER=1` obeys it; without the switch,
depth is the window z for every title. The rules, read off the console pictures
of [nxdk_pgraph_tests](https://github.com/abaire/nxdk_pgraph_tests) (suite
"W buffering") and kept in `nv2a_wbuffer.h`:

- 1/w is linear on the screen; the depth is 1 over it, rounded down.
- `SET_CLIP_MIN`/`MAX` are limits on w. z is not looked at, so it does not clip
  at the near plane either.
- Polygon offset adds its bias in depth steps. Its slope is one number per
  triangle, w's slope where the console starts to draw it, although w's slope
  changes from pixel to pixel. Thin slivers start elsewhere on the console in a
  way that is not known, so their offset can differ.

A back end is told through `Nv2aRenderState.w_buffer`. Not covered: float depth
formats, and batches drawn without a transform, which keep z.

## The DMA Walk Is Opt-In

`RECOMP_PB_WALK=dma` turns on the DMA-engine walk; without it the executor
scans each segment between the previous `DMA_PUT` and the new one, as it did
before the walk existed.

The walk is the more faithful of the two, and that is the reason it is opt-in.
Told exactly how far the GPU has got (`DMA_GET` per command and the `0x0310`
latch), XDK D3D's fence code takes its "GPU far behind" path: it patches a
software method (`NO_OPERATION` with a value) into the pushbuffer and sleeps on
an event that the GPU's interrupt for that method sets. Until the runtime
delivers that interrupt, a title that runs under the segment scan can freeze
under the walk on the first screen whose pushbuffer makes the walk long
enough. Burnout 3 did, at its Crash Nav menu, with the main thread in
`KeWaitForSingleObject` under D3D's fence wait.

Turn the walk on for a project that delivers the GPU's software-method
interrupt, or to bring up a title the segment scan draws wrongly.

## Frame Times in the Report

The periodic `[GPU]` report (`RECOMP_PB_REPORT_MS`) gives frames per second
as an average, which hides single long frames: a title at 30 fps that stops
for a quarter of a second every few seconds still reads close to 30. So the
same line also gives the longest host time between two flips since the last
report, and how many frames went past 50, 100 and 250 ms:

```
[GPU] 29.80 fps (12034 flips); longest frame 262 ms, over 50/100/250 ms: 3/1/1
```

A frame still open when the report prints counts towards the longest, so a
stall shows in the report it happens in. Every number on the line is host
time. `tests/nv2a_frame_time` checks them against a test clock.
