// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "vector3.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// A pose schema says WHAT a pose database stores for each sample: which joints, which motion quantities and which
// trajectory points, how much each counts, and which tags a sample may carry. It is a data file; nothing about
// bones, animations or movement kinds is written in code. A database is built from a schema and stays tied to it
// (the layout hash), so a query built from the same schema is comparable with every row.
//
// Joint names are looked up in each clip's own rest skeleton when a database is built, so a schema works for any
// skeleton that has those joints; the engine's Humanoid is the one the shipped content uses.

enum class ChannelKind : std::uint8_t {
    /// A joint's position relative to the root, in the root's frame (3 values).
    JointPosition = 0,
    /// A joint's velocity in the root's frame, metres per second (3 values).
    JointVelocity,
    /// The root's velocity in its own frame, metres per second (3 values).
    RootVelocity,
    /// Where the root is on the ground at an offset in time, in the current root frame (2 values).
    TrajectoryPosition,
    /// Which way the root faces at an offset in time, in the current root frame (2 values).
    TrajectoryFacing,
};

inline constexpr std::uint32_t kSchemaVersion = 1U;
inline constexpr std::size_t kMaximumChannels = 64U;
inline constexpr std::size_t kMaximumOffsetsPerChannel = 16U;
inline constexpr std::size_t kMaximumTags = 32U;
inline constexpr std::size_t kMaximumSchemaFileBytes = 256U * 1024U;
inline constexpr std::size_t kMaximumNameBytes = 128U;
inline constexpr std::uint32_t kMaximumFeatureDimensions = 256U;
inline constexpr float kMaximumChannelWeight = 100.0F;
inline constexpr float kMaximumOffsetSeconds = 10.0F;
inline constexpr float kMinimumSampleRate = 1.0F;
inline constexpr float kMaximumSampleRate = 240.0F;

struct FeatureChannel final {
    std::string id;
    ChannelKind kind = ChannelKind::JointPosition;
    /// The joint a JointPosition / JointVelocity channel reads. Empty for the other kinds.
    std::string joint;
    /// When to read it, in seconds from the sample (negative is the past). One block is made per offset.
    std::vector<float> offsetsSeconds{0.0F};
    /// How much this channel counts in a distance, relative to the others.
    float weight = 1.0F;

    [[nodiscard]] bool operator==(const FeatureChannel&) const noexcept = default;
};

struct PoseSchema final {
    std::uint32_t schemaVersion = kSchemaVersion;
    std::string id;
    /// Samples per second the database is built at.
    float sampleRate = 30.0F;
    /// The joint the character's ground position and facing are taken from.
    std::string rootJoint;
    /// The root joint's own axis that points where the character faces (normalized on load).
    Math::Vector3 forwardAxis{0.0F, 0.0F, 1.0F};
    /// Names of the tags a sample may carry; a sample's tag mask has bit `i` set for `tags[i]`.
    std::vector<std::string> tags;
    std::vector<FeatureChannel> channels;

    [[nodiscard]] bool operator==(const PoseSchema&) const noexcept = default;
};

enum class SchemaCode : std::uint8_t {
    Valid = 0,
    FileNotFound,
    FileTooLarge,
    ParseError,
    UnsupportedSchema,
    MissingField,
    WrongType,
    OutOfRange,
    UnknownField,
    InvalidIdentifier,
    DuplicateName,
    OffsetNotOnSamplePeriod,
    TooManyDimensions,
};

struct SchemaResult final {
    SchemaCode code = SchemaCode::ParseError;
    /// Where the problem is, for example "channels[2].offsets". Empty when valid.
    std::string field;
    std::string message;

    [[nodiscard]] bool IsValid() const noexcept {
        return code == SchemaCode::Valid;
    }
};

/// One quantity read at one sample offset: a schema channel expanded for a concrete sample rate.
struct FeatureBlock final {
    ChannelKind kind = ChannelKind::JointPosition;
    /// Index into `CompiledSchema::joints` for joint channels; 0 otherwise.
    std::uint32_t jointIndex = 0U;
    std::int32_t offsetSamples = 0;
    float weight = 1.0F;

    [[nodiscard]] bool operator==(const FeatureBlock&) const noexcept = default;
};

/// A schema resolved to what extraction needs. Built by `CompilePoseSchema`.
struct CompiledSchema final {
    /// The joints the channels read, each once, in order of first use.
    std::vector<std::string> joints;
    std::vector<FeatureBlock> blocks;
    /// The length of one feature row.
    std::uint32_t dimensions = 0U;
    /// A hash of everything that decides what a row means (rate, root, axis, joints, blocks). Two databases or a
    /// query and a database are comparable only when it matches.
    std::uint64_t layoutHash = 0U;
};

/// The number of values a channel of this kind produces per offset.
[[nodiscard]] std::uint32_t ChannelKindDimensions(ChannelKind kind) noexcept;
[[nodiscard]] std::string_view ChannelKindName(ChannelKind kind) noexcept;
/// Whether the kind names a joint.
[[nodiscard]] bool ChannelKindUsesJoint(ChannelKind kind) noexcept;

/// Checks a schema built in code with the same rules the parser applies.
[[nodiscard]] SchemaResult ValidatePoseSchema(const PoseSchema& schema);

/// Parses and validates JSON text. `outSchema` is written only on success; unknown fields are refused.
[[nodiscard]] SchemaResult ParsePoseSchema(std::string_view jsonText, PoseSchema& outSchema);
[[nodiscard]] SchemaResult LoadPoseSchema(const std::filesystem::path& path, PoseSchema& outSchema);

/// The JSON text `ParsePoseSchema` reads back into an equal schema. Used to keep the schema inside a built database.
[[nodiscard]] std::string SerializePoseSchema(const PoseSchema& schema);

/// Validates `schema` and expands it. `outCompiled` is written only on success.
[[nodiscard]] SchemaResult CompilePoseSchema(const PoseSchema& schema, CompiledSchema& outCompiled);

} // namespace AE::PoseDrive
