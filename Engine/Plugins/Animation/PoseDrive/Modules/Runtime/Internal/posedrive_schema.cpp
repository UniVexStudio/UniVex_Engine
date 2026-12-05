// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_schema.h"

#include "posedrive_json.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace AE::PoseDrive {
namespace {

[[nodiscard]] SchemaResult Fail(SchemaCode code, std::string field, std::string message) {
    return SchemaResult{code, std::move(field), std::move(message)};
}

[[nodiscard]] SchemaResult Ok() {
    return SchemaResult{SchemaCode::Valid, {}, {}};
}

[[nodiscard]] SchemaResult FromJson(const Json::Status& status) {
    if (!status) {
        return Ok();
    }
    switch (status->kind) {
    case Json::ErrorKind::Missing:
        return Fail(SchemaCode::MissingField, status->field, status->message);
    case Json::ErrorKind::OutOfRange:
        return Fail(SchemaCode::OutOfRange, status->field, status->message);
    case Json::ErrorKind::Unknown:
        return Fail(SchemaCode::UnknownField, status->field, status->message);
    case Json::ErrorKind::WrongType:
        break;
    }
    return Fail(SchemaCode::WrongType, status->field, status->message);
}

[[nodiscard]] bool IsName(const std::string_view value) noexcept {
    if (value.empty() || value.size() > kMaximumNameBytes) {
        return false;
    }
    return std::none_of(value.begin(), value.end(), [](const char c) {
        return static_cast<unsigned char>(c) < 0x20U || c == '\0';
    });
}

[[nodiscard]] bool IsId(const std::string_view value) noexcept {
    if (value.empty() || value.size() > kMaximumNameBytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

[[nodiscard]] bool ParseKind(const std::string_view text, ChannelKind& out) noexcept {
    for (const ChannelKind kind : {ChannelKind::JointPosition, ChannelKind::JointVelocity, ChannelKind::RootVelocity,
                                   ChannelKind::TrajectoryPosition, ChannelKind::TrajectoryFacing}) {
        if (text == ChannelKindName(kind)) {
            out = kind;
            return true;
        }
    }
    return false;
}

/// An offset in seconds as a whole number of samples, or false when it does not land on a sample.
[[nodiscard]] bool OffsetToSamples(const float seconds, const float sampleRate, std::int32_t& outSamples) noexcept {
    const double exact = static_cast<double>(seconds) * static_cast<double>(sampleRate);
    const double rounded = std::round(exact);
    if (std::fabs(exact - rounded) > 0.05 || std::fabs(rounded) > 100000.0) {
        return false;
    }
    outSamples = static_cast<std::int32_t>(rounded);
    return true;
}

class Fnv1a final {
public:
    void Bytes(const void* data, const std::size_t size) noexcept {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0U; i < size; ++i) {
            m_hash ^= bytes[i];
            m_hash *= 0x100000001B3ULL;
        }
    }
    template <typename T>
    void Value(const T& value) noexcept {
        Bytes(&value, sizeof(T));
    }
    void Text(const std::string_view text) noexcept {
        const std::uint64_t size = text.size();
        Value(size);
        Bytes(text.data(), text.size());
    }
    [[nodiscard]] std::uint64_t Result() const noexcept {
        return m_hash;
    }

private:
    std::uint64_t m_hash = 0xCBF29CE484222325ULL;
};

} // namespace

std::uint32_t ChannelKindDimensions(const ChannelKind kind) noexcept {
    switch (kind) {
    case ChannelKind::JointPosition:
    case ChannelKind::JointVelocity:
    case ChannelKind::RootVelocity:
        return 3U;
    case ChannelKind::TrajectoryPosition:
    case ChannelKind::TrajectoryFacing:
        return 2U;
    }
    return 0U;
}

std::string_view ChannelKindName(const ChannelKind kind) noexcept {
    switch (kind) {
    case ChannelKind::JointPosition:
        return "jointPosition";
    case ChannelKind::JointVelocity:
        return "jointVelocity";
    case ChannelKind::RootVelocity:
        return "rootVelocity";
    case ChannelKind::TrajectoryPosition:
        return "trajectoryPosition";
    case ChannelKind::TrajectoryFacing:
        return "trajectoryFacing";
    }
    return "unknown";
}

bool ChannelKindUsesJoint(const ChannelKind kind) noexcept {
    return kind == ChannelKind::JointPosition || kind == ChannelKind::JointVelocity;
}

SchemaResult ValidatePoseSchema(const PoseSchema& schema) {
    if (schema.schemaVersion != kSchemaVersion) {
        return Fail(SchemaCode::UnsupportedSchema, "schemaVersion",
                    "Unsupported schema version " + std::to_string(schema.schemaVersion) + "; expected " +
                        std::to_string(kSchemaVersion) + ".");
    }
    if (!IsId(schema.id)) {
        return Fail(SchemaCode::InvalidIdentifier, "id", "Expected 1 to 128 characters from a-z, 0-9, '_' and '-'.");
    }
    if (!std::isfinite(schema.sampleRate) || schema.sampleRate < kMinimumSampleRate || schema.sampleRate > kMaximumSampleRate) {
        return Fail(SchemaCode::OutOfRange, "sampleRate",
                    "Expected " + std::to_string(static_cast<int>(kMinimumSampleRate)) + " to " +
                        std::to_string(static_cast<int>(kMaximumSampleRate)) + ".");
    }
    if (!IsName(schema.rootJoint)) {
        return Fail(SchemaCode::InvalidIdentifier, "rootJoint", "Expected a joint name of 1 to 128 characters.");
    }
    const Math::Vector3& axis = schema.forwardAxis;
    const float axisLength = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
    if (!std::isfinite(axisLength) || axisLength < 1.0e-4F) {
        return Fail(SchemaCode::OutOfRange, "forwardAxis", "Expected a non-zero finite direction.");
    }
    if (schema.tags.size() > kMaximumTags) {
        return Fail(SchemaCode::OutOfRange, "tags", "At most " + std::to_string(kMaximumTags) + " tags.");
    }
    for (std::size_t i = 0U; i < schema.tags.size(); ++i) {
        const std::string field = "tags[" + std::to_string(i) + "]";
        if (!IsId(schema.tags[i])) {
            return Fail(SchemaCode::InvalidIdentifier, field, "Expected 1 to 128 characters from a-z, 0-9, '_' and '-'.");
        }
        if (std::find(schema.tags.begin(), schema.tags.begin() + static_cast<std::ptrdiff_t>(i), schema.tags[i]) !=
            schema.tags.begin() + static_cast<std::ptrdiff_t>(i)) {
            return Fail(SchemaCode::DuplicateName, field, "Tag \"" + schema.tags[i] + "\" is used twice.");
        }
    }
    if (schema.channels.empty() || schema.channels.size() > kMaximumChannels) {
        return Fail(SchemaCode::OutOfRange, "channels", "Expected 1 to " + std::to_string(kMaximumChannels) + " channels.");
    }
    for (std::size_t i = 0U; i < schema.channels.size(); ++i) {
        const FeatureChannel& channel = schema.channels[i];
        const std::string path = "channels[" + std::to_string(i) + "]";
        if (!IsId(channel.id)) {
            return Fail(SchemaCode::InvalidIdentifier, path + ".id", "Expected 1 to 128 characters from a-z, 0-9, '_' and '-'.");
        }
        for (std::size_t other = 0U; other < i; ++other) {
            if (schema.channels[other].id == channel.id) {
                return Fail(SchemaCode::DuplicateName, path + ".id", "Channel id \"" + channel.id + "\" is used twice.");
            }
        }
        if (ChannelKindDimensions(channel.kind) == 0U) {
            return Fail(SchemaCode::OutOfRange, path + ".kind", "Unknown channel kind.");
        }
        if (ChannelKindUsesJoint(channel.kind) ? !IsName(channel.joint) : !channel.joint.empty()) {
            return Fail(SchemaCode::InvalidIdentifier, path + ".joint",
                        ChannelKindUsesJoint(channel.kind) ? "A joint channel needs a joint name of 1 to 128 characters."
                                                           : "This kind of channel names no joint.");
        }
        if (!std::isfinite(channel.weight) || channel.weight < 0.0F || channel.weight > kMaximumChannelWeight) {
            return Fail(SchemaCode::OutOfRange, path + ".weight", "Expected 0 to " + std::to_string(static_cast<int>(kMaximumChannelWeight)) + ".");
        }
        if (channel.offsetsSeconds.empty() || channel.offsetsSeconds.size() > kMaximumOffsetsPerChannel) {
            return Fail(SchemaCode::OutOfRange, path + ".offsets", "Expected 1 to " + std::to_string(kMaximumOffsetsPerChannel) + " offsets.");
        }
        for (std::size_t o = 0U; o < channel.offsetsSeconds.size(); ++o) {
            const float offset = channel.offsetsSeconds[o];
            if (!std::isfinite(offset) || std::fabs(offset) > kMaximumOffsetSeconds) {
                return Fail(SchemaCode::OutOfRange, path + ".offsets", "Each offset must be within " + std::to_string(static_cast<int>(kMaximumOffsetSeconds)) + " seconds.");
            }
            if (std::find(channel.offsetsSeconds.begin(), channel.offsetsSeconds.begin() + static_cast<std::ptrdiff_t>(o), offset) !=
                channel.offsetsSeconds.begin() + static_cast<std::ptrdiff_t>(o)) {
                return Fail(SchemaCode::DuplicateName, path + ".offsets", "An offset is listed twice.");
            }
        }
    }
    return Ok();
}

SchemaResult ParsePoseSchema(const std::string_view jsonText, PoseSchema& outSchema) {
    if (jsonText.size() > kMaximumSchemaFileBytes) {
        return Fail(SchemaCode::FileTooLarge, {}, "The schema is larger than " + std::to_string(kMaximumSchemaFileBytes) + " bytes.");
    }
    const Json::Value root = Json::Value::parse(jsonText.begin(), jsonText.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        return Fail(SchemaCode::ParseError, {}, "The schema is not valid JSON.");
    }
    if (!root.is_object()) {
        return Fail(SchemaCode::WrongType, {}, "Expected a JSON object at the top level.");
    }
    SchemaResult result = FromJson(Json::RejectUnknownFields(
        root, {}, {"schemaVersion", "id", "sampleRate", "rootJoint", "forwardAxis", "tags", "channels"}));
    if (!result.IsValid()) {
        return result;
    }

    PoseSchema schema;
    result = FromJson(Json::ReadUnsigned32(root, {}, "schemaVersion", true, schema.schemaVersion));
    if (result.IsValid()) {
        result = FromJson(Json::ReadString(root, {}, "id", true, schema.id));
    }
    if (result.IsValid()) {
        double rate = schema.sampleRate;
        result = FromJson(Json::ReadNumber(root, {}, "sampleRate", false, static_cast<double>(kMinimumSampleRate), true,
                                           static_cast<double>(kMaximumSampleRate), rate));
        schema.sampleRate = static_cast<float>(rate);
    }
    if (result.IsValid()) {
        result = FromJson(Json::ReadString(root, {}, "rootJoint", true, schema.rootJoint));
    }
    if (!result.IsValid()) {
        return result;
    }

    const Json::Value* list = nullptr;
    result = FromJson(Json::ReadArray(root, {}, "forwardAxis", false, list));
    if (!result.IsValid()) {
        return result;
    }
    if (list != nullptr) {
        if (list->size() != 3U || !std::all_of(list->begin(), list->end(), [](const Json::Value& v) { return v.is_number(); })) {
            return Fail(SchemaCode::WrongType, "forwardAxis", "Expected three numbers.");
        }
        const double x = (*list)[0].get<double>();
        const double y = (*list)[1].get<double>();
        const double z = (*list)[2].get<double>();
        if (!(std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) || std::fabs(x) > 1.0e6 || std::fabs(y) > 1.0e6 || std::fabs(z) > 1.0e6) {
            return Fail(SchemaCode::OutOfRange, "forwardAxis", "Expected three finite numbers.");
        }
        schema.forwardAxis = Math::Vector3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    }

    result = FromJson(Json::ReadArray(root, {}, "tags", false, list));
    if (!result.IsValid()) {
        return result;
    }
    if (list != nullptr) {
        if (list->size() > kMaximumTags) {
            return Fail(SchemaCode::OutOfRange, "tags", "At most " + std::to_string(kMaximumTags) + " tags.");
        }
        for (const Json::Value& tag : *list) {
            if (!tag.is_string()) {
                return Fail(SchemaCode::WrongType, "tags", "Expected an array of strings.");
            }
            schema.tags.push_back(tag.get<std::string>());
        }
    }

    result = FromJson(Json::ReadArray(root, {}, "channels", true, list));
    if (!result.IsValid()) {
        return result;
    }
    if (list->size() > kMaximumChannels) {
        return Fail(SchemaCode::OutOfRange, "channels", "Expected 1 to " + std::to_string(kMaximumChannels) + " channels.");
    }
    for (std::size_t i = 0U; i < list->size(); ++i) {
        const Json::Value& json = (*list)[i];
        const std::string path = "channels[" + std::to_string(i) + "]";
        if (!json.is_object()) {
            return Fail(SchemaCode::WrongType, path, "Expected an object.");
        }
        result = FromJson(Json::RejectUnknownFields(json, path, {"id", "kind", "joint", "offsets", "weight"}));
        if (!result.IsValid()) {
            return result;
        }
        FeatureChannel channel;
        std::string kind;
        result = FromJson(Json::ReadString(json, path, "id", true, channel.id));
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "kind", true, kind));
        }
        if (result.IsValid() && !ParseKind(kind, channel.kind)) {
            result = Fail(SchemaCode::OutOfRange, path + ".kind", "Unknown channel kind \"" + kind + "\".");
        }
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "joint", false, channel.joint));
        }
        if (result.IsValid()) {
            double weight = channel.weight;
            result = FromJson(Json::ReadNumber(json, path, "weight", false, 0.0, true, static_cast<double>(kMaximumChannelWeight), weight));
            channel.weight = static_cast<float>(weight);
        }
        const Json::Value* offsets = nullptr;
        if (result.IsValid()) {
            result = FromJson(Json::ReadArray(json, path, "offsets", false, offsets));
        }
        if (!result.IsValid()) {
            return result;
        }
        if (offsets != nullptr) {
            if (offsets->empty() || offsets->size() > kMaximumOffsetsPerChannel) {
                return Fail(SchemaCode::OutOfRange, path + ".offsets", "Expected 1 to " + std::to_string(kMaximumOffsetsPerChannel) + " offsets.");
            }
            channel.offsetsSeconds.clear();
            for (const Json::Value& offset : *offsets) {
                if (!offset.is_number()) {
                    return Fail(SchemaCode::WrongType, path + ".offsets", "Expected an array of numbers.");
                }
                const double seconds = offset.get<double>();
                if (!std::isfinite(seconds) || std::fabs(seconds) > static_cast<double>(kMaximumOffsetSeconds)) {
                    return Fail(SchemaCode::OutOfRange, path + ".offsets", "Each offset must be within " + std::to_string(static_cast<int>(kMaximumOffsetSeconds)) + " seconds.");
                }
                channel.offsetsSeconds.push_back(static_cast<float>(seconds));
            }
        }
        schema.channels.push_back(std::move(channel));
    }

    result = ValidatePoseSchema(schema);
    if (!result.IsValid()) {
        return result;
    }
    outSchema = std::move(schema);
    return Ok();
}

