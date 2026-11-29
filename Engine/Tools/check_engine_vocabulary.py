#!/usr/bin/env python3
# Copyright (c) 2026 UniVex Studios. All Rights Reserved.
"""Enforces the engine-vocabulary boundary: names this engine has retired stay retired.

WHY THIS EXISTS. UniVex's architecture is its own - archetype/chunk ECS with a stateless
scene-graph facade (see FOUNDATION.md, "Entity/Scene"), a data-driven kind registry, and its own
scripting language. What it kept borrowing from other engines was only the VOCABULARY sitting on
top of that architecture. Each rename pass removes some of those names; without a check, the next
feature re-introduces one six months later and nobody notices, because a borrowed name compiles
exactly as well as an original one.

This is a ratchet, not a snapshot. The rule is: when you rename something, add the old name to
RETIRED below in the same commit. The list only ever grows, and CI refuses to let a retired name
come back.

TWO tiers, deliberately:

  * RETIRED - hard failure. Names this engine USED to have and has already removed. Any
    occurrence outside ALLOWED_PREFIXES is a regression. Zero false positives by construction,
    because these are our own dead names, not a guess about another engine's vocabulary.

  * FOREIGN_CLASS_NAMES - reported, never fails. Class names belonging to other engines that
    still appear in the tree, either as open findings (see GODOT_STYLE_AUDIT.md) or inside the
    ~35 comparative design comments that name another engine precisely in order to explain how
    UniVex differs. Failing on those would force deleting information, so they are surfaced as a
    count with a file list instead.

Exits non-zero and prints every violation. Run from anywhere:
    python3 Engine/Tools/check_engine_vocabulary.py [repo_root]
"""

import re
import sys
from collections import Counter
from pathlib import Path

SOURCE_EXTENSIONS = {".h", ".hpp", ".cpp", ".c", ".cc", ".cxx", ".inl", ".rs"}
BUILD_EXTENSIONS = {".txt", ".cmake"}
# Docs, tool scripts and icon files carry names too (an icon title or a README sentence is user-visible).
DOC_EXTENSIONS = {".md", ".py", ".svg"}
# Everything else that carries text and a name: build files, manifests, scripts, shaders, workflows.
BRAND_EXTENSIONS = {".cs", ".yml", ".yaml", ".json", ".sh", ".bat", ".xml", ".gradle", ".java", ".glsl", ".in", ".inc",
                    ".ini", ".txt", ".aeproject", ".aeproj", ".aescene", ".toml"}

# The engine is AfterlightEngine ("AE" in code, "ae_" in tool and file names) and the studio is Westward Studio. The
# names it had before are gone for good: nothing reads them, so nothing may write or mention them. Built from pieces
# so this file does not contain the words it forbids.
_OLD_BRAND = "".join(("U", "V", "E"))
_OLD_PRODUCT = "".join(("Uni", "Vex"))
BRAND_PATTERNS = (
    (re.compile(_OLD_BRAND), "the old engine abbreviation (now AE)"),
    (re.compile("".join(("U", "ve")) + r"(?=[A-Z])"), "the old CamelCase engine prefix (now Ae)"),
    (re.compile(r"(?<![A-Za-z0-9])" + "".join(("u", "ve")) + r"[_.-]"), "the old snake-case engine prefix (now ae_)"),
    (re.compile(_OLD_PRODUCT, re.IGNORECASE), "the old product and studio name (now AfterlightEngine / Westward Studio)"),
    (re.compile("".join(("uv", "bt")), re.IGNORECASE), "the old build tool name (now AEBT)"),
    (re.compile(r"\." + "".join(("u", "v")) + r"(?=[a-z]{2})"), "an old file extension (now .ae*)"),
    (re.compile(r"(?<![A-Za-z0-9_.])" + "".join(("u", "v")) + r"(?=(?:model|scene|prefab|entity|project|bp|wbp|mat|material|tex|anim|animlib|audio|skel|shader|save|table|montage|font|bundle|package|settings|assetdb|blob|fx)(?![A-Za-z0-9_]))"), "an old extension name written without the dot (now ae*)"),
)
SKIP_DIRS = {".git", "build", "node_modules", ".vs", "out", "_deps", ".uvbt", ".aebt", "ThirdParty", "target"}

