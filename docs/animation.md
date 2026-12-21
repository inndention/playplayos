# Shader animation: the high-return tricks

PlayPlay OS draws its code-based animation (music videos, spots, station
idents, No Humans TV backgrounds) in GLSL shaders, with no diffusion and no
photos. The biggest jumps in how real a frame looks rarely come from more
polygons or more samples. They come from faking optics, letting shaders
stand in for geometry, taking light away, and getting the colour maths
right. This guide covers the tricks the engine ships as libraries, when to
reach for each one, and what each one gives away.

The libraries are in [`anim/glsl`](../anim/glsl), with one example scene for
each in [`anim/examples`](../anim/examples) and a renderer, `anim/pp_anim.py`.
On top of them sit the film pass (camera and film tricks from Blender and
Unreal Engine 5.5), the parallax engine for animating images
(`anim/parallax.py`) and motion comics (`anim/comic.py`), each covered
below.

## Quick start

```
pip install moderngl numpy                 # once; any OpenGL 3.3 driver works
xvfb-run -a anim/pp_anim.py check          # compile every library and example
xvfb-run -a anim/pp_anim.py still pom_wall out.png --size 1920x1080 --aa 2 --time 3
xvfb-run -a anim/pp_anim.py video city_dusk out.mp4 --seconds 10 --param 0.7,0,0,0
```

`xvfb-run` is only needed on a box with no display. Mesa's software driver
(llvmpipe) renders everything here without a GPU, slowly; a real GPU is a
few hundred times faster.

A scene is one file that defines `vec3 ppScene(vec2 uv)` and returns
**linear** light for a pixel (`uv.x` runs -aspect..aspect, `uv.y` -1..1).
The renderer puts every library in front of it, and `pp_main` does the
supersampling, the exposure, the filmic tone map and the sRGB encode. Scenes
can read `uTime` (seconds), `uRes`, `uExposure` and `uParam` (four free
values for the scene).

## Which trick first

| You want | Reach for | Cost per pixel | Its catch |
| --- | --- | --- | --- |
| Depth in brick, cobbles, panels, grates | POM (`pp_pom`) | 10 to 50 height reads | Flat silhouette at grazing angles |
| Lit buildings, a skyline, a train full of rooms | Interior mapping (`pp_interior`) | One box intersection | Camera can't go inside; same box shape |
| Objects that read as solid, not CG | Rounded edges (`pp_bevel`) | One or two extra normals | Only the shading is rounded |
| Surfaces that don't look like plastic | Layered roughness, wear, decals (`pp_surface`) | A few noise calls | Needs restraint; wear in the wrong place reads fake |
| Texture on rock, terrain, kitbash with no UVs | Triplanar (`pp_triplanar`) | Three samples | Smears on 45-degree slopes |
| Vast skies, valleys, space, weather | Parallax cards (`pp_cards`) | One plane hit per card | Big camera rotations reveal the planes |

Order of impact, most to least, in our tests: colour maths (below), then
rounded edges, then layered roughness, then parallax cards for anything far
away, then POM and interior mapping for anything that would otherwise need
thousands of small parts.

## Colour maths (pp_core)

Most "it looks CG" problems are colour problems, and fixing them costs
nothing.

- Shade in **linear** light. Convert any colour you pick by eye with
  `ppSrgbToLinear` before you light it.
- Tone map **once**, at the very end (`pp_main` does it with `ppFinish`):
  `ppAces` rolls highlights off like film instead of clipping them, so a sun
  or a lamp can be 10 to 30 times brighter than a wall and still look right.
- Light values can and should exceed 1. A lamp at 1 looks like paint.
- Subtract light as much as you add it: contact shadows, ambient occlusion
  and the dark gap in a crease carry more realism than another light.
- Distance should fade **toward the air's colour**, not toward grey:
  `ppAerial(col, fogCol, dist, density)`.
- Never blur, mix or average colours that are still sRGB-encoded.

## Lens finish (pp_main)

`pp_main` adds a vignette (`uVignette`, 0.25 by default in `pp_anim.py`) and
film grain scaled by brightness (`uGrain`, 0.03) before the tone map. Both
take light away or break it up rather than add it; together they hide
banding in skies and make the frame read as photographed. Set both to 0 for
graphics that must stay clean, such as a lower third.