SchemaResult LoadPoseSchema(const std::filesystem::path& path, PoseSchema& outSchema) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) {
        return Fail(SchemaCode::FileNotFound, {}, "No schema file at " + path.string() + ".");
    }
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error) {
        return Fail(SchemaCode::FileNotFound, {}, "Cannot read the size of " + path.string() + ".");
    }
    if (size > kMaximumSchemaFileBytes) {
        return Fail(SchemaCode::FileTooLarge, {}, "The schema is larger than " + std::to_string(kMaximumSchemaFileBytes) + " bytes.");
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return Fail(SchemaCode::FileNotFound, {}, "Cannot open " + path.string() + ".");
    }
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    return ParsePoseSchema(text, outSchema);
}

std::string SerializePoseSchema(const PoseSchema& schema) {
    Json::Value root = Json::Value::object();
    root["schemaVersion"] = schema.schemaVersion;
    root["id"] = schema.id;
    root["sampleRate"] = schema.sampleRate;
    root["rootJoint"] = schema.rootJoint;
    root["forwardAxis"] = Json::Value::array({schema.forwardAxis.x, schema.forwardAxis.y, schema.forwardAxis.z});
    root["tags"] = schema.tags;
    Json::Value channels = Json::Value::array();
    for (const FeatureChannel& channel : schema.channels) {
        Json::Value entry = Json::Value::object();
        entry["id"] = channel.id;
        entry["kind"] = std::string(ChannelKindName(channel.kind));
        if (!channel.joint.empty()) {
            entry["joint"] = channel.joint;
        }
        entry["offsets"] = channel.offsetsSeconds;
        entry["weight"] = channel.weight;
        channels.push_back(std::move(entry));
    }
    root["channels"] = std::move(channels);
    return root.dump();
}

