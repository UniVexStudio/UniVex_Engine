// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_database_builder.h"

#include "animation_clip_asset.h"
#include "animation_sequencer.h"
#include "quaternion.h"
#include "vector3.h"

#include <cmath>
#include <limits>
#include <new>
#include <string_view>
#include <unordered_map>

namespace AE::PoseDrive {

namespace {

constexpr std::size_t kMaximumClips = 65536U;
constexpr float kMinimumForwardLength = 1.0e-4F;

[[nodiscard]] BuildResult Fail(const BuildCode code, std::string message, const std::int32_t clipIndex = -1) {
    BuildResult result;
    result.code = code;
    result.clipIndex = clipIndex;
    result.message = std::move(message);
    return result;
}

[[nodiscard]] std::uint32_t AllowedTagMask(const std::size_t tagCount) noexcept {
    return tagCount >= 32U ? 0xFFFFFFFFU : ((1U << tagCount) - 1U);
}

/// The clip's skeleton resolved against the schema: which rest bone each joint is, and the track each bone follows.
struct ClipRig final {
    std::uint32_t rootBone = 0U;
    std::vector<std::uint32_t> jointBones;
    std::vector<const std::vector<Asset::AnimationAssetSample>*> tracks;
};

[[nodiscard]] bool ResolveRig(const Asset::AnimationClipAsset& clip, const PoseSchema& schema,
                              const CompiledSchema& compiled, ClipRig& out, std::string& problem) {
    std::unordered_map<std::string_view, std::uint32_t> boneByName;
    for (std::uint32_t i = 0U; i < clip.rest.size(); ++i) {
        boneByName.emplace(clip.rest[i].bone, i);
    }
    const auto root = boneByName.find(schema.rootJoint);
    if (root == boneByName.end()) {
        problem = "The clip's skeleton has no joint named \"" + schema.rootJoint + "\".";
        return false;
    }
    out.rootBone = root->second;
    out.jointBones.clear();
    for (const std::string& joint : compiled.joints) {
        const auto found = boneByName.find(joint);
        if (found == boneByName.end()) {
            problem = "The clip's skeleton has no joint named \"" + joint + "\".";
            return false;
        }
        out.jointBones.push_back(found->second);
    }
    out.tracks.assign(clip.rest.size(), nullptr);
    for (const Asset::AnimationAssetBoneTrack& track : clip.bones) {
        const auto found = boneByName.find(track.bone);
        if (found != boneByName.end() && !track.samples.empty()) {
            out.tracks[found->second] = &track.samples;
        }
    }
    return true;
}

/// How many samples a clip gives at `rate`: a looping clip's end is its start, so that sample is not repeated.
[[nodiscard]] std::uint32_t SampleCountFor(const double duration, const float rate, const bool looping) noexcept {
    const double scaled = duration * static_cast<double>(rate);
    if (looping) {
        return static_cast<std::uint32_t>(std::max(1.0, std::round(scaled)));
    }
    return static_cast<std::uint32_t>(std::floor(scaled + 1.0e-4)) + 1U;
}

struct Scale3 final {
    float x = 1.0F;
    float y = 1.0F;
    float z = 1.0F;
};

struct WorldBone final {
    Math::Vector3 position;
    Math::Quaternion rotation;
    Scale3 scale;
};

void PoseSkeleton(const Asset::AnimationClipAsset& clip, const ClipRig& rig, const double time,
                  std::vector<WorldBone>& world) {
    world.resize(clip.rest.size());
    for (std::size_t i = 0U; i < clip.rest.size(); ++i) {
        const Asset::AnimationAssetRestBone& rest = clip.rest[i];
        Math::Vector3 position = rest.position;
        Math::Quaternion rotation = rest.rotation;
        Math::Vector3 scale = rest.scale;
        if (rig.tracks[i] != nullptr) {
            const Core::TransformPose pose = Scene::SampleAnimationTrack(*rig.tracks[i], time);
            position = pose.position;
            rotation = pose.rotation;
            scale = pose.scale;
        }
        if (rest.parent < 0) {
            world[i] = WorldBone{position, rotation, Scale3{scale.x, scale.y, scale.z}};
            continue;
        }
        const WorldBone& parent = world[static_cast<std::size_t>(rest.parent)];
        const Math::Vector3 scaled{position.x * parent.scale.x, position.y * parent.scale.y,
                                   position.z * parent.scale.z};
        const Math::Vector3 offset = Math::RotateVector(parent.rotation, scaled);
        world[i] = WorldBone{Math::Vector3{parent.position.x + offset.x, parent.position.y + offset.y,
                                           parent.position.z + offset.z},
                             Math::Multiply(parent.rotation, rotation),
                             Scale3{parent.scale.x * scale.x, parent.scale.y * scale.y, parent.scale.z * scale.z}};
    }
}

} // namespace

BuildOptions MakeBuildOptions(const PoseDriveConfig& config, const PerformanceTier& tier) {
    BuildOptions options;
    switch (tier.quantization) {
    case FeatureQuantization::Float32:
        options.quantization = Native::Quantization::Float32;
        break;
    case FeatureQuantization::Float16:
        options.quantization = Native::Quantization::Float16;
        break;
    case FeatureQuantization::UInt8:
        options.quantization = Native::Quantization::UInt8;
        break;
    }
    options.maxDimensions = tier.maxFeatureDimensions;
    options.maxSamples = config.database.maxSamples;
    return options;
}

BuildResult BuildPoseDatabase(const PoseSchema& schema, const std::span<const BuildClip> clips,
                              const BuildOptions& options, PoseDatabase& outDatabase) {
    if (!Native::IsAvailable()) {
        return Fail(BuildCode::Unavailable, "The Rust core is not part of this build.");
    }
    CompiledSchema compiled;
    if (const SchemaResult result = CompilePoseSchema(schema, compiled); !result.IsValid()) {
        return Fail(BuildCode::InvalidSchema, result.field + ": " + result.message);
    }
    if (compiled.dimensions > options.maxDimensions) {
        return Fail(BuildCode::TooManyDimensions, "The schema has " + std::to_string(compiled.dimensions) +
                                                      " dimensions; this tier allows " +
                                                      std::to_string(options.maxDimensions) + ".");
    }
    if (clips.empty()) {
        return Fail(BuildCode::NoClips, "There are no clips to build from.");
    }
    if (clips.size() > kMaximumClips) {
        return Fail(BuildCode::TooManyClips, "There are more clips than a database can hold.");
    }

    const std::uint32_t dims = compiled.dimensions;
    const std::uint32_t allowedTags = AllowedTagMask(schema.tags.size());
    std::vector<float> features;
    std::vector<std::uint32_t> sampleClip;
    std::vector<float> sampleTime;
    std::vector<std::uint32_t> sampleTags;
    std::vector<DatabaseClip> databaseClips;
    std::uint32_t dropped = 0U;
    std::vector<WorldBone> world;

    try {
        for (std::size_t clipIndex = 0U; clipIndex < clips.size(); ++clipIndex) {
            const BuildClip& entry = clips[clipIndex];
            const std::int32_t index = static_cast<std::int32_t>(clipIndex);
            if (entry.clip == nullptr || !Asset::IsAnimationClipAssetValid(*entry.clip) || entry.clip->clipId.empty()) {
                return Fail(BuildCode::InvalidClip, "The clip is missing, invalid or has no id.", index);
            }
            const Asset::AnimationClipAsset& clip = *entry.clip;
            if (!clip.IsSkeletal() || clip.rest.empty()) {
                return Fail(BuildCode::InvalidClip, "The clip has no skeleton tracks or no rest pose.", index);
            }
            if (options.requireConformed && !clip.conformed) {
                return Fail(BuildCode::ClipNotConformed, "The clip is not conformed to the Humanoid.", index);
            }
            if ((entry.tags & ~allowedTags) != 0U) {
                return Fail(BuildCode::InvalidTags, "The clip carries a tag the schema does not have.", index);
            }
            for (const TagRange& range : entry.ranges) {
                if ((range.tags & ~allowedTags) != 0U || !std::isfinite(range.startSeconds) ||
                    !std::isfinite(range.endSeconds) || range.endSeconds < range.startSeconds) {
                    return Fail(BuildCode::InvalidTags, "A tag range is malformed or uses a tag the schema does not have.",
                                index);
                }
            }
            ClipRig rig;
            std::string problem;
            if (!ResolveRig(clip, schema, compiled, rig, problem)) {
                return Fail(BuildCode::MissingJoint, problem, index);
            }

            const std::uint32_t count = SampleCountFor(clip.durationSeconds, schema.sampleRate, entry.looping);
            if (static_cast<std::uint64_t>(sampleClip.size()) + count > options.maxSamples) {
                return Fail(BuildCode::TooManySamples, "The database would hold more than " +
                                                            std::to_string(options.maxSamples) + " samples.", index);
            }

            std::vector<float> rootPosition;
            std::vector<float> rootForward;
            std::vector<float> jointPosition;
            rootPosition.reserve(static_cast<std::size_t>(count) * 3U);
            rootForward.reserve(static_cast<std::size_t>(count) * 2U);
            jointPosition.reserve(static_cast<std::size_t>(count) * rig.jointBones.size() * 3U);
            float lastX = 0.0F;
            float lastZ = 1.0F;
            for (std::uint32_t i = 0U; i < count; ++i) {
                const double time = static_cast<double>(i) / static_cast<double>(schema.sampleRate);
                PoseSkeleton(clip, rig, time, world);
                const WorldBone& root = world[rig.rootBone];
                const Math::Vector3 facing = Math::RotateVector(root.rotation, schema.forwardAxis);
                if (!Math::IsFinite(root.position) || !Math::IsFinite(facing)) {
                    return Fail(BuildCode::InvalidClip, "The clip poses the root at a non-finite value.", index);
                }
                const float length = std::sqrt(facing.x * facing.x + facing.z * facing.z);
                if (length >= kMinimumForwardLength) {
                    lastX = facing.x / length;
                    lastZ = facing.z / length;
                }
                rootPosition.insert(rootPosition.end(), {root.position.x, root.position.y, root.position.z});
                rootForward.insert(rootForward.end(), {lastX, lastZ});
                for (const std::uint32_t bone : rig.jointBones) {
                    const Math::Vector3& at = world[bone].position;
                    jointPosition.insert(jointPosition.end(), {at.x, at.y, at.z});
                }
            }

            Native::ClipSamples view;
            view.sampleCount = count;
            view.jointCount = static_cast<std::uint32_t>(rig.jointBones.size());
            view.looping = entry.looping;
            view.rootPosition = rootPosition;
            view.rootForward = rootForward;
            view.jointPosition = jointPosition;
            Native::ExtractedRows rows;
            if (const Native::Status status = Native::ExtractClip(compiled.blocks, view, schema.sampleRate, rows);
                status != Native::Status::Ok) {
                return Fail(BuildCode::NativeFailure,
                            std::string("Feature extraction failed: ") + Native::StatusName(status) + ".", index);
            }

            for (std::uint32_t i = 0U; i < count; ++i) {
                if (rows.valid[i] == 0U) {
                    ++dropped;
                    continue;
                }
                const float time = static_cast<float>(static_cast<double>(i) / static_cast<double>(schema.sampleRate));
                std::uint32_t tags = entry.tags;
                for (const TagRange& range : entry.ranges) {
                    if (time >= range.startSeconds && time <= range.endSeconds) {
                        tags |= range.tags;
                    }
                }
                const auto row = rows.features.begin() + static_cast<std::ptrdiff_t>(i) * dims;
                features.insert(features.end(), row, row + dims);
                sampleClip.push_back(static_cast<std::uint32_t>(clipIndex));
                sampleTime.push_back(time);
                sampleTags.push_back(tags);
            }
            databaseClips.push_back(DatabaseClip{clip.clipId, entry.looping});
        }

        if (sampleClip.empty()) {
            return Fail(BuildCode::NoUsableSamples, "No sample of any clip has every feature offset inside its clip.");
        }

        std::vector<float> weights;
        weights.reserve(dims);
        for (const FeatureBlock& block : compiled.blocks) {
            weights.insert(weights.end(), ChannelKindDimensions(block.kind), block.weight);
        }

        const std::string metadata = MakeDatabaseMetadata(schema, databaseClips);
        const std::span<const std::byte> metadataBytes(reinterpret_cast<const std::byte*>(metadata.data()),
                                                       metadata.size());
        const std::uint32_t sampleCount = static_cast<std::uint32_t>(sampleClip.size());
        std::uint64_t imageBytes = 0U;
        if (const Native::Status status =
                Native::ImageSize(dims, options.quantization, sampleCount, metadata.size(), imageBytes);
            status != Native::Status::Ok) {
            return Fail(BuildCode::NativeFailure, std::string("Sizing the database failed: ") + Native::StatusName(status) + ".");
        }
        std::vector<std::byte> image(static_cast<std::size_t>(imageBytes));
        Native::ImageInput input;
        input.dimensions = dims;
        input.quantization = options.quantization;
        input.clipCount = static_cast<std::uint32_t>(databaseClips.size());
        input.sampleRate = schema.sampleRate;
        input.layoutHash = compiled.layoutHash;
        input.features = features;
        input.weights = weights;
        input.sampleClip = sampleClip;
        input.sampleTime = sampleTime;
        input.sampleTags = sampleTags;
        input.metadata = metadataBytes;
        std::uint64_t written = 0U;
        if (const Native::Status status = Native::BuildImage(input, image, written); status != Native::Status::Ok) {
            return Fail(BuildCode::NativeFailure, std::string("Writing the database failed: ") + Native::StatusName(status) + ".");
        }
        image.resize(static_cast<std::size_t>(written));

        PoseDatabase database;
        if (const DatabaseResult loaded = PoseDatabase::FromImage(image, database); !loaded.IsOk()) {
            return Fail(BuildCode::InvalidImage, "The built database failed its own check: " + loaded.message);
        }
        outDatabase = std::move(database);
        BuildResult result;
        result.code = BuildCode::Ok;
        result.samples = sampleCount;
        result.droppedSamples = dropped;
        return result;
    } catch (const std::bad_alloc&) {
        return Fail(BuildCode::NativeFailure, "There is not enough memory to build the database.");
    }
}

} // namespace AE::PoseDrive