Bloom above a brightness threshold and chromatic aberration need a second
pass over the frame; the music-video renderer has them, and they are next
for the engine.

## Parallax occlusion mapping (pp_pom)

A flat surface gets real-looking depth. The view ray is marched through a
height map in texture space, and the texture coordinates move to where the
ray hits. Bricks hide the mortar behind them as the camera moves, and a
second short march toward the light gives a soft self-shadow.

**Use it** on walls, pavements, floors, hull panels, grates and anything
seen mostly face-on that would otherwise need thousands of small parts.

**The catch:** the outline of the surface stays flat. At grazing angles the
edge gives it away. Hide edges behind trim, a corner, a kerb or fog, or keep
the camera from skimming the surface. It also adds nothing to collisions or
to how other objects sit on it.

**Cost:** 10 to 50 height reads per pixel (fewer when seen face-on: the
step count adapts to the angle). Steep parallax is the same march without
the final interpolation; it shows stair-steps but is cheaper, so use fewer
steps for things far away.

```glsl
PP_DECLARE_POM(pomBricks, ppHeightBricks)            // your own height function works too
PP_DECLARE_POM_SHADOW(pomBricksShadow, ppHeightBricks)

vec3 v = ppToTangent(-rd, n, t), l = ppToTangent(sunDir, n, t);
vec3 hit = pomBricks(uv, v, 0.07, 48);               // .xy shifted uv, .z height there
vec3 nt = PP_HEIGHT_NORMAL(ppHeightBricks, hit.xy, 0.07, 0.004);
float shadow = pomBricksShadow(hit.xy, hit.z, l, 0.07, 16);
```

Height is 1 at the top of the surface and 0 at the bottom. `depth` is how
deep the relief goes in texture units: 0.02 to 0.1. For a height texture use
`ppPomTex`. Ready-made height fields: `ppHeightBricks`, `ppHeightCobbles`,
`ppHeightPanels`. Use `hit.z` as ambient occlusion (`mix(0.35, 1., hit.z)`);
the bottoms of joints should be darker.

Example: `anim/examples/pom_wall.glsl` (`--param 0` shows the steep look,
`1` the full POM).

## Fake rooms behind windows (pp_interior)

One flat window quad shows a furnished room with true parallax. The view ray
is intersected with an imaginary box behind the glass, and the wall, floor
or ceiling it hits is shaded. A whole skyline costs one quad per facade.

**Use it** on office towers, apartment blocks, shop fronts, train and plane
windows, the station building behind a shot.

**The catch:** nothing is really inside. The camera can't go in or get so
close that the room's flatness shows, and every room is the same box. Vary
each window's depth, colours, exposure, furniture and blinds (the helpers do
this from the window's id) so the repetition doesn't show.

**Cost:** one ray-box intersection and a little shading per window pixel.

```glsl
vec3 viewTS = ppToTangent(-rd, wallNormal, wallTangent);
float lit = ppWindowLit(windowId, night, 0.7);       // 70% of rooms occupied
vec3 room = ppRoomProcedural(windowUV, viewTS, depth, windowId, lit, exposure);
room *= 1. - 0.85 * ppBlinds(windowUV, windowId, night);
vec3 glass = mix(room, skyReflection, fresnel);
```

`ppWindowLit` gives each window its own time to switch on, so a facade
lights up gradually through dusk and a few rooms go dark late at night: day
to night across a whole city with one number. With baked room art, put one
room per layer of a `sampler2DArray` and use `ppRoomAtlas`: each layer is a
straight-on render of a room whose back wall fills the middle half of the
frame. Pick the layer, tint and exposure per window from its id.

Example: `anim/examples/interior_skyline.glsl` (`--param 0.1` day, `0.55`
dusk, `0.9` night; `--param 0,1,0,0` cycles).

## Rounded edges (pp_bevel)

Nothing in the real world has a razor-sharp edge. A rounded edge catches a
thin line of light, and that line is what tells the eye the object is solid.
These helpers round edges in the shading only: the geometry stays the same.

**Use it** on everything hard-surfaced: boxes, panels, machined parts,
furniture, window frames, docking rings, latches, buildings.

**The catch:** the silhouette stays sharp, so very large radii look odd in
profile. Keep the radius small: a few millimetres on objects you could
hold, a few centimetres on building parts. For a big visible radius, round
the geometry itself (`ppSdRoundBox`).

