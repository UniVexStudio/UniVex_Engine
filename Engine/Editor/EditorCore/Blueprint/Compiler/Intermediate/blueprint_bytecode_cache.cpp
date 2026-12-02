// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "blueprint_bytecode_cache.h"
#include "blueprint_program.h"

#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <type_traits>

namespace AE::Blueprint {
namespace {

constexpr std::array<std::uint8_t, 4> kMagic{'A', 'E', 'B', 'C'};
constexpr std::uint32_t kMaxDepth = 32U;
constexpr std::uint32_t kMaxCollectionCount = 1U << 20U;

class ByteWriter final {
public:
    explicit ByteWriter(std::vector<std::uint8_t>& out) : m_out(out) {}

    void WriteU8(const std::uint8_t v) { m_out.push_back(v); }

    void WriteU32(const std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            m_out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
        }
    }

    void WriteI32(const std::int32_t v) {
        std::uint32_t u = 0U;
        std::memcpy(&u, &v, sizeof(u));
        WriteU32(u);
    }

    void WriteU64(const std::uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            m_out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
        }
    }

    void WriteI64(const std::int64_t v) {
        std::uint64_t u = 0U;
        std::memcpy(&u, &v, sizeof(u));
        WriteU64(u);
    }

    void WriteF64(const double v) {
        std::uint64_t u = 0U;
        std::memcpy(&u, &v, sizeof(u));
        WriteU64(u);
    }

    bool WriteString(const std::string_view s) {
        if (s.size() > std::numeric_limits<std::uint32_t>::max()) {
            return false;
        }
        WriteU32(static_cast<std::uint32_t>(s.size()));
        m_out.insert(m_out.end(), reinterpret_cast<const std::uint8_t*>(s.data()),
                     reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
        return true;
    }

private:
    std::vector<std::uint8_t>& m_out;
};

class ByteReader final {
public:
    explicit ByteReader(const std::span<const std::uint8_t> data) : m_data(data) {}

    [[nodiscard]] std::size_t Remaining() const noexcept { return m_data.size() - m_offset; }

    bool ReadU8(std::uint8_t& out) {
        if (Remaining() < 1U) {
            return false;
        }
        out = m_data[m_offset++];
        return true;
    }

    bool ReadU32(std::uint32_t& out) {
        if (Remaining() < 4U) {
            return false;
        }
        out = static_cast<std::uint32_t>(m_data[m_offset]) |
              (static_cast<std::uint32_t>(m_data[m_offset + 1U]) << 8U) |
              (static_cast<std::uint32_t>(m_data[m_offset + 2U]) << 16U) |
              (static_cast<std::uint32_t>(m_data[m_offset + 3U]) << 24U);
        m_offset += 4U;
        return true;
    }

    bool ReadI32(std::int32_t& out) {
        std::uint32_t u = 0U;
        if (!ReadU32(u)) {
            return false;
        }
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }

    bool ReadU64(std::uint64_t& out) {
        if (Remaining() < 8U) {
            return false;
        }
        out = 0U;
        for (int i = 0; i < 8; ++i) {
            out |= static_cast<std::uint64_t>(m_data[m_offset + static_cast<std::size_t>(i)]) << (i * 8);
        }
        m_offset += 8U;
        return true;
    }

    bool ReadI64(std::int64_t& out) {
        std::uint64_t u = 0U;
        if (!ReadU64(u)) {
            return false;
        }
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }

    bool ReadF64(double& out) {
        std::uint64_t u = 0U;
        if (!ReadU64(u)) {
            return false;
        }
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }

    bool ReadString(std::string& out) {
        std::uint32_t len = 0U;
        if (!ReadU32(len) || Remaining() < len) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(m_data.data() + m_offset), len);
        m_offset += len;
        return true;
    }

private:
    std::span<const std::uint8_t> m_data;
    std::size_t m_offset = 0U;
};

