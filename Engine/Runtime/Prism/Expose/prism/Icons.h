// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// PRISM - procedural vector icon set (drawn with the Canvas, tinted by any colour).
#pragma once
#include "Canvas.h"
#include <cstdint>
#include <vector>

namespace prism {

enum class Icon : uint8_t {
  None, TriRight, TriDown, ChevronRight, ChevronDown, ChevronUp, ChevronLeft,
  Close, Plus, Minus, Check, Search, Eye, EyeOff, Lock, Unlock,
  Cube, Sphere, Cylinder, Cone, Plane, Light, Camera, Folder, FolderOpen, File,
  Play, Pause, Stop, Undo, Redo, Move, Rotate, Scale, Select, Grid, Save, Open,
  Settings, Trash, Copy, Paste, Info, Warning, Error, Filter, Layers, Dots, Refresh,
  Magnet, Terminal, Frame, Globe, Wireframe, Shaded, Dot, Script, Material, Duplicate,
  // graph / blueprint kinds
  Blueprint, EventGraph, WidgetGraph, AnimGraph, StateGraph, BehaviorGraph, VfxGraph, AudioGraph,
  // blueprint toolbar
  Compile, Browse, Properties,
  // per-node glyphs (blueprint node title tiles)
  NodeFunction, NodeMath, NodeCompare, NodeLogic, NodeVector, NodeRandom, NodeLerp, NodeClamp,
  NodeBranch, NodeSequence, NodeLoop, NodeClock, NodeTimer, NodeHourglass, NodeText, NodeGate, NodeCast,
  NodeDamage, NodeLaunch, NodeSound, NodeInput, NodeSpawn, NodeOverlap, NodeImpact, NodeFlag, NodeTick, NodeStop,
  NodeToggle, NodeClip, NodeBlendSpace, NodeBlend, NodeBone, NodeSlot, NodeOutput, NodeEntry, NodeTransition,
  NodeSelector, NodeChain, NodeDecorator, NodeMoveTo, NodeAttack, NodeRoute, NodeEmitter, NodeGravity, NodeNoise,
  NodeGradient, NodeScale, NodeSprite, NodeWave, NodeEnvelope, NodeFilter, NodeEcho, NodeMixer, NodeSlider,
  NodePalette, NodeTexture, NodeFresnel,
  // timeline transport and keys
  SkipStart, SkipEnd, StepBack, StepForward, Key, Curve,
  // one glyph per concept: assets, objects, panels, animation nodes and parameters
  AnimClip, AnimMontage, AnimLibrary, MontageLibrary, AnimSequencer, MontageSequencer, AnimTree, AnimClipNode,
  LayeredBlend, TwoBoneIK, LookAt, ModifyBone, OneShot, TimeScale, TimeSeek, AnimSelect, BlendByBool,
  StateMachine, AnimEvent, DopeSheet, BoneTrack, ParamFloat, ParamBool, ParamTrigger, ParamVector, Fire,
  PreviewPose, Components, OutputLog, CompileResults, FindResults, DiffView, Profiler, LayoutFull,
  LayoutViewport, MontageSections, AssetBrowser, PreviewCharacter, Collider, Rigid3D, Static3D,
  MeshInstance, Skeleton, BoneAttachment, Object3D, Marker, Environment, DirectionalLight, Projection,
  Prefab, Bundle, Model, Shader, EntityAsset, MeshAsset, SceneAsset,
  AdditivePose, TransformTrack, ProfTimeline, ProfSpans, ProfFrame, ProfCounters, ProfBreadcrumbs, BlueprintClass,
};

// Draws `icon` centred in `box`, scaled so a 16x16 design grid fits the shorter side.
void drawIcon(Canvas& c, Icon icon, Rect box, Color color, float stroke = 1.3f);
// The PRISM mark: a faceted prism.
void drawLogo(Canvas& c, Rect box);

// The product's own mark, from an image the host supplies (straight-alpha ARGB, row-major). Window
// chrome shows it in the title tab when one is set and the window names no icon of its own.
void setBrandMark(std::vector<uint32_t> argb, int w, int h);
bool hasBrandMark();
// Draws the brand mark scaled into `box`; nothing when none is set.
void drawBrandMark(Canvas& c, Rect box);
void drawBrandMark(Canvas& c, Rect box, float alpha);

} // namespace prism