**Cost:** one or two extra normal evaluations.

- Raymarched SDF scenes: `PP_BEVEL_NORMAL(map, p, radius)` in place of the
  plain normal. It works on any SDF, including booleans, without touching
  the shape.
- Boxes and flat faces drawn any other way: `ppBevelBoxNormal` and
  `ppBevelFace`.
- `PP_CURVATURE(map, p, eps)` measures how convex a point is. Feed it to
  `ppWear` so paint wears off edges first, and use its negative for dirt in
  creases. `ppEdgeMask` does the same for boxes.

Example: `anim/examples/bevel_blocks.glsl`. The back row is sharp, the front
row bevelled; it's the same geometry.

## Surfaces: roughness, metalness, wear, decals (pp_surface)

A flat roughness value says "plastic" faster than a low-resolution texture.

- **Metalness is binary.** A surface is metal (1) or it isn't (0). In-between
  values belong only where two materials meet, such as chipped paint over
  steel. `ppWorn` does that blend for you.
- **Roughness in three scales.** `ppRoughness(base, p, scale, amount)` adds
  large smudges, medium streaks and fine grain to the base value. Grazing
  highlights then break up the way real ones do.
- **Wear where things touch.** `ppWear(curvature, touch, p, amount)` takes
  convex edges and your own touch mask (handles, steps, the floor line). Worn
  places lose paint, show metal and get polished; a dirty rim forms next to
  them.
- **Decals kill tiling.** `ppDecalBox` projects a decal onto any surface,
  fading with depth so it doesn't smear down the sides. `ppDecalStripe` is a
  ready hazard plate and `ppStreaks` adds stains running down from an edge.
  Stamping a few decals costs far less than another material.
- **Lighting.** `ppLight` is GGX specular with Lambert diffuse and Schlick
  Fresnel, for one light; add one call per light. `ppAmbient` is a cheap
  sky and ground fill.

**The catch:** restraint. Wear in places nothing would touch, or roughness
noise larger than the object, reads as fake faster than none at all.

Example: `anim/examples/surface_wear.glsl` (`--param` 0 to 1 for how worn).

## Triplanar projection (pp_triplanar)

The texture is projected along the world X, Y and Z axes and the three are
blended by the surface normal, so anything can be textured with no UVs.

**Use it** for rock, cliffs, terrain, concrete, kitbashed greebles,
procedural SDF shapes and quick look development.

**The catch:** in the blend zone (slopes near 45 degrees) the three
projections overlap and can smear or ghost. Keep `sharpness` high (4 to 8)
and the pattern busy. It also costs three texture samples, and the texture
slides if the object moves unless you project in the object's own space.

```glsl
vec4 albedo = ppTriplanar(rockTex, p, n, 0.5, 6.);
float strata = PP_TRIPLANAR_FN(myPattern, p, n, 0.6, 6.);
n = PP_TRIPLANAR_BUMP(myPattern, p, n, 0.6, 6., 0.35);    // the pattern catches light too
```

Example: `anim/examples/triplanar_rocks.glsl` (`--param 0` soft blend, `1`
crisp).

## 2.5D parallax cards (pp_cards)

Flat cards (distant ridges, cloud banks, a far city, haze and dust sheets,
light shafts, nebula wisps, stars) stand at staggered depths and drift at
their own speeds. The eye reads the different motion as huge volume, at a
tiny fraction of the cost of real volumetrics.

**Use it** for skies, valleys, space, weather, crowds of distant things,
and anything far enough away that its depth can't be judged directly.

**The catch:** each card is flat. Keep camera rotation small and its motion
mostly sideways or forward; a big orbit shows the planes. Several thin cards
beat one thick one, and every layer should drift a little (wind, orbit,
time) so nothing sits frozen.

**Cost:** one plane intersection and one pattern per card per pixel.

```glsl
PPCard c = ppCard(PP_CARD_RIDGE, 1500., 500., 120., vec2(0), ridgeColour, 1., seed);
float hitT; vec4 s = ppCardTrace(c, ro, rd, vec3(0, 0, 1), vec3(0, 1, 0), uTime, night, hitT);
col = ppCardOver(col, s, hitT, fogColour, 0.0002);       // farthest card first
```

