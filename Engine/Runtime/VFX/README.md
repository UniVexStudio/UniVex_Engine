# Engine/Runtime/VFX

The visual effects module: an effect is a `.aefx` file (a particle system: emitters, their modules,
user parameters, scalability per quality level). The module loads and validates it, compiles it into
a program, and simulates it on the CPU.

| Piece | Role |
|---|---|
| `vfx_program` | Compiles an effect asset into the program an instance runs. |
| `vfx_instance` | One playing effect: emitter state, simulation step, parameters, stop / kill. |
| `vfx_world` | Owns every playing instance. Path-keyed asset cache, hot reload, quality level, global particle budget, distance culling, quarter-rate stepping out of view. |
| `vfx_shapes`, `vfx_values`, `vfx_templates` | Spawn shapes, value inputs (constant, random, curve, gradient), the built-in starter effects. |

## Handles

`VfxWorld` hands out a generational `VfxHandle` for every effect it plays. A handle that has ended
(finished, stopped and drained, or killed) never reaches the effect that later takes its slot.
`VfxHandle::ToPackedInt64()` is the effect id a script holds.

## Starting effects from a game

An effect on a level object's ParticleEmitter is the engine's own (`EngineCore::SyncVfxRuntime`).
The effects a game starts by hand - a hit spark where a bullet landed, a muzzle flash on a weapon
bone, a trail behind a hand - go through `Core::EffectAttachments` and these script functions (the
Blueprint nodes in the **Effects** category call the same ones):

| Function | Does |
|---|---|
| `effect.spawn(path, position, rotation)` | Starts the effect at a world place (rotation in degrees). Answers the effect id, 0 when it cannot start. |
| `effect.spawn_attached(path, object, bone, offset, rotation, follow)` | Starts it on an object, or on a bone of the skeleton at or under it when `bone` is named. The offset is in metres and turns with what it rides; the anchor's scale never stretches it. With `follow` it keeps moving with it. 0 when the file cannot be loaded or the object / bone does not resolve. |
| `effect.stop(id)` | Stops it emitting; what is already in the air finishes. |
| `effect.kill(id)` | Removes it at once. |
| `effect.is_playing(id)` | False once it has ended. An old id is stale, never another effect. |
| `effect.set_float / set_vec3 / set_color(id, name, value)` | Sets one of the effect's own parameters by name. False when the effect has no such parameter. |

Rules that hold for all of them:

- A **looping** effect plays until something stops it: keep the id, or use a non-looping effect for
  fire-and-forget.
- When the object an effect rides is destroyed, the effect stops emitting and stays where the object
  last was; when only the bone stops resolving (the skeleton is switched off) it keeps its last
  place and picks up again when the bone returns.
- Everything started by hand ends when Play ends and when the level is swapped.
- Every call fails closed (0 / false) without the game's services, on an empty path, on a
  non-finite number, or on an id that is not a live effect.

## Not done yet

Stated so nothing here reads as more than it is:

- Sprite renderers are drawn. Ribbon, mesh and light renderers compile but are not extracted or drawn.
- The death and collision events compile but spawn no sub-emitters.
- `target = Gpu / Auto` runs on the CPU; there is no GPU simulation of an `.aefx`.
- No sample `.aefx` ships besides the starter templates.
