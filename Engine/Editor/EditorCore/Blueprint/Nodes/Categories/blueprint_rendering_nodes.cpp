// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "blueprint_rendering_nodes.h"

#include "blueprint_node_builder.h"

namespace AE::Blueprint::Nodes {

void RegisterRenderingBlueprintNodes(std::vector<Asset::BlueprintNodeType>& out) {
    using T = BlueprintNodeBuilder::T;
    using Pin = BlueprintNodeBuilder::Pin;
    BlueprintNodeBuilder b{out};

    // Light & FOV
    b.Action("set_light_intensity", "Set Light Intensity", "Rendering", {Pin{"Intensity", T::Float, "1.0"}}, "intensity = {1}", "brightness energy");
    b.Pure("get_light_intensity", "Get Light Intensity", "Rendering", {}, {Pin{"Intensity", T::Float, ""}}, {"intensity"});
    b.Action("set_light_color", "Set Light Color", "Rendering", {Pin{"Color", T::Vector, "1,1,1"}}, "light_color = {1}", "colour tint");
    b.Action("set_field_of_view", "Set Field Of View", "Rendering", {Pin{"Degrees", T::Float, "60.0"}}, "fov = {1}", "zoom camera fov");
    b.Pure("get_field_of_view", "Get Field Of View", "Rendering", {}, {Pin{"Degrees", T::Float, ""}}, {"fov"}, "zoom camera fov");

    // Particle effects & Camera view
    b.Action("set_particles_active", "Set Particles Active", "Effects", {Pin{"Active", T::Bool, "true"}}, "particles.set_active({1})",
             "emitter vfx activate deactivate", "Starts or stops its Particle Emitter");
    b.Action("burst_particles", "Burst Particles", "Effects", {Pin{"Count", T::Int, "30"}}, "particles.burst({1})", "emitter vfx explosion spawn",
             "Lets out so many particles at once, on top of its rate");

    // Visual effects (.aefx files) started by hand; each start answers an id the later nodes name it by.
    b.ValuedAction("spawn_effect_at_location", "Spawn Effect At Location", "Effects",
                   {Pin{"Effect", T::String, "Effects/Spark.aefx"}, Pin{"Location", T::Vector, "0,0,0"}, Pin{"Rotation", T::Vector, "0,0,0"}},
                   {Pin{"Effect Id", T::Int, ""}}, {"effect.spawn({1}, {2}, {3})"}, "vfx fx particles spawn play hit spark explosion",
                   "Starts a visual effect at a place and answers its id (0 when it cannot start). A looping effect plays until it is stopped");
    b.ValuedAction("spawn_effect_attached", "Spawn Effect Attached", "Effects",
                   {Pin{"Effect", T::String, "Effects/Spark.aefx"}, Pin{"Object", T::Object, ""}, Pin{"Bone", T::String, ""},
                    Pin{"Offset", T::Vector, "0,0,0"}, Pin{"Rotation", T::Vector, "0,0,0"}, Pin{"Follow", T::Bool, "true"}},
                   {Pin{"Effect Id", T::Int, ""}}, {"effect.spawn_attached({1}, {2}, {3}, {4}, {5}, {6})"},
                   "vfx fx particles attach socket bone muzzle flash trail",
                   "Starts a visual effect on an object, or on one of its bones when a bone is named. The offset is in metres and turns with it; Follow keeps it moving with it");
    b.Action("stop_effect", "Stop Effect", "Effects", {Pin{"Effect Id", T::Int, "0"}}, "effect.stop({1})", "vfx fx particles end finish fade",
             "Stops it emitting; what is already in the air finishes");
    b.Action("kill_effect", "Kill Effect", "Effects", {Pin{"Effect Id", T::Int, "0"}}, "effect.kill({1})", "vfx fx particles remove destroy now",
             "Removes it at once, with everything it had in the air");
    b.Pure("is_effect_playing", "Is Effect Playing", "Effects", {Pin{"Effect Id", T::Int, "0"}}, {Pin{"Playing", T::Bool, ""}},
           {"effect.is_playing({0})"}, "vfx fx particles alive", "False once it has ended (an old id never reaches another effect)");
    b.Action("set_effect_float", "Set Effect Number", "Effects",
             {Pin{"Effect Id", T::Int, "0"}, Pin{"Name", T::String, ""}, Pin{"Value", T::Float, "1.0"}}, "effect.set_float({1}, {2}, {3})",
             "vfx fx parameter user variable", "Sets one of the effect's own parameters by its name");
    b.Action("set_effect_vector", "Set Effect Vector", "Effects",
             {Pin{"Effect Id", T::Int, "0"}, Pin{"Name", T::String, ""}, Pin{"Value", T::Vector, "0,0,0"}}, "effect.set_vec3({1}, {2}, {3})",
             "vfx fx parameter user variable direction", "Sets one of the effect's own parameters by its name");
    b.Action("set_effect_color", "Set Effect Color", "Effects",
             {Pin{"Effect Id", T::Int, "0"}, Pin{"Name", T::String, ""}, Pin{"Color", T::Vector, "1,1,1"}}, "effect.set_color({1}, {2}, {3})",
             "vfx fx parameter user variable colour tint", "Sets one of the effect's own colour parameters (red, green, blue 0 to 1)");

    b.Action("set_active_camera", "Set View Target", "Camera", {Pin{"Camera", T::Object, ""}}, "camera.activate({1})",
             "camera switch view target blend", "Makes that camera the view");
    b.Action("camera_shake", "Camera Shake", "Camera", {Pin{"Strength", T::Float, "0.2"}, Pin{"Seconds", T::Float, "0.4"}}, "camera.shake({1}, {2})",
             "shake impact explosion hit", "Shakes the view, fading out");
    b.Pure("get_camera_forward", "Get Camera Forward", "Camera", {}, {Pin{"Forward", T::Vector, ""}}, {"camera.forward()"}, "view direction aim");
    b.Pure("get_camera_location", "Get Camera Location", "Camera", {}, {Pin{"Location", T::Vector, ""}}, {"camera.location()"}, "view position eye");

    // Surface material overrides
    b.Action("set_material", "Set Material", "Rendering|Material", {Pin{"Material", T::String, "Materials/Red.aemat"}}, "render.set_material({1})",
             "material swap override change", "Draws every surface with that material (empty: its own again)");
    b.Action("set_transparency", "Set Transparency", "Rendering|Material", {Pin{"Transparency", T::Float, "0.5"}}, "render.set_transparency({1})",
             "fade opacity alpha see through", "0 solid, 1 invisible");
}

} // namespace AE::Blueprint::Nodes
