// Copyright (c) 2026 UniVex Studios. All Rights Reserved.
//
// The question the Viewport panel asks before it supplies a light of its own: does the document
// light itself? It is answered by the light system's own extraction, never by a second opinion -
// a light the renderer drops must not switch the fallback off, or the panel goes black on account
// of a light that lights nothing.
//
// Its own translation unit, and deliberately free of any OpenGL: this is pure scene logic that a
// test can hold without a renderer, a UI or a window.
#include "integration/editor_mesh_layer.h"

#include <cstddef>

#include "editor_internal_entity_component.h"
#include "visibility_component.h"
#include "directional_light_3d.h"
#include "light_3d.h"
#include "light_system.h"

namespace univex::integration {

bool HasContributingSceneLight(AE::Scene::IEntityManager& entityManager) {
    // The light system's own extraction, not a second opinion about what a light is: whatever it
    // drops here is exactly what the renderer will drop, so the panel cannot go dark on account of
    // a light that lights nothing.
    const AE::Render::LightSystem lightSystem;
    const AE::Render::LightList lights = lightSystem.ExtractActiveLights(entityManager);
    for (std::size_t index = 0U; index < lights.Size(); ++index) {
        const AE::Render::LightData& light = lights[index];
        if (light.isEditorInternal) {
            continue;
        }
        // Intensity alone is not enough: a light whose colour is black adds nothing however loud
        // its energy setting is.
        if (light.intensity <= 0.0F ||
            AE::Scene::Light3D::ComputeRec709Luminance(light.color) <= 0.0F) {
            continue;
        }
        return true;
    }
    return false;
}

bool HasContributingDirectionalLight(AE::Scene::IEntityManager& entityManager) {
    bool contributing = false;
    entityManager.ForEach<AE::Scene::WorldTransformComponent,
                             AE::Scene::DirectionalLight3DComponent,
                             AE::Scene::LightEmitterComponent>(
        [&contributing, &entityManager](const AE::Scene::Entity entity,
                                        const AE::Scene::WorldTransformComponent&,
                                        const AE::Scene::DirectionalLight3DComponent& directional,
                                        const AE::Scene::LightEmitterComponent& emitter) {
            if (contributing) {
                return;
            }
            if (entityManager.HasComponent<AE::Scene::VisibilityComponent>(entity)) {
                const AE::Scene::VisibilityComponent& visibility =
                    entityManager.GetComponent<AE::Scene::VisibilityComponent>(entity);
                if (!visibility.visible || !visibility.visibleInHierarchy) {
                    return;
                }
            }
            // The light system's own conditions, in its order: everything it would reject here is
            // a sun that lights nothing, and a sun that lights nothing must not silence the
            // preview sun in its favour.
            if (entityManager.HasComponent<AE::Scene::EditorInternalEntityComponent>(entity) ||
                !AE::Scene::IsDirectionalLight3DComponentValid(directional) ||
                !AE::Scene::IsLightEmitterComponentValid(emitter) || emitter.cullMask == 0U ||
                emitter.energy <= 0.0F ||
                AE::Scene::Light3D::ComputeRec709Luminance(emitter.color) <= 0.0F) {
                return;
            }
            contributing = true;
        });
    return contributing;
}

bool HasAuthoredDirectionalLightNode(AE::Scene::IEntityManager& entityManager) {
    bool authored = false;
    entityManager.ForEach<AE::Scene::WorldTransformComponent,
                             AE::Scene::DirectionalLight3DComponent,
                             AE::Scene::LightEmitterComponent>(
        [&authored, &entityManager](const AE::Scene::Entity entity,
                                    const AE::Scene::WorldTransformComponent&,
                                    const AE::Scene::DirectionalLight3DComponent& directional,
                                    const AE::Scene::LightEmitterComponent& emitter) {
            if (authored) {
                return;
            }
            if (entityManager.HasComponent<AE::Scene::EditorInternalEntityComponent>(entity) ||
                !AE::Scene::IsDirectionalLight3DComponentValid(directional) ||
                !AE::Scene::IsLightEmitterComponentValid(emitter)) {
                return;
            }
            authored = true;
        });
    return authored;
}

} // namespace univex::integration