Card kinds: `PP_CARD_RIDGE`, `PP_CARD_CLOUDS`, `PP_CARD_DUST`,
`PP_CARD_SHAFTS`, `PP_CARD_WISPS`, `PP_CARD_STARS`, `PP_CARD_CITY`. Lay them
far to near; `ppCardOver` fades each one into the air by its distance.

Example: `anim/examples/parallax_cards.glsl`.

## All together

`anim/examples/city_dusk.glsl` uses every trick in one shot: a street at
dusk where the near facade is interior mapping with rounded concrete bays,
the pavement is POM with a self-shadow and damp patches that turn glossy at
night, the materials use layered roughness, streaks and wear, and the
valley, clouds, far city and haze are parallax cards. It is all flat planes
and cards.

## Film tricks from Blender and Unreal Engine 5.5 (pp_film, pp_sky)

Both tools make renders read as cinema with the same handful of camera and
film effects. PlayPlay does them as a second pass over the frame, driven by
a small JSON of settings (`--film FILM.json`, or `"film"` in a parallax shot
or a comic panel). The scene only has to report how far away each pixel is
(`ppDepth = t;` after its hit) and, if it has a sun, where that is on screen
(`ppSunUV = ppSunScreen(...)`).

| Effect | Where it comes from | Settings | Its catch |
| --- | --- | --- | --- |
| Depth of field from a real lens | UE CineCamera, Blender camera DoF | `focal_mm`, `fstop`, `focus_m` | Gathered, not scattered: thin out-of-focus edges can ghost; keep `fstop` at 2 or above for wide shots |
| Bloom with a threshold | Blender Glare (Bloom), UE Bloom | `bloom`, `bloom_threshold` | Glow on everything (threshold too low) looks like a soft-focus filter |
| Anamorphic glare streaks | Blender Glare (Streaks) | `streaks` | Use on night scenes and bright points only |
| Light shafts / god rays | UE Light Shafts | `god_rays` | Needs sky behind gaps (arches, trees, windows); a clear view of the sun just looks hazy |
| Lens distortion, chromatic aberration | Blender Lens Distortion, UE post | `distort`, `ca` | A little goes a long way; strong values look broken |
| Motion blur | Blender shutter, UE motion blur | `shutter` (0.5 = 180 degrees), `motion_samples` | Each sample is a whole render: 4 samples cost 4 frames |
| Eye adaptation | UE Auto Exposure | `auto_exposure` 0..1, `exposure` | Full adaptation flattens a deliberate dark shot; 0.5 keeps the mood |
| AgX tone mapping | Blender 4's default view | `tonemap`: `agx`, `agx-punchy`, `aces`, `none` | Use `none` for photos and drawings, which are already finished |
| Grading | Blender Color Balance, UE color grading | `lift`, `gamma`, `gain`, `saturation`, `contrast` | Grade after the look is lit, not to fix lighting |
| Physical sky | UE Sky Atmosphere | `ppSkyAtmosphere`, `ppSunDisk`, `ppSunColour` | Single scattering: deep twilight runs dark; add clouds with cards |
| Exponential height fog | UE Exponential Height Fog | `ppHeightFog` | Too dense and every distance looks the same; it's for valleys and depth cues |
| Distance-field shadows and AO | UE5 distance field shadows and AO | `PP_SOFT_SHADOW`, `PP_AO` | Only for SDF scenes; cost grows with steps |
| Eased keyframes | Blender F-curves | `ppEaseInOut`, `ppBezierEase`, `ppSpring`; `curves.py` in Python | Linear moves look robotic; ease every camera move |

`anim/examples/film_shot.glsl` with `film_shot.json` uses all of it:

```
xvfb-run -a anim/pp_anim.py video film_shot shot.mp4 --seconds 8 --film anim/examples/film_shot.json
```

## The parallax engine (anim/parallax.py)

Still pictures brought to life by a moving camera, two ways:

- **One picture and a depth map** (white near, black far). Each pixel
  marches through depth from near to far, so near things slide over far
  ones and hide them correctly. With no depth map a rough one is made (the
  bottom of the frame near, the top far). A shader scene can be the picture:
  `"scene": "city_dusk"` renders a still and its exact depth, then animates
  it. `pp_anim.py depth SCENE still.png depth.png` saves the pair.