SchemaResult CompilePoseSchema(const PoseSchema& schema, CompiledSchema& outCompiled) {
    SchemaResult result = ValidatePoseSchema(schema);
    if (!result.IsValid()) {
        return result;
    }
    CompiledSchema compiled;
    for (std::size_t i = 0U; i < schema.channels.size(); ++i) {
        const FeatureChannel& channel = schema.channels[i];
        std::uint32_t jointIndex = 0U;
        if (ChannelKindUsesJoint(channel.kind)) {
            const auto found = std::find(compiled.joints.begin(), compiled.joints.end(), channel.joint);
            jointIndex = static_cast<std::uint32_t>(found - compiled.joints.begin());
            if (found == compiled.joints.end()) {
                compiled.joints.push_back(channel.joint);
            }
        }
        for (const float offset : channel.offsetsSeconds) {
            FeatureBlock block;
            block.kind = channel.kind;
            block.jointIndex = jointIndex;
            block.weight = channel.weight;
            if (!OffsetToSamples(offset, schema.sampleRate, block.offsetSamples)) {
                return Fail(SchemaCode::OffsetNotOnSamplePeriod, "channels[" + std::to_string(i) + "].offsets",
                            "An offset of " + std::to_string(offset) + " s is not a whole number of samples at " +
                                std::to_string(schema.sampleRate) + " samples per second.");
            }
            compiled.dimensions += ChannelKindDimensions(channel.kind);
            compiled.blocks.push_back(block);
            if (compiled.dimensions > kMaximumFeatureDimensions) {
                return Fail(SchemaCode::TooManyDimensions, "channels",
                            "The schema expands to more than " + std::to_string(kMaximumFeatureDimensions) + " feature values.");
            }
        }
    }

    Fnv1a hash;
    hash.Value(schema.sampleRate);
    hash.Text(schema.rootJoint);
    hash.Value(schema.forwardAxis.x);
    hash.Value(schema.forwardAxis.y);
    hash.Value(schema.forwardAxis.z);
    const std::uint64_t jointCount = compiled.joints.size();
    hash.Value(jointCount);
    for (const std::string& joint : compiled.joints) {
        hash.Text(joint);
    }
    const std::uint64_t blockCount = compiled.blocks.size();
    hash.Value(blockCount);
    for (const FeatureBlock& block : compiled.blocks) {
        const std::uint32_t kind = static_cast<std::uint32_t>(block.kind);
        hash.Value(kind);
        hash.Value(block.jointIndex);
        hash.Value(block.offsetSamples);
        hash.Value(block.weight);
    }
    compiled.layoutHash = hash.Result();
    outCompiled = std::move(compiled);
    return Ok();
}

} // namespace AE::PoseDrive
