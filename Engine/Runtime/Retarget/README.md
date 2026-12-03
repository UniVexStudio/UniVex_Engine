# Retarget

Makes characters and animations from different rigs work together. The engine has one humanoid
skeleton of its own, the **AfterlightEngine Humanoid**. A character (`.aemodel`) or an animation (`.aeanim`)
is *conformed* to it: its bones are renamed to the humanoid's names, the character stands in the
humanoid's A-pose, and any bones it lacks are added. After that, every conformed animation plays
on every conformed character.

```
Retarget/
  Runtime/   ae_retarget: the humanoid, bone-name matching, joint checks, conforming
    Expose/    public headers (ae/retarget/...)
    Internal/  implementation
    Data/      humanoid_reference.json, embedded into the library at build time
    Tools/     ae_retarget_make_reference, which rebuilds the JSON from a source rig
  Editor/    the Retarget window (its code lives in Engine/Editor/EditorCore: editor_retarget_*)
```

**Why a module of its own.** Retargeting sits between assets and animation, and the editor needs
it but a shipped game only needs its results. Keeping it out of `Animation/` keeps that module
free of rig knowledge. The editor part will be its own target, so `ae_retarget` never depends on
the editor.

**Depends on:** `ae_math`, `ae_asset` (public), and `nlohmann_json` (private: only
`retarget_humanoid_ae.cpp` sees JSON).

## The humanoid

162 bones, in metres, +Y up, facing +Z with its left side toward +X. The root is on the ground at
the origin. The structure covers:

- the body: Hips, Spine1-5, Neck1-2, Head, clavicles, arms, legs, feet, toes;
- fingers with metacarpals;
- twist bones;
- corrective and muscle helpers;
- IK targets (IKFootRoot, IKFoot_L/R, IKHandRoot, IKHandProp, IKHand_L/R);
- sockets (Prop_L/R, Mount, CenterOfMass, Interaction).

Names are PascalCase with `_L`/`_R`, for example `UpperArmTwist1_L`.

The rest pose is an A-pose, defined exactly, so every conformed rig means the same thing by "rest":

| Part | Rest |
|---|---|
| Hips, spine, neck | Straight up. |
| Head | Level, looking along +Z. |
| Arms | 45 degrees below level and straight to the fingertips. Each elbow's bend axis lies across the arm so that it bends toward +Z. |
| Palms | Toward the body, thumb side forward: the knuckle line runs along +Z. |
| Legs | Straight down. |
| Feet | As they stood on the ground: flat, toes ahead and turned out a little. |
| IK bones | Exactly on the bones they follow. |

`Test/Retarget/retarget_humanoid_ae_tests.cpp` checks all of this against the shipped JSON:

- directions to 1e-4;
- palms;
- a level head;
- toes ahead of the heels;
- IK placement;
- left/right mirror to 1 cm.

The largest left/right difference is 9 mm, on the ankle helpers. It comes from the source rig's
own helper placement, not from the pose.

### Rebuilding the reference

The JSON is generated, not hand-written. The source rig (an FBX) is kept outside the repository:

```
build/Engine/Runtime/Retarget/Runtime/ae_retarget_make_reference <source.fbx> \
    Engine/Runtime/Retarget/Runtime/Data/humanoid_reference.json --report > report.tsv
```

- `BuildHumanoidReference` renames every bone through its key, poses it as described above, and
  refuses a rig that does not face +Z or has no hips.
- `--report` prints every bone before and after: world position, rotation and length to its
  parent. Check it before committing a new reference. Only the hips (set on the ground) and the
  IK bones (moved onto what they follow) may change length.

## Rigs from other tools

Names are read by meaning, and the tests cover the conventions in common use: Mixamo,
Unity Humanoid (`LeftUpperArm`, `LeftThumbProximal`), Rokoko (`LeftInHandIndex` is the
metacarpal), Rigify (`DEF-spine.004` is the first neck bone, `DEF-upper_arm.L.001` the first
twist, `DEF-palm.01.L` the index metacarpal), 3ds Max Biped (`Bip01 L Calf`), HumanIK
(`Character1_LeftUpLeg`), Xsens (`L5`, `T8`) and DAZ (`lShldrBend`). A name nothing here reads
stays unmatched, is kept as it is, and shows grey in the report.