# Names this engine has retired. Each entry is (old_name, what replaced it). Add to this list in
# the same commit that performs a rename - that is the whole mechanism.
RETIRED = {
    # The AfterlightEngine rename: the engine is "AE" in code and tools. Names that other repositories, saved files or
    # user data still depend on (file formats, the Hub contract, environment variables) are renamed in later stages.
    "UVE_ERROR": "AE_ERROR",
    "UVE_WARNING": "AE_WARNING",
    "UVE_ASSERT": "AE_ASSERT",
    "UVE_INFO": "AE_INFO",
    "UVE_DEBUG": "AE_DEBUG",
    "UVE_FATAL": "AE_FATAL",
    "UVE_TRACE": "AE_TRACE",
    "UVE_LOG": "AE_LOG",
    "UniVexBuildTool": "AEBuildTool",
    "WriteUveFile": "WriteAeFile",
    "ReadUveFile": "ReadAeFile",
    "EncodeUveFileEnvelope": "EncodeAeFileEnvelope",
    "DecodeUveFileEnvelope": "DecodeAeFileEnvelope",
    # The scene-object pass: the word "Node" left the engine's own types, files and labels.
    "SceneNodeKind": "SceneObjectKind",
    "NodeMetadataComponent": "ObjectMetadataComponent",
    "SceneNodeTypeComponent": "SceneObjectTypeComponent",
    "SceneNodeKindUVE": "SceneObjectKind",
    "NodeMetadataComponentUVE": "ObjectMetadataComponent",
    "SceneNodeTypeComponentUVE": "SceneObjectTypeComponent",
    # Enum renames persisted by number, so source-only ratification prevents reintroduction.
    "ProcessMode": "TickMode",
    "AutoTranslateMode": "LocalizeMode",
    "PhysicsInterpolationMode": "PoseSmoothing",
    "IsProcessing": "IsTicking",
    "ResolveProcessMode": "ResolveTickMode",
    "ResolveAutoTranslateMode": "ResolveLocalizeMode",
    "ProcessModeUVE": "TickMode",
    "AutoTranslateModeUVE": "LocalizeMode",
    "PhysicsInterpolationModeUVE": "PoseSmoothing",
    "IsProcessingUVE": "IsTicking",
    "ResolveProcessModeUVE": "ResolveTickMode",
    "ResolveAutoTranslateModeUVE": "ResolveLocalizeMode",
    # Variant types persisted by name (load-time aliases live in TryParseVariantTypeName).
    "PackedByteArray": "ByteArray",
    "PackedInt32Array": "Int32Array",
    "PackedInt64Array": "Int64Array",
    "PackedFloat32Array": "Float32Array",
    "PackedFloat64Array": "Float64Array",
    "PackedStringArray": "StringArray",
    "PackedVector2Array": "Vector2Array",
    "PackedVector3Array": "Vector3Array",
    "PackedColorArray": "ColorArray",
    "StringName": "InternedString",
    # The pose-graph pass (Phase 11).
    "AnimationGraphEvaluationResult": "PoseGraphEvaluationResult",
    "AnimationGraphValidationCode": "PoseGraphValidationCode",
    "AnimationGraphValidationResult": "PoseGraphValidationResult",
    "AnimationGraphParameter": "PoseGraphParameter",
    "AnimationGraphCacheKey": "PoseGraphCacheKey",
    "AnimationGraphCacheKeyHash": "PoseGraphCacheKeyHash",
    "ValidateAnimationGraph": "ValidatePoseGraph",
    "EvaluateAnimationGraph": "EvaluatePoseGraph",
    "AnimationGraphEvaluationResultUVE": "PoseGraphEvaluationResult",
    "AnimationGraphValidationCodeUVE": "PoseGraphValidationCode",
    "AnimationGraphValidationResultUVE": "PoseGraphValidationResult",
    "AnimationGraphParameterUVE": "PoseGraphParameter",
    "AnimationGraphCacheKeyUVE": "PoseGraphCacheKey",
    "AnimationGraphCacheKeyHashUVE": "PoseGraphCacheKeyHash",
    "ValidateAnimationGraphUVE": "ValidatePoseGraph",
    "EvaluateAnimationGraphUVE": "EvaluatePoseGraph",
    # The navigation pass.
    "NavigationRegion3D": "NavMeshVolume3D",
    "NavigationAgent3D": "NavSeeker3D",
    # Graph elements are nodes, not objects.
    "AnimationGraphObject": "AnimationGraphNode",
    "AnimationGraphObjectKind": "AnimationGraphNodeKind",
    "AnimationGraphObjectState": "AnimationGraphNodeState",
    "AnimationGraphObjects": "AnimationGraphNodes",
    "AnimationGraphObjectId": "AnimationGraphNodeId",
    "PoseGraphObject": "PoseGraphNode",
    "PoseGraphObjectKind": "PoseGraphNodeKind",
    "AnimationGraphObjectUVE": "AnimationGraphNode",
    "AnimationGraphObjectKindUVE": "AnimationGraphNodeKind",
    "AnimationGraphObjectStateUVE": "AnimationGraphNodeState",
    "AnimationGraphObjectsUVE": "AnimationGraphNodes",
    "AnimationGraphObjectIdUVE": "AnimationGraphNodeId",
    "PoseGraphObjectUVE": "PoseGraphNode",
    "PoseGraphObjectKindUVE": "PoseGraphNodeKind",
    # Folder and library renames.
    "CanvasLayer": "Canvas (folder Engine/Runtime/Objects/UI/Expose/uve/objects/canvas)",
    "all_objects_canvas_layer_uve.h": "all_objects_canvas_uve.h",
    "uve_nodes_canvas_layer": "uve_objects_canvas",
    "uve_nodes_3d": "uve_objects_3d",
    # Event vocabulary in the editor chrome.
    "EntityEditorTab::Signals": "EntityEditorTab::Events",
    "EditorRightPanelTab::Signals": "EditorRightPanelTab::Events",
    "EntityEditorTabUVE::Signals": "EntityEditorTab::Events",
    "EditorRightPanelTabUVE::Signals": "EditorRightPanelTab::Events",
    # The ragdoll preset pass: the retired quality preset names, split so this file does not itself spell them.
    "Desk" "topAAA": "High",
    "Mob" "ileBalanced": "Balanced",
    "Mob" "ileFast": "Fast",
}

