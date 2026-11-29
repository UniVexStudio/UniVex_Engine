// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

namespace AE::Pack {

/// Spaces per nesting level in the JSON files the launcher tools write (project registry, launcher
/// settings, starter scenes, engine manifests). These files are meant to be readable and diffable.
inline constexpr int kPackJsonIndent = 2;

} // namespace AE::Pack
