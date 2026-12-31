# The scene renderer (anim/scene)

`anim/scene` renders scenes written as raymarched GLSL worlds, the way the
music-video shot lists do, and adds what a production needs on top: detailed
characters with fluid motion and ragdolls, liquid, smoke and fire, phasing,
surface detail and tessellation, depth of field, mood grading, flat sprite and
NES looks, spatial sound, and a review timeline whose notes come back to Star
Edit as markers. It sits beside the animation engine's libraries
([animation](animation.md)) and uses the same software OpenGL (Mesa's
llvmpipe works without a GPU).

Run it as `playplay-studio scene ...`, or from Star Edit, `pp` and the
Assistant through the `scene.*` and `review.*` actions (see "In the console").
Every switch is optional: an older shot list renders the way it did.

## The pipeline

```
world GLSL (core + lib/*.glsl + the world + main) -> HDR colour, G-buffer (depth, object, normal), real depth
  -> meshes (tessellated, depth-tested) -> depth of field -> sprite style -> grade (mood or automatic) -> finish -> NES
```

A shot is a JSON object: `world`, `t`, `p`, `seed`, `var`, `v`, `env`, `ons`,
`low`, `hi`, `beat`, `sec` and `time` as in the older shot lists, plus any of:

| Key | Carries |
| --- | --- |
| `cam` | `{pos, target, fov, roll}`; a world reads it with `srCamera()` |
| `rigs`, `rig_look` | up to two characters as 20 joints each (`scene.motion` or `scene.ragdoll`); the look is skin, shirt hue, hair, build |
| `blobs` | liquid particles from `scene.fluid.Particles.blobs()` |
| `fluid` | a smoke and fire field from `scene.fluid.Smoke2D.texture()` |
| `tex` | `{"uTex0": diffuse.png, "uTex1": detail.png, "uTex2": height.png}` |
| `meshes` | triangle meshes for the tessellated mesh pass |
| `k` | four free values a world reads as `uK` |
| `look` | the passes: `dof`, `grade`, `style`, `sprite`, `nes`, `finish` |

Worlds written for the older `common.glsl` render with
`--legacy-common path/to/common.glsl --world-dir path/to/shaders`; they get
depth of field once they set `gDepth` in their shade function.

## GLSL libraries (`anim/scene/glsl/lib`, `#include "lib/NAME.glsl"` in a world)

| File | Gives a world |
| --- | --- |
| `shade.glsl` | GGX lighting, soft shadows, ambient occlusion, a sky, wrapped light and back scatter for skin, rim (`srLit`, `SrMat`) |
| `surface.glsl` | Diffuse maps (triplanar, mip-correct), close-up detail textures that fade in near the camera, bump mapping from a height texture or noise, parallax occlusion mapping with self-shadow, SDF tessellation (`srDisplace`: displacement added only near the camera, fading in so nothing pops), a bevel highlight |
| `character.glsl` | Characters built from the joints every frame: face (eyes with irises, brow, nose, lips, cheeks, ears), hair with strands, hands with fingers and thumb, shirt, trousers with soft folds, shoes. Animation and ragdoll drive the same model |
| `fluid.glsl` | Liquid as metaballs with water shading, a lit smoke and fire volume, curl noise, flow-mapped water, caustics, foam |
| `phase.glsl` | Phasing: a dissolve with a glowing edge, a body passing through a wall, a ghost echo, a hologram |

The animation engine's own libraries (`anim/glsl`: materials, bevels,
triplanar, parallax occlusion, interiors, cards, sky, effects, the film pass)
are the place for new shared tricks; these files hold what the scene
renderer's characters, fluids and G-buffer need.

## Python (`anim/scene`)

| Module | Use |
| --- | --- |
| `render.py` | `Renderer(w, h).frame(shot, look)` gives an RGB frame; `frame_from_image(rgb, look)` runs the looks on footage |
| `motion.py` | Character motion: feet planted on footsteps with two-bone IK, one gait phase so walk and run blend in step, a critically damped spring on every channel (overlap and follow-through), clips `idle walk run dance wave point crouch look` blended by weight, some as layers |
| `ragdoll.py` | Ragdoll: takes over from the animation mid-move with its momentum, impulses, ground, boxes and spheres, joint limits, knees that bend one way |
| `fluid.py` | `Smoke2D` (stable fluids with buoyancy and vorticity) and `Particles` (an SPH-style liquid) |
| `mood.py` | Twelve moods, blends of moods, a point on the valence and arousal circle, `AutoGrade` (exposure, white balance and a music-driven mood, smoothed), `.cube` LUT export |
| `looks.py` | The NES look (256 pixels across, the PPU palette, a backdrop and three colours per 16x16 block, ordered dithering) and sprite sheets |
| `mesh.py` | Meshes for the GPU tessellation pass: an OBJ reader, generators, matrices |
| `audio.py` | Stereo widening, a moving source (pan, interaural delay, head shadow, distance, doppler), reverb in context (a room per world, crossfaded at cuts), a phaser |
| `review.py` | The review timeline's server and the readers that bring notes back |

