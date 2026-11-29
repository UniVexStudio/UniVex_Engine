// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <type_traits>
#include <utility>

namespace AE::Utilities {

/// `ScopeGuard` runs a callable at scope exit unless dismissed: the C++ spelling of
/// try/finally for the dozen early-return cleanups (unlock, rollback, restore) that otherwise
/// get retyped before every return. Move-only; moving dismisses the source, so exactly one
/// guard ever fires.
///
/// The callable runs from the destructor: it must not throw (a throwing destructor during stack
/// unwinding terminates). Prefer the `AE_DEFER` macro, which names the guard for you.
template <typename TFunc>
class ScopeGuard final {
public:
    explicit ScopeGuard(TFunc onExit) noexcept(std::is_nothrow_move_constructible_v<TFunc>)
        : m_onExit(std::move(onExit)) {}

    ~ScopeGuard() noexcept {
        if (m_armed) {
            m_onExit();
        }
    }

    ScopeGuard(const ScopeGuard&) = delete;
    ScopeGuard& operator=(const ScopeGuard&) = delete;

    ScopeGuard(ScopeGuard&& other) noexcept(std::is_nothrow_move_constructible_v<TFunc>)
        : m_onExit(std::move(other.m_onExit)), m_armed(other.m_armed) {
        other.m_armed = false;
    }

    ScopeGuard& operator=(ScopeGuard&&) = delete;

    /// Disarms the guard: scope exit runs nothing.
    void Dismiss() noexcept { m_armed = false; }

private:
    TFunc m_onExit;
    bool m_armed = true;
};

} // namespace AE::Utilities

#define AE_SCOPE_GUARD_CONCATAE(a, b) a##b
#define AE_SCOPE_GUARD_NAMEAE(a, b) AE_SCOPE_GUARD_CONCATAE(a, b)

/// `AE_DEFER(statement...)` — runs the statements at scope exit:
/// `AE_DEFER( المللی... )`. The capture is by reference; names stay hygienic via `__LINE__`.
#define AE_DEFER(...)                                                                                \
    ::AE::Utilities::ScopeGuard AE_SCOPE_GUARD_NAMEAE(scopeGuardLine, __LINE__) { [&] { \
        __VA_ARGS__;                                                                               \
    } }
