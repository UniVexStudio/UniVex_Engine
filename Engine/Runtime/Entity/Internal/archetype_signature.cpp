// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "archetype_signature.h"

#include <algorithm>
#include <utility>

namespace AE::Scene::Detail {

ArchetypeSignature::ArchetypeSignature(std::vector<std::type_index> componentTypes)
    : m_sortedTypes(std::move(componentTypes)) {
    std::sort(m_sortedTypes.begin(), m_sortedTypes.end());
}

bool ArchetypeSignature::Contains(std::type_index type) const {
    return std::binary_search(m_sortedTypes.begin(), m_sortedTypes.end(), type);
}

bool ArchetypeSignature::IsSupersetOf(const ArchetypeSignature& other) const {
    return std::includes(m_sortedTypes.begin(), m_sortedTypes.end(),
                         other.m_sortedTypes.begin(), other.m_sortedTypes.end());
}

ArchetypeSignature ArchetypeSignature::With(std::type_index type) const {
    std::vector<std::type_index> types = m_sortedTypes;
    types.push_back(type);
    return ArchetypeSignature(std::move(types));
}

ArchetypeSignature ArchetypeSignature::Without(std::type_index type) const {
    std::vector<std::type_index> types;
    types.reserve(m_sortedTypes.size());
    for (const std::type_index& existingType : m_sortedTypes) {
        if (existingType != type) {
            types.push_back(existingType);
        }
    }
    return ArchetypeSignature(std::move(types));
}

const std::vector<std::type_index>& ArchetypeSignature::GetTypes() const noexcept {
    return m_sortedTypes;
}

} // namespace AE::Scene::Detail