- **Cut-out layers** with alpha at set distances (the multiplane camera):
  sky at 2000 m, ridges, hills, trees, grass at 9 m. The camera moves in
  three dimensions and each layer moves by its own distance.

Camera keys are eased like Blender F-curves (`"ease"`, `"linear"`, `"in"`,
`"out"`, `"hold"`, `"spring"` or bezier handles). Moving elements can be laid
on top in their own boxes: fire, sparks, embers, smoke, rain, snow,
lightning, glow (`pp_fx`). The result goes through the film pass, so
parallax shots get real depth of field and bloom on the fire.

**The catch:** whatever was hidden behind a near object was never in the
picture. Small moves stretch the background into the gap; big moves show
it. Keep sideways travel to a few percent of the frame in depth mode, or use
layers whose back plates are painted all the way across.

## Motion comics (anim/comic.py)

Comic-book pages that move. A book is JSON: page size and paper, a style
(halftone dots, ink lines, paper grain), timing, and pages of panels. Each
panel is one of four kinds:

| Kind | What it does |
| --- | --- |
| `animated` | A shader scene that plays (optionally through the film pass) |
| `parallax` | A parallax engine shot: a picture and depth, a scene still, or layers |
| `still` | A picture or a scene frozen at a time |
| `element` | A still with one thing alive on it: fire, sparks, embers, smoke, rain, snow, lightning, glow |

The camera reads the book: it shows the whole page, glides to each panel in
turn (eased centre, zoom in log space and a slight pull-back on long moves),
holds while the panel plays, pulls back, and turns the page with a page
curl (or a slide or a cut). Halftone dots are printed in page space, so they
grow as the camera moves in, like a real page. Panels off screen keep their
last picture and cost nothing.

```
python3 anim/demo/make_layers.py anim/demo/valley
xvfb-run -a anim/comic.py render anim/demo/book.json comic.mp4 --size 1920x1080
```

**The catch:** every visible animated panel renders each frame at its
on-screen size, so a page of six animated panels costs six renders a frame
while the whole page is in view. Mix in stills and elements; they're nearly
free.

## Studio projects (anim/studio.py)

A studio project holds everything a production uses and every change made to
it, and hands its renders to Star Edit as a timeline you can keep cutting.