# Whole families retired at once (GODOT_STYLE_AUDIT.md Finding B). Listing every derived symbol -
# AnimationTreeComponentUVE, AnimationTreeObjectUVE, IsAnimationTreeComponentValidUVE,
# SetAnimationTreeParameterUVE, StepSkeletalAnimationTreeUVE, EvaluateAnimationTreeUVE and thirty
# more - would bury the intent, so these match as an identifier PREFIX instead of a whole word.
# Each stem was checked against the tree before being retired: nothing legitimate begins with it.
RETIRED_STEMS = {
    "AnimationTree": "AnimationGraph",
    "AnimationPlayer": "AnimationSequencer",
    "RigidBody": "Rigid3D",
    "AnimatableBody": "Kinematic",
    # The last of the four (GODOT_STYLE_AUDIT.md Finding B). It never mixed anything: it is the base
    # AnimationSequencer and AnimationGraph share, and it lives on a pure Object with no transform
    # that drives a separate `target`. So it is a driver, not an object - and "mixer" was already the
    # Audio module's word (audio_mixer_group_uve.h), which made the borrowed name doubly wrong. A
    # stem, because the family spans AnimationMixerComponentUVE, AnimationMixerObjectDefinitionUVE,
    # ApplyAnimationMixerBaseUVE and AnimationMixerFromJsonUVE.
    "AnimationMixer": "AnimationDriver",
    # The character-controller script property. "is_on_floor" is the Godot spelling
    # (CharacterBody3D::is_on_floor), and the serializer's alias chain showed this field
    # had earlier been renamed TOWARD that name. It survives only as the read alias the
    # live host still accepts, in the allowlisted file below.
    "is_on_floor": "grounded",
    "isOnFloor": "grounded",
}