Call of Duty XMODEL joint names are also read: the `J_` prefix is treated as joint metadata,
`LE`/`RI` as left/right, and COD joint labels map to the corresponding humanoid segments
(`J_Hip_LE` to the left thigh, `J_Knee_RI` to the right shin, `J_Elbow_LE` to the left
forearm, and `J_Wrist_RI` to the right hand). The matcher also reads the `J_MainRoot`,
`J_SpineLower`/`J_SpineUpper`, finger chains and weapon tags used by documented COD2/COD4/
World at War-era XMODEL exports and related IW3/IW5 naming tables. Facial, clothing and
game-specific attachment helpers with no humanoid equivalent remain as extra bones; they are
not incorrectly forced onto body joints. This is a naming profile, not a claim that every COD
title ships one identical skeleton.

The rig's rest pose can be anything (T-pose, A-pose, in between): directions are measured from
its actual bones. Which way it stands is measured too: a rig authored Z-up, or facing -Z or +X,
is stood up +Y and turned to face +Z first (`ConformedRig::orientation`), and its clips are
turned with it.

## Keeping the animation and the mesh

Conforming moves things; it never rebuilds them.

- **Animation.** Each clip is re-expressed so every bone sits exactly where the clip put it,
  in the humanoid's names and frames. `ConformedModelWithConformedClipLooksExactlyLikeTheOriginal`
  plays the original model with its clip and the conformed model with the conformed clip through
  the engine's own skinner and compares every vertex on every frame: they agree to 0.2 mm, for
  rigs as they came and for rigs turned every way.
- **Mesh.** Triangles, weights, UVs and vertex order are untouched; vertices, normals and tangents
  move with their joints into the A-pose. Where two bones turn differently at a vertex (a shoulder
  when the arm is lowered), a linear blend pinches the skin, so the move is blended with dual
  quaternions, which keep the volume. `MeasureMeshDistortion` reports how many edges changed
  by more than 10% and how far the worst went; `RetargetFiles` puts that in the character's
  report.
- **Skin blending caveat.** Vertices held by several bones are re-posed once, and the runtime
  then blends them linearly, so a vertex in a blend zone can differ slightly from the original
  animation there. Vertices held by one bone are exact.

## Playing a conformed clip

A conformed clip stores each bone's translation for the rig it came from. Played literally on a
character with longer or shorter limbs it would stretch them. So `ConformedPlayback` (used by
the player, the scrubber and the animation tree) changes what a conformed clip may drive:

- **Root, Hips and the IK targets** take the clip's translation, scaled by the character's hips
  height over the clip rig's.
- **Every other bone** keeps the character's own length and takes only the clip's rotation.
- Root motion is scaled the same way, so a taller character covers more ground.

A clip that is not conformed is played exactly as before. The plan is built on each step; that
cost has not been measured.

## Matching any rig

`MakeBoneKey` reduces a bone name to what it means: `"<side>|<words>"`.

- `upperarm_twist_01_l`, `UpperArmTwist1_L` and `DEF-upper_arm.L`-style names all read as
  `L|upperarm twist 1`.
- Namespaces (`rig:` and `Armature|`) and filler (`def`, `jnt`, auto-rigger prefixes) are dropped.
- Synonyms are folded to one word: calf, leg and lower leg all read as shin; ball and toe base
  read as toe; weapon reads as prop.

`MatchHumanoid(rig, reference)` pairs a rig's bones with the humanoid's by key. Spine and neck
chains of any length are spread end to end over the humanoid's, so three spine bones land on
Spine1, Spine3 and Spine5.

Each humanoid bone then gets a status:

| Status | Colour | Meaning |
|---|---|---|
| Good | green | Found, under the right parent, a sensible length. |
| Warning | yellow | Found but suspect. Its length is outside 60-160% of the humanoid's (scaled to the rig's hips height), or left and right differ by more than 15%. |
| Broken | red | Found but unusable: under the wrong parent, or no length. |
| Missing | grey | Not in the rig. Conforming adds it. |

Rig bones the humanoid has no place for (such as a head-top end bone) are kept as they are.

## Conforming

`ConformSkeleton(rig, match, reference)` makes a rig the humanoid:

- The humanoid's bones come first, with its names, parents and order. Bones the rig had keep its
  proportions; bones it lacked are added. The rig's own extra bones are kept after them, under
  their parents.
- Arms, hands, fingers and legs turn to the A-pose. Hips, spine, neck, head, clavicles and feet
  keep the rig's own shape, and the body is lifted back onto the ground.