### Looks

```json
{"dof": {"focus": "auto", "focal": 85, "fstop": 1.4, "bokeh": "hex", "max_px": 24, "cat_eye": 0.5},
 "grade": "awe",
 "style": "sprite",
 "sprite": {"radius": 3, "bands": 4, "ink": 1, "ink_width": 1.5},
 "nes": {"width": 256, "dither": 0.45, "scanlines": 0.1, "colours": 12},
 "finish": {"uPhaseSplit": 0.5, "uGrain": 0.03}}
```

- `focus`: metres, `"auto"` (what is at the centre, eased), `[x, y]` in the frame, or `{"point": [x, y, z]}` (a character's head).
- `grade`: a mood (`neutral joy euphoria awe romance calm nostalgia melancholy tension dread anger mystery`),
  a blend (`{"joy": 0.7, "nostalgia": 0.3}`), a circle point (`{"valence": 0.5, "arousal": -0.2}`),
  or the automatic grade (`{"auto": true, "mood": "calm", "intensity": 1}`).
- `style`: `film`, `sprite` (render at twice the size for razor-sharp ink lines), `nes` or `clean`.

`playplay-studio scene luts DIR` writes every mood as a `.cube` for ffmpeg's
`lut3d` or anything else that takes LUTs.

### Meshes with tessellation

```python
from scene import mesh as M
rock = M.load_obj("statue.obj")          # or M.rock(), M.icosphere(), M.grid()
shot["meshes"] = [dict(mesh=rock, model=M.translate(0, 1, 0),
                       tex={"uTex0": "albedo.png", "uTex2": "height.png", "uTex1": "detail.png"},
                       tess=dict(max=48, near=1, far=20, disp=.1, phong=.75), uv_scale=1, detail_scale=8, bump=1)]
```

Triangles split more the closer they are to the camera, Phong tessellation
rounds them, and the height map pushes the new points out, so a close-up gets
real relief in its outline. Needs OpenGL 4.0 or newer.

### Sound

```sh
playplay-studio scene audio song.wav out.m4a --widen 1.4 --context shots.json   # the reverb follows the worlds
playplay-studio scene audio fx.wav out.wav --pan keys.json --doppler             # keys: [{t, pan, dist}]
```

`--context` maps each shot's world to a room (`scene.audio.WORLD_ROOMS`) and
crossfades at the cuts, so a tail keeps ringing into the next shot.

## The review timeline

```sh
playplay-studio scene review ~/Media/Renders        # http://127.0.0.1:8790/, this box only
```

Pick a render, scrub it frame by frame, and pin notes to a frame or a range:
Timing, Content, Context, Look, Audio or Other, with must, should or idea,
replies and resolve. The timeline shows the shots and worlds (from the shot
list, or from a Star Edit project's clips), thumbnails, the waveform and the
project's markers. Notes save next to the render as `NAME.review.json` (and in
the browser). `anim/scene/review.html` also works opened as a file.

The notes come back three ways:

```sh
playplay-studio scene notes-by-shot render.mp4.review.json shots.json      # the shots to re-render, with their notes
playplay-studio scene notes-to-starproj render.mp4.review.json news.starproj  # markers in a closed project (backup kept)
playplay-studio scene notes-vtt render.mp4.review.json notes.vtt           # captions any player shows
```

A notes file is `{"format": "playplay-review/1", "video", "fps", "duration",
"shots", "notes": [{"id", "t", "t2", "frame", "end_frame", "timecode", "cat",
"pri", "text", "author", "created", "done", "replies", "shot", "world"}]}`.

## In the console

| Action | Does |
| --- | --- |
| `scene.look` | A mood grade, the automatic grade, or the sprite, NES or clean look on a clip; a new file in the Renders folder |
| `scene.audio` | Width, a Haas delay, a room's reverb at a distance and a phaser on a clip; a new 24-bit WAV in the Renders folder |
| `scene.render` | A shot list to an H.264 file in the Renders folder, with a song under it if given |
| `scene.jobs` | The looks, sound and renders running and finished |
| `review.open` | Starts the review timeline on the Renders folder and answers its address (this box only) |
| `review.import` | A render's open notes onto the open project as markers (`[note timing] ...`), at an offset; a marker already at that moment stays |

The jobs run `anim/pp_scene.py` with `$PLAYPLAY_PYTHON` (a Python with numpy
and moderngl) on threads of their own; the tray says when one ends, with the
`scene.done` and `scene.failed` events. The source is never changed.

## Test clips

`playplay-studio scene demo --out DIR` paints the test textures and renders
`01_surfaces.mp4` to `08_audio.mp4` and `feature_reel.mp4`.
`tests/test_scene.py` checks the motion, sims, moods, NES rules, sound and
notes, and renders every look small; `tests/test_scene_actions.cpp` checks the
console actions.