# The three legacy-alias tables MUST keep the old strings forever, because a saved document written
# before a rename still has to load. These are the only places a retired name may legitimately
# appear; every one of them is a string literal feeding a load-time alias, never a live type.
ALLOWED_PREFIXES = (
    "Engine/Runtime/Scene/Internal/scene_serializer.cpp",
    "Engine/Runtime/Objects/Core/Internal/variant.cpp",
    "Engine/Runtime/Scene/Internal/objects/scene_object_registry.cpp",
    # The test that proves those aliases work has to name what it is proving.
    "Engine/Runtime/Objects/Core/Tests/Integration/variant_tests.cpp",
    # The live object host keeps `is_on_floor` as a read alias for scripts written against the
    # old name - a second spelling of one property, not a second property. That string is the
    # point of the line, so the file is allowlisted rather than rewritten.
    "Engine/Runtime/Engine/Internal/blueprint_object_host.cpp",
    # ...and the test that proves that alias reads, reports read-only, and is NOT described.
    "Engine/Editor/EditorCore/Blueprint/Testing/Compiler/blueprint_vm_tests.cpp",
    # This tool's own denylist obviously names what it forbids.
    "Engine/Tools/check_engine_vocabulary.py",
)

# Other engines' class names that still occur in the tree. Reported, not enforced - see the module
# docstring for why. Kept here so the count is honest rather than invented at review time.
FOREIGN_CLASS_NAMES = (
    "MeshInstance3D",
    "SpringArm3D",
    "BoneAttachment3D",
    "Marker3D",
    "NavigationRegion3D",
    "NavigationAgent3D",
    "RayCast3D",
    "Occluder3D",
    "Area3D",
    "Skeleton3D",
    "Camera3D",
    "DirectionalLight3D",
    "Viewport",
)


def iter_files(repo_root: Path, extensions):
    for path in repo_root.rglob("*"):
        if not path.is_file() or path.suffix not in extensions:
            continue
        if SKIP_DIRS & set(path.parts):
            continue
        yield path


# Renaming a noun silently breaks the article in front of it: a blanket sed turned "an object"
# into "an node" in 16 places, four of them user-visible editor strings ("Select an node to edit
# it."), and it shipped. The compiler cannot see prose, so the agreement is checked here.
# Two lists, and only these nouns, to keep false positives out ("a UVE", "an hour", "a one-off").
VOWEL_NOUNS = ("object", "output", "input", "asset", "entity", "animation", "area")
CONSONANT_NOUNS = ("node", "clip", "blend", "state", "graph", "skeleton", "bone", "mixer", "driver")
ARTICLE_PATTERNS = (
    [(re.compile(r"\b[Aa]n " + noun + r"\b"), "a " + noun) for noun in CONSONANT_NOUNS]
    + [(re.compile(r"\b[Aa] " + noun + r"\b"), "an " + noun) for noun in VOWEL_NOUNS]
)


