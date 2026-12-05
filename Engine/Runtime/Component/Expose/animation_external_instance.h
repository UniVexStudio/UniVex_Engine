// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <memory>
#include <utility>

namespace AE::Scene {

/// What an External graph node keeps between steps: whatever its type needs (a search's last decision, a cache). The
/// graph stores it as an opaque object next to the node's other state and never looks inside; only the type that made
/// it does (see animation_external_node.h).
class IAnimationExternalInstance {
public:
    virtual ~IAnimationExternalInstance() = default;
    /// An independent copy, so copying a graph component does not make two graphs share one search's memory.
    [[nodiscard]] virtual std::unique_ptr<IAnimationExternalInstance> Clone() const = 0;
};

/// A copyable owner of an external node instance. Copies clone; two handles are equal when both are empty or both
/// point at the same instance.
class AnimationExternalInstanceHandle final {
public:
    AnimationExternalInstanceHandle() = default;
    explicit AnimationExternalInstanceHandle(std::unique_ptr<IAnimationExternalInstance> instance) noexcept
        : m_instance(std::move(instance)) {}
    AnimationExternalInstanceHandle(const AnimationExternalInstanceHandle& other)
        : m_instance(other.m_instance ? other.m_instance->Clone() : nullptr) {}
    AnimationExternalInstanceHandle& operator=(const AnimationExternalInstanceHandle& other) {
        if (this != &other) {
            m_instance = other.m_instance ? other.m_instance->Clone() : nullptr;
        }
        return *this;
    }
    AnimationExternalInstanceHandle(AnimationExternalInstanceHandle&&) noexcept = default;
    AnimationExternalInstanceHandle& operator=(AnimationExternalInstanceHandle&&) noexcept = default;

    [[nodiscard]] IAnimationExternalInstance* Get() const noexcept {
        return m_instance.get();
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return m_instance == nullptr;
    }
    void Reset() noexcept {
        m_instance.reset();
    }
    [[nodiscard]] bool operator==(const AnimationExternalInstanceHandle& other) const noexcept {
        return m_instance.get() == other.m_instance.get();
    }

private:
    std::unique_ptr<IAnimationExternalInstance> m_instance;
};

} // namespace AE::Scene
