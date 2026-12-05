// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "animation_external_node.h"

#include <algorithm>

namespace AE::Scene {

bool AnimationExternalNodeRegistry::Register(std::shared_ptr<const IAnimationExternalNodeType> type) {
    if (type == nullptr || type->TypeName().empty()) {
        return false;
    }
    std::lock_guard lock(m_mutex);
    return m_types.emplace(std::string{type->TypeName()}, std::move(type)).second;
}

bool AnimationExternalNodeRegistry::Unregister(const std::string_view typeName) {
    std::lock_guard lock(m_mutex);
    return m_types.erase(std::string{typeName}) > 0U;
}

std::shared_ptr<const IAnimationExternalNodeType> AnimationExternalNodeRegistry::Find(const std::string_view typeName) const {
    std::lock_guard lock(m_mutex);
    const auto found = m_types.find(std::string{typeName});
    return found == m_types.end() ? nullptr : found->second;
}

std::size_t AnimationExternalNodeRegistry::Count() const {
    std::lock_guard lock(m_mutex);
    return m_types.size();
}

AnimationExternalNodeRegistry& AnimationExternalNodes() {
    static AnimationExternalNodeRegistry registry;
    return registry;
}

std::string ValidateAnimationExternalNode(const AnimationGraphNode& node) {
    if (node.kind != AnimationGraphNodeKind::External) {
        return {};
    }
    const std::shared_ptr<const IAnimationExternalNodeType> type = AnimationExternalNodes().Find(node.externalType);
    return type == nullptr ? std::string{} : type->Validate(node);
}

std::string ExplainAnimationExternalNode(const AnimationGraphComponent& tree, const std::uint32_t nodeId) {
    for (std::size_t index = 0U; index < tree.nodes.size() && index < tree.nodeStates.size(); ++index) {
        if (tree.nodes[index].id != nodeId || tree.nodes[index].kind != AnimationGraphNodeKind::External) {
            continue;
        }
        const auto* instance = dynamic_cast<const IAnimationExternalNodeInstance*>(tree.nodeStates[index].external.Get());
        return instance == nullptr ? std::string{} : instance->Explain();
    }
    return {};
}

} // namespace AE::Scene
