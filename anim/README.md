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
| `glsl/pp_main.glsl` | The entry point: supersampling, exposure, tone map, sRGB |

`pp_anim.py check` compiles every example; `still` and `video` render one.
`tests/test_anim.py` renders each example small and checks the pictures.
