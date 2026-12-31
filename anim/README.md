# anim: shader animation libraries

GLSL libraries for PlayPlay OS's code-based animation, with an example scene
for each and a renderer. The guide, with when to use each trick and what it
gives away, is [docs/animation.md](../docs/animation.md).

| Library | What it gives you |
| --- | --- |
| `glsl/pp_core.glsl` | Hashes, noise, fbm, SDF shapes and normals, a camera, and the colour maths (linear, ACES, sRGB, aerial fade) |
| `glsl/pp_surface.glsl` | Materials: binary metalness, multi-scale roughness, wear, projected decals, streaks, GGX lighting |
| `glsl/pp_bevel.glsl` | Rounded-edge normals for SDF scenes and flat faces, curvature, edge masks |
| `glsl/pp_triplanar.glsl` | Triplanar projection and bump for textures and procedural patterns |
| `glsl/pp_pom.glsl` | Parallax occlusion mapping and steep parallax, self-shadow, ready height fields |
| `glsl/pp_interior.glsl` | Fake rooms behind windows: procedural rooms, room atlases, lights coming on through dusk |
| `glsl/pp_cards.glsl` | 2.5D parallax cards: ridges, clouds, dust, light shafts, nebula wisps, stars, a far city |
| `glsl/pp_sky.glsl` | Physical sky (Rayleigh and Mie), sun disc and colour, exponential height fog |
| `glsl/pp_fx.glsl` | Moving elements: fire, sparks, embers, smoke, rain, snow, lightning, flicker, glow |
| `glsl/pp_film.glsl` | The film pass: depth of field, bloom, streaks, light shafts, lens, eye adaptation, AgX, grading |
| `glsl/pp_parallax.glsl`, `pp_parallax_layer.glsl`, `pp_fx_overlay.glsl` | The parallax engine's passes |
| `glsl/pp_comic.glsl` | Comic pages through a camera, halftone and ink, and the page curl |
| `glsl/pp_main.glsl` | The entry point: supersampling, exposure, tone map, sRGB, or colour and depth for the film pass |

| Tool | Does |
| --- | --- |
| `pp_anim.py` | Compile, render stills, depth maps and videos, with or without the film pass |
| `parallax.py` | Animate a picture (with a depth map, or a scene still) or cut-out layers |
| `comic.py` | Render a motion comic from a book JSON |
| `curves.py` | Keyframes with Blender-style easing |
| `studio.py` | Studio projects: the asset bucket and worlds, shots, scene changes, renders handed to Star Edit |
| `history.py` | The undo tree under studio projects and the library: every change kept, branches, checkout |
| `library.py` | The master library: identities with styles, real-world references and lore, shared by every project |
| `scene/`, `pp_scene.py` | The scene renderer: characters with fluid motion and ragdolls, liquid, smoke and fire, phasing, surface detail and tessellation, depth of field, mood grades, sprite and NES looks, spatial sound, and the review timeline ([docs/scene.md](../docs/scene.md)) |
| `demo/make_cast.py` | Paints cut-out robot characters for trying studio projects |
| `demo/book.json` | A two-page demo comic using every panel kind (`demo/make_layers.py` paints its layers) |

`pp_anim.py check` compiles every example; `still` and `video` render one.
`tests/test_anim.py` renders each example small and checks the pictures, then
checks the film pass, both parallax modes and a two-page comic.
`tests/test_scene.py` checks the scene renderer.
`tests/test_studio.py` checks the undo tree, studio files, the bucket, the
library, and renders handed to Star Edit.