- Every humanoid bone's rest rotation becomes the reference's frame, so a humanoid clip's
  rotations mean the same on every conformed rig.
- Added bones are fitted to the rig's own limbs: a spine bone between its neighbours at the
  humanoid's fraction, a twist along its forearm, IK targets on what they follow, the root on the
  ground under the hips.
- `moveOfRigBone` records how each original bone moved, which is what carries a skin along.

`RigFromMesh` + `ConformMesh` re-skin a `.aemodel`: vertices, normals and tangents move with
their joints into the A-pose, and the joints become the conformed skeleton's, with new inverse
binds and remeasured bounds. At the new rest every skinning matrix is the identity.

`ConformClip` re-expresses a clip for the conformed rig: at every frame each original bone sits
where the clip put it, now in the humanoid's names and frames. Added bones ride their parents and
IK targets follow what they follow.

## Files: in place, with a backup

`RetargetFiles(request, reference, progress)` conforms a character (`.aemodel`) and any number
of animations (`.aeanim`) where they are; it makes no new files.

1. Everything is read and conformed in memory first. A character that cannot be conformed (missing,
   static, no hips) stops the run before any file is touched. An animation that cannot be (no
   skeleton, already conformed, moves no bones) is left alone, with the reason in its report.
2. The originals are copied into `<backupRoot>/<timestamp>/` with a manifest.
3. Each result is written beside its file and moved into place. If any write fails, every file is
   put back from the backup.

`RestoreRetargetBackup(backupDir)` undoes a run byte for byte.

An animation can only be retargeted if it knows the skeleton it was made for. `.aeanim` v3 carries
that (`rest`: bones, parents and rest pose) plus a `conformed` flag; FBX takes are imported with it.
Clips saved before v3 have no skeleton and are asked to be imported again from their FBX. A clip
with neither a skeleton nor the flag still saves as v2, so nothing existing changes.

## The Retarget window

In Content, click an animation, then Ctrl+click or Shift+click others: the items picked are
lit, and a **Retarget N animations** button floats at the bottom of the item area. It opens the
window:

- **Character.** Pick a rigged model (or a `.aemodel`). Picking one in Content along with the
  animations chooses it for you.
- **Viewport.** Its own world in the middle of the window, a studio: sky over a ground colour, a
  light floor with metre lines that fades into fog at its edge, the AfterlightEngine humanoid and the
  character side by side. The bones are drawn in the four colours on both figures: the
  character's bones take the colour of the humanoid bone they answer. The camera faces them from
  the front and does not turn; the wheel zooms. No grid, axes, toolbar or corner gizmo.
- **Bones.** The humanoid's hierarchy, each bone a dot: green (found, fine), yellow (found, check
  it), red (found, broken), grey (missing: Generate adds it). The character's own name shows in
  brackets. Filter by name, or show problems only.
- **Animations.** Each says whether it will be conformed or why it will be left alone.
- **Generate Retarget** conforms the character and the animations in place on a worker thread with
  a progress bar; the originals go to `.retarget-backup/` beside the content folder. **Undo Last**
  puts them back.
- While the window is open the scene is put aside and the preview takes its place, the way the Entity
Editor does it; the main window shows a note, nothing is saved or played, and closing the window brings
the scene back untouched (with its skeletons updated if a character was conformed meanwhile). If the
editor is playing, or an entity is open, the window works without the picture.

After Generate or Undo, the assets are reloaded and every Skeleton3D in the open scene that
  uses that model gets the conformed (or original) bones.

A model source's imported model is what gets conformed. It lives in the import cache, so
importing the FBX again replaces it with the original: retarget again afterwards. A saved scene or
entity that is not open keeps the bones it had until it is opened and its Skeleton3D Source is set
again.

## Status

| Phase | State |
|---|---|
| R1a: humanoid reference, names, JSON, builder tool | Done |
| R1b: matcher and joint statuses | Done |
| R1c: conform skeleton, mesh and clip | Done |
| R2a: `.aeanim` v3 carries its skeleton; files conformed in place with backup and undo | Done |
| R2b: playback rule: a conformed clip drives translation only for Root, Hips and IK, scaled by height | Done |
| R3a: multi-select in Content, floating button, Retarget window (colours, Generate, Undo, Skeleton3D refresh) | Done |
| R3b: the window's own viewport (floor, sun, sky, joint colours on the bones) | Done |