**The file.** `NAME.ppstudio` is a ZIP: `studio.json` (the project as it
stands), `history.json` (every version) and `assets/` (the bucket's files).
Renders go next to it in `NAME.renders/`, named by shot and a hash of
everything that changes the picture, so an unchanged shot is never drawn
twice. `render` saves the project, tagged "before render", before it draws a
frame.

**The asset bucket.** Every asset has a role (world, character, hero,
background, effect, sound, music, prop), tags, and the worlds it belongs to.
Worlds are assets too: a shader scene or a background picture. Membership is
many-to-many, so a character, an effect or a sound can belong to any number
of worlds, and a world lists everything in it:

```sh
S="python3 anim/studio.py"
$S new robots.ppstudio "Robot Valley" --size 1280x720 --fps 24
$S asset add robots.ppstudio --scene city_dusk --role world --name "Neon City"      # a1
$S asset add robots.ppstudio valley.png --role world --name "Pine Valley"           # a2
$S asset add robots.ppstudio gary.png --role character --name Gary --world a1 --world a2 --tag host
$S asset add robots.ppstudio zap.wav --role sound --name Zap --world a1 --world a2 --tag electric
$S asset add robots.ppstudio --fx sparks --role effect --world a1
$S asset list robots.ppstudio --world a1          # everything in Neon City
$S asset tag robots.ppstudio a3 --tag hero --leave a2
```

**Shots and scene changes.** A shot is a world, a cast (only members of that
world), a length and a look. A scene world with no cast renders through the
film pass; anything with a cast renders as layered parallax (the world as the
back plate, the cast as cut-out sprites standing in it):

```sh
$S shot add robots.ppstudio --world a2 --name "Gary in the valley" --seconds 4 --with a3
$S mod robots.ppstudio s6 relight 0.2           # night (param 0 of the world)
$S mod robots.ppstudio s6 regrade warmer        # warmer, cooler, punchy, flat, mono
$S mod robots.ppstudio s6 push                  # push, pull, pan left|right: a camera move on the frame
$S mod robots.ppstudio s6 fx sparks 0.3 0 0.4 0.5
$S mod robots.ppstudio s6 swap a3 a4            # recast, or swap the world
$S mod robots.ppstudio s6 set seconds 6         # any value; `patch` takes raw set/del ops
```

**The history tree.** Every change is a version. Undo and redo step through
them; a change made after an undo starts a new branch and the old one stays,
so nothing is ever thrown away. `checkout N` jumps to any version, and every
version records a hash of the state it leads to, so a damaged history is
caught instead of replayed wrong:

```sh
$S undo robots.ppstudio
$S mod robots.ppstudio s6 regrade cooler         # a branch: the warmer version is still there
$S log robots.ppstudio                           # the tree; * is where you are, +- where a branch splits
$S checkout robots.ppstudio 9
```

**Into Star Edit.** `render --edit cut.starproj` renders every shot and, the
first time, lays them on V1 in order with a marker naming the version. Each
clip remembers its studio file, shot and version. After that, renders only
re-point those clips at the new pictures and keep every trim, move and split
the editor made; a shot added later goes on the end of V1:

```sh
$S render robots.ppstudio --edit robots.starproj
$S rerender robots.ppstudio s6 --edit robots.starproj
```

In Star Edit a Studio clip shows its shot and version, with scene buttons
(Day, Night, Warmer, Cooler, Punchy, Push in, Pull out, Sparks, Rain, Clear
FX, Undo, Redo) that save the cut, change the shot and re-render it in place
(see [Star Edit](star-edit.md)).

## The master library (anim/library.py)

One library, shared by every studio project, holds who and what exists across
all the shows. An entry is an identity, not a file:

- **styles**: the same likeness drawn many ways (puppet, comic, pixel,
  photoreal, logo...), each a picture, a shader scene, an effect or a sound;
- **references**: real-world pictures, sounds and clips it is based on or must
  match, with where they came from;
- **lore**: dated notes on who it is and what has happened to it, in order;
- **tags, shows and aliases** for finding it, and the projects that use it.

It lives in `$PLAYPLAY_LIBRARY` (or `~/PlayPlay/Library`): `library.json`,
`history.json` (every change is a version, with undo) and `files/`, where
each file is kept once, by its hash.

```sh
L="python3 anim/library.py"
$L add Gary --role character --show "No Humans TV" --lore "Hosts the late block"
$L style Gary puppet gary.png
$L style Gary comic gary-ink.png --note "ink lines, halftone"
$L ref Gary crt-set.jpg --note "the set his head is based on" --source "prop shelf"
$L ref Gary voice-take.wav
$L lore Gary "Hates being called a TV"
$L tag Gary --alias G-Bot
$L find --show "No Humans TV"
$L sheet Gary                 # a reference sheet for writers, artists and the AI team
$L browse                     # every asset of every studio project, with its worlds and links
$L export Gary out/gary       # files + manifest.json for a game engine or any other tool
```

Studio projects take an identity in one of its styles and keep the link, or
send a new style back:

```sh
$S asset add comic.ppstudio --from Gary --style comic --world a1
$S asset publish robots.ppstudio a3 --style puppet --show "No Humans TV"
```

Each time a studio project is saved it registers with the library (set
`PLAYPLAY_LIBRARY=off` to stop that), so `browse` and `sheet` always show
where everything is used.

## For the AI production team

When an agent writes a scene:

1. Start from `pp_main`'s contract: return linear light, never tone map or
   encode yourself.
2. Bevel every hard edge, and give every surface multi-scale roughness. These
   two cost almost nothing and do the most.
3. Put anything farther than about 200 metres on parallax cards.
4. Use POM for repeating relief and interior mapping for windows instead of
   modelling them.
5. Keep metalness binary, keep lights brighter than 1, and add contact
   shadows and occlusion where things meet.
6. Set `ppDepth` (and `ppSunUV` when there's a sun) so the film pass can do
   depth of field and light shafts, and ease every camera move.
7. For a still you want to move, use the parallax engine before modelling
   anything; for a story in pictures, a motion comic.
8. Run `pp_anim.py check`, then render stills at a few times before a whole
   video.
9. Read the character's `library.py sheet` before writing them, keep to its
   lore and styles, and add what the episode changes with `library.py lore`.
10. Build episodes as studio projects so every shot can be changed and
   re-rendered from the edit, and every change can be undone.