bool WriteType(ByteWriter& w, const Type& type, const std::uint32_t depth = 0U) {
    if (depth > kMaxDepth || type.elements.size() > kMaxCollectionCount) {
        return false;
    }
    w.WriteU8(static_cast<std::uint8_t>(type.kind));
    if (!w.WriteString(type.object)) {
        return false;
    }
    w.WriteU32(static_cast<std::uint32_t>(type.elements.size()));
    for (const Type& elem : type.elements) {
        if (!WriteType(w, elem, depth + 1U)) {
            return false;
        }
    }
    return true;
}

bool ReadType(ByteReader& r, Type& out, const std::uint32_t depth = 0U) {
    if (depth > kMaxDepth) {
        return false;
    }
    std::uint8_t rawKind = 0U;
    if (!r.ReadU8(rawKind) || rawKind > static_cast<std::uint8_t>(Type::Kind::Error)) {
        return false;
    }
    out.kind = static_cast<Type::Kind>(rawKind);
    if (!r.ReadString(out.object)) {
        return false;
    }
    std::uint32_t count = 0U;
    if (!r.ReadU32(count) || count > kMaxCollectionCount) {
        return false;
    }
    out.elements.clear();
    out.elements.reserve(count);
    for (std::uint32_t i = 0U; i < count; ++i) {
        Type elem;
        if (!ReadType(r, elem, depth + 1U)) {
            return false;
        }
        out.elements.push_back(std::move(elem));
    }
    return true;
}