def main() -> int:
    repo_root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]

    retired_patterns = {
        name: re.compile(r"(?<![A-Za-z0-9_])" + re.escape(name) + r"(?![A-Za-z0-9_])")
        for name in RETIRED
    }
    # Prefix match on purpose: the stem retires a whole derived family, not one identifier.
    retired_stem_patterns = {
        stem: re.compile(r"(?<![A-Za-z0-9_])" + re.escape(stem)) for stem in RETIRED_STEMS
    }
    foreign_patterns = {
        name: re.compile(r"(?<![A-Za-z0-9_])" + re.escape(name) + r"(?![A-Za-z0-9_])")
        for name in FOREIGN_CLASS_NAMES
    }

    violations = []
    foreign_hits = Counter()
    foreign_files = Counter()

    for path in iter_files(repo_root, SOURCE_EXTENSIONS | BUILD_EXTENSIONS | DOC_EXTENSIONS):
        rel = path.relative_to(repo_root).as_posix()
        if rel == "Engine/Tools/check_engine_vocabulary.py":
            continue  # this file lists the dead names and quotes the bad articles on purpose
        try:
            lines = path.read_text(encoding="utf-8", errors="ignore").splitlines()
        except OSError:
            continue

        allowed = rel.startswith(ALLOWED_PREFIXES)
        for number, line in enumerate(lines, start=1):
            for name, pattern in retired_patterns.items():
                if pattern.search(line) and not allowed:
                    violations.append(
                        f"{rel}:{number}: retired name '{name}' (now {RETIRED[name]}).\n"
                        f"    {line.strip()}\n"
                        f"    Rename it, or - if this is a load-time alias for a saved file - move it\n"
                        f"    into one of the three legacy-alias tables and add that file to\n"
                        f"    ALLOWED_PREFIXES in Engine/Tools/check_engine_vocabulary.py."
                    )
            for stem, pattern in retired_stem_patterns.items():
                if pattern.search(line) and not allowed:
                    violations.append(
                        f"{rel}:{number}: retired name stem '{stem}*' (now {RETIRED_STEMS[stem]}*).\n"
                        f"    {line.strip()}\n"
                        f"    This whole family was renamed; rename this identifier too, or move it\n"
                        f"    into one of the three legacy-alias tables and add that file to\n"
                        f"    ALLOWED_PREFIXES in Engine/Tools/check_engine_vocabulary.py."
                    )
            for pattern, correction in ARTICLE_PATTERNS:
                if pattern.search(line):
                    violations.append(
                        f"{rel}:{number}: article does not agree ({pattern.pattern!r}) - use '{correction}'.\n"
                        f"    {line.strip()}\n"
                        f"    A rename that swaps a noun has to swap its article too; prose and UI\n"
                        f"    strings are not checked by the compiler, so this is."
                    )
            if rel.startswith("Engine/"):
                for name, pattern in foreign_patterns.items():
                    if pattern.search(line):
                        foreign_hits[name] += 1
                        foreign_files[rel] += 1

    for path in iter_files(repo_root, SOURCE_EXTENSIONS | BUILD_EXTENSIONS | DOC_EXTENSIONS | BRAND_EXTENSIONS):
        rel = path.relative_to(repo_root).as_posix()
        if rel == "Engine/Tools/check_engine_vocabulary.py":
            continue
        for pattern, meaning in BRAND_PATTERNS:
            if pattern.search(path.name):
                violations.append(f"{rel}: the file name carries {meaning}.\n    Rename the file to the AfterlightEngine name.")
        try:
            lines = path.read_text(encoding="utf-8", errors="ignore").splitlines()
        except OSError:
            continue
        for number, line in enumerate(lines, start=1):
            for pattern, meaning in BRAND_PATTERNS:
                if pattern.search(line):
                    violations.append(
                        f"{rel}:{number}: {meaning}.\n"
                        f"    {line.strip()}\n"
                        f"    The old names are removed, not aliased: use the AfterlightEngine name."
                    )

    if violations:
        print("engine vocabulary check FAILED:")
        for violation in violations:
            print(f"\n  {violation}")
        return 1

    print("engine vocabulary check passed")
    print(
        f"  {len(RETIRED)} retired names and {len(RETIRED_STEMS)} retired name stems enforced, "
        "0 reintroductions."
    )
    if foreign_hits:
        total = sum(foreign_hits.values())
        print(
            f"  {total} occurrences of {len(foreign_hits)} foreign class names remain "
            f"(reported, not enforced - see GODOT_STYLE_AUDIT.md):"
        )
        for name, count in foreign_hits.most_common(8):
            print(f"    {name:<32} {count}")
        print(f"    ...across {len(foreign_files)} files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