bool WriteValue(ByteWriter& w, const Value& value, const std::uint32_t depth = 0U) {
    if (depth > kMaxDepth) {
        return false;
    }
    const auto idx = static_cast<std::uint8_t>(value.index());
    w.WriteU8(idx);
    if (std::holds_alternative<std::monostate>(value)) {
        return true;
    }
    if (const auto* b = std::get_if<bool>(&value)) {
        w.WriteU8(*b ? 1U : 0U);
        return true;
    }
    if (const auto* i = std::get_if<std::int64_t>(&value)) {
        w.WriteI64(*i);
        return true;
    }
    if (const auto* d = std::get_if<double>(&value)) {
        w.WriteF64(*d);
        return true;
    }
    if (const auto* s = std::get_if<std::string>(&value)) {
        return w.WriteString(*s);
    }
    if (const auto* v = std::get_if<Vec3Value>(&value)) {
        w.WriteF64(v->x);
        w.WriteF64(v->y);
        w.WriteF64(v->z);
        return true;
    }
    if (const auto* obj = std::get_if<ObjectRef>(&value)) {
        w.WriteU64(obj->id);
        return true;
    }
    if (const auto* col = std::get_if<std::shared_ptr<const CollectionValue>>(&value)) {
        if (*col == nullptr || (*col)->items.size() > kMaxCollectionCount) {
            return false;
        }
        w.WriteU8(static_cast<std::uint8_t>((*col)->kind));
        w.WriteU32(static_cast<std::uint32_t>((*col)->items.size()));
        for (const Value& item : (*col)->items) {
            if (!WriteValue(w, item, depth + 1U)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

bool ReadValue(ByteReader& r, Value& out, const std::uint32_t depth = 0U) {
    if (depth > kMaxDepth) {
        return false;
    }
    std::uint8_t idx = 0U;
    if (!r.ReadU8(idx)) {
        return false;
    }
    switch (idx) {
    case 0:
        out = std::monostate{};
        return true;
    case 1: {
        std::uint8_t b = 0U;
        if (!r.ReadU8(b)) {
            return false;
        }
        out = (b != 0U);
        return true;
    }
    case 2: {
        std::int64_t i = 0;
        if (!r.ReadI64(i)) {
            return false;
        }
        out = i;
        return true;
    }
    case 3: {
        double d = 0.0;
        if (!r.ReadF64(d)) {
            return false;
        }
        out = d;
        return true;
    }
    case 4: {
        std::string s;
        if (!r.ReadString(s)) {
            return false;
        }
        out = std::move(s);
        return true;
    }
    case 5: {
        Vec3Value v;
        if (!r.ReadF64(v.x) || !r.ReadF64(v.y) || !r.ReadF64(v.z)) {
            return false;
        }
        out = v;
        return true;
    }
    case 6: {
        ObjectRef obj;
        if (!r.ReadU64(obj.id)) {
            return false;
        }
        out = obj;
        return true;
    }
    case 7: {
        std::uint8_t rawKind = 0U;
        std::uint32_t count = 0U;
        if (!r.ReadU8(rawKind) || rawKind > static_cast<std::uint8_t>(CollectionValue::Kind::Tuple) ||
            !r.ReadU32(count) || count > kMaxCollectionCount) {
            return false;
        }
        auto col = std::make_shared<CollectionValue>();
        col->kind = static_cast<CollectionValue::Kind>(rawKind);
        col->items.reserve(count);
        for (std::uint32_t i = 0U; i < count; ++i) {
            Value item;
            if (!ReadValue(r, item, depth + 1U)) {
                return false;
            }
            col->items.push_back(std::move(item));
        }
        out = std::move(col);
        return true;
    }
    default:
        return false;
    }
}

bool WriteChunk(ByteWriter& w, const Chunk& chunk) {
    if (!w.WriteString(chunk.name)) {
        return false;
    }
    w.WriteU32(chunk.paramCount);
    w.WriteU32(chunk.localCount);
    if (chunk.localTypes.size() > kMaxCollectionCount || chunk.code.size() > kMaxCollectionCount) {
        return false;
    }
    w.WriteU32(static_cast<std::uint32_t>(chunk.localTypes.size()));
    for (const Type& t : chunk.localTypes) {
        if (!WriteType(w, t)) {
            return false;
        }
    }
    w.WriteU32(static_cast<std::uint32_t>(chunk.code.size()));
    for (const Instruction& ins : chunk.code) {
        w.WriteU8(static_cast<std::uint8_t>(ins.op));
        w.WriteI32(ins.a);
        w.WriteI32(ins.b);
        w.WriteU32(ins.line);
    }
    return WriteType(w, chunk.result);
}

bool ReadChunk(ByteReader& r, Chunk& out) {
    if (!r.ReadString(out.name) || !r.ReadU32(out.paramCount) || !r.ReadU32(out.localCount)) {
        return false;
    }
    std::uint32_t localTypeCount = 0U;
    if (!r.ReadU32(localTypeCount) || localTypeCount > kMaxCollectionCount) {
        return false;
    }
    out.localTypes.clear();
    out.localTypes.reserve(localTypeCount);
    for (std::uint32_t i = 0U; i < localTypeCount; ++i) {
        Type t;
        if (!ReadType(r, t)) {
            return false;
        }
        out.localTypes.push_back(std::move(t));
    }
    std::uint32_t codeCount = 0U;
    if (!r.ReadU32(codeCount) || codeCount > kMaxCollectionCount) {
        return false;
    }
    out.code.clear();
    out.code.reserve(codeCount);
    for (std::uint32_t i = 0U; i < codeCount; ++i) {
        std::uint8_t rawOp = 0U;
        Instruction ins;
        if (!r.ReadU8(rawOp) || rawOp > static_cast<std::uint8_t>(Op::Unpack) || !r.ReadI32(ins.a) ||
            !r.ReadI32(ins.b) || !r.ReadU32(ins.line)) {
            return false;
        }
        ins.op = static_cast<Op>(rawOp);
        out.code.push_back(ins);
    }
    return ReadType(r, out.result);
}

} // namespace

bool SerializeBlueprintBytecode(const Program& program, std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    ByteWriter w(outBytes);
    for (const std::uint8_t b : kMagic) {
        w.WriteU8(b);
    }
    w.WriteU32(kBlueprintBytecodeFormatVersion);
    w.WriteU64(program.fingerprint);

    if (program.constants.size() > kMaxCollectionCount || program.fields.size() > kMaxCollectionCount ||
        program.functions.size() > kMaxCollectionCount || program.handlers.size() > kMaxCollectionCount ||
        program.hostTypes.size() > kMaxCollectionCount) {
        outBytes.clear();
        return false;
    }

    w.WriteU32(static_cast<std::uint32_t>(program.constants.size()));
    for (const Value& c : program.constants) {
        if (!WriteValue(w, c)) {
            outBytes.clear();
            return false;
        }
    }

    w.WriteU32(static_cast<std::uint32_t>(program.fields.size()));
    for (const FieldInfo& f : program.fields) {
        if (!w.WriteString(f.name) || !WriteType(w, f.type)) {
            outBytes.clear();
            return false;
        }
        w.WriteU8(static_cast<std::uint8_t>(f.kind));
    }

    if (!WriteChunk(w, program.init)) {
        outBytes.clear();
        return false;
    }

    w.WriteU32(static_cast<std::uint32_t>(program.functions.size()));
    for (const Chunk& fn : program.functions) {
        if (!WriteChunk(w, fn)) {
            outBytes.clear();
            return false;
        }
    }

    w.WriteU32(static_cast<std::uint32_t>(program.handlers.size()));
    for (const auto& [name, fnIdx] : program.handlers) {
        if (!w.WriteString(name)) {
            outBytes.clear();
            return false;
        }
        w.WriteU32(fnIdx);
    }

    w.WriteU32(static_cast<std::uint32_t>(program.hostTypes.size()));
    for (const auto& [constIdx, type] : program.hostTypes) {
        w.WriteU32(constIdx);
        if (!WriteType(w, type)) {
            outBytes.clear();
            return false;
        }
    }
    return true;
}

bool DeserializeBlueprintBytecode(const std::span<const std::uint8_t> bytes, Program& outProgram) {
    outProgram = Program{};
    if (bytes.size() < 16U) {
        return false;
    }
    ByteReader r(bytes);
    for (const std::uint8_t expected : kMagic) {
        std::uint8_t b = 0U;
        if (!r.ReadU8(b) || b != expected) {
            return false;
        }
    }
    std::uint32_t version = 0U;
    if (!r.ReadU32(version) || version != kBlueprintBytecodeFormatVersion) {
        return false;
    }
    if (!r.ReadU64(outProgram.fingerprint)) {
        return false;
    }

    std::uint32_t constCount = 0U;
    if (!r.ReadU32(constCount) || constCount > kMaxCollectionCount) {
        return false;
    }
    outProgram.constants.reserve(constCount);
    for (std::uint32_t i = 0U; i < constCount; ++i) {
        Value v;
        if (!ReadValue(r, v)) {
            return false;
        }
        outProgram.constants.push_back(std::move(v));
    }

    std::uint32_t fieldCount = 0U;
    if (!r.ReadU32(fieldCount) || fieldCount > kMaxCollectionCount) {
        return false;
    }
    outProgram.fields.reserve(fieldCount);
    for (std::uint32_t i = 0U; i < fieldCount; ++i) {
        FieldInfo f;
        std::uint8_t rawKind = 0U;
        if (!r.ReadString(f.name) || !ReadType(r, f.type) || !r.ReadU8(rawKind) ||
            rawKind > static_cast<std::uint8_t>(FieldKind::Const)) {
            return false;
        }
        f.kind = static_cast<FieldKind>(rawKind);
        outProgram.fields.push_back(std::move(f));
    }

    if (!ReadChunk(r, outProgram.init)) {
        return false;
    }

    std::uint32_t fnCount = 0U;
    if (!r.ReadU32(fnCount) || fnCount > kMaxCollectionCount) {
        return false;
    }
    outProgram.functions.reserve(fnCount);
    for (std::uint32_t i = 0U; i < fnCount; ++i) {
        Chunk fn;
        if (!ReadChunk(r, fn)) {
            return false;
        }
        outProgram.functions.push_back(std::move(fn));
    }

    std::uint32_t handlerCount = 0U;
    if (!r.ReadU32(handlerCount) || handlerCount > kMaxCollectionCount) {
        return false;
    }
    outProgram.handlers.reserve(handlerCount);
    for (std::uint32_t i = 0U; i < handlerCount; ++i) {
        std::string name;
        std::uint32_t fnIdx = 0U;
        if (!r.ReadString(name) || !r.ReadU32(fnIdx)) {
            return false;
        }
        outProgram.handlers.emplace_back(std::move(name), fnIdx);
    }

    std::uint32_t hostTypeCount = 0U;
    if (!r.ReadU32(hostTypeCount) || hostTypeCount > kMaxCollectionCount) {
        return false;
    }
    outProgram.hostTypes.reserve(hostTypeCount);
    for (std::uint32_t i = 0U; i < hostTypeCount; ++i) {
        std::uint32_t constIdx = 0U;
        Type t;
        if (!r.ReadU32(constIdx) || !ReadType(r, t)) {
            return false;
        }
        outProgram.hostTypes.emplace_back(constIdx, std::move(t));
    }

    if (r.Remaining() != 0U) {
        return false;
    }
    if (outProgram.fingerprint != 0U && ComputeProgramFingerprint(outProgram) != outProgram.fingerprint) {
        return false;
    }
    return true;
}

bool DeserializeBlueprintBytecode(const std::span<const std::uint8_t> bytes,
                                  std::shared_ptr<const Program>& outProgram) {
    outProgram.reset();
    auto parsed = std::make_shared<Program>();
    if (!DeserializeBlueprintBytecode(bytes, *parsed)) {
        return false;
    }
    outProgram = std::move(parsed);
    return true;
}

bool BlueprintBytecodeCache::Store(const std::uint64_t cacheKey, const Program& program) {
    std::vector<std::uint8_t> bytes;
    if (!SerializeBlueprintBytecode(program, bytes)) {
        return false;
    }
    m_entries.insert_or_assign(cacheKey, std::move(bytes));
    return true;
}

bool BlueprintBytecodeCache::Load(const std::uint64_t cacheKey, std::shared_ptr<const Program>& outProgram) const {
    outProgram.reset();
    const auto it = m_entries.find(cacheKey);
    if (it == m_entries.end()) {
        return false;
    }
    auto parsed = std::make_shared<Program>();
    if (!DeserializeBlueprintBytecode(it->second, *parsed)) {
        return false;
    }
    outProgram = std::move(parsed);
    return true;
}

bool BlueprintBytecodeCache::Contains(const std::uint64_t cacheKey) const noexcept {
    return m_entries.find(cacheKey) != m_entries.end();
}

std::size_t BlueprintBytecodeCache::Size() const noexcept {
    return m_entries.size();
}

void BlueprintBytecodeCache::Clear() noexcept {
    m_entries.clear();
}

bool BlueprintBytecodeCache::SaveToFile(const std::uint64_t cacheKey, const std::filesystem::path& filePath) const {
    const auto it = m_entries.find(cacheKey);
    if (it == m_entries.end()) {
        return false;
    }
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(reinterpret_cast<const char*>(it->second.data()),
              static_cast<std::streamsize>(it->second.size()));
    return out.good();
}

bool BlueprintBytecodeCache::LoadFromFile(const std::uint64_t cacheKey, const std::filesystem::path& filePath) {
    std::ifstream in(filePath, std::ios::binary | std::ios::ate);
    if (!in) {
        return false;
    }
    const std::streamsize size = in.tellg();
    if (size < 16) {
        return false;
    }
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) {
        return false;
    }
    Program probe;
    if (!DeserializeBlueprintBytecode(bytes, probe)) {
        return false;
    }
    m_entries.insert_or_assign(cacheKey, std::move(bytes));
    return true;
}

} // namespace AE::Blueprint
