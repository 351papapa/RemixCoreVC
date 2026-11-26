#pragma once

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace vegetation_ipl::col {

struct Vec3 {
    float x, y, z;
};

struct Bounds {
    Vec3 min, max, center;
    float radius;
};

struct Record {
    std::string modelName;
    Bounds bounds{};
    std::uint8_t version = 0;
    bool hasSolidPrimitives = false;
    bool hasUnsupportedGeometry = false;
    // Classic engine payload begins at the sphere radius, after the name field.
    std::vector<std::uint8_t> nativePayload;
};

struct ParseError {
    std::size_t offset = 0;
    const char* message = nullptr;
};

namespace detail {

using Bytes = std::span<const std::uint8_t>;

inline std::uint16_t ReadU16(Bytes bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

inline std::uint32_t ReadU32(Bytes bytes, std::size_t offset) {
    return std::uint32_t(bytes[offset]) | (std::uint32_t(bytes[offset + 1]) << 8)
        | (std::uint32_t(bytes[offset + 2]) << 16) | (std::uint32_t(bytes[offset + 3]) << 24);
}

inline float ReadFloat(Bytes bytes, std::size_t offset) {
    return std::bit_cast<float>(ReadU32(bytes, offset));
}

inline Vec3 ReadVec3(Bytes bytes, std::size_t offset) {
    return {ReadFloat(bytes, offset), ReadFloat(bytes, offset + 4), ReadFloat(bytes, offset + 8)};
}

inline bool Finite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool Ordered(Vec3 min, Vec3 max) {
    return Finite(min) && Finite(max) && min.x <= max.x && min.y <= max.y && min.z <= max.z;
}

inline bool ValidBounds(const Bounds& bounds) {
    return Ordered(bounds.min, bounds.max) && Finite(bounds.center)
        && std::isfinite(bounds.radius) && bounds.radius >= 0.0f;
}

inline bool CompressedVertex(float coordinate) {
    return coordinate >= -256.0f && coordinate < 256.0f;
}

inline bool DecodeName(Bytes nameField, std::string& name) {
    for (const auto byte : nameField) {
        if (byte == 0) break;
        if (byte < ' ' || byte > '~') return false;
        const auto c = static_cast<char>(byte);
        name.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c);
    }
    while (!name.empty() && name.back() == ' ') name.pop_back();
    return !name.empty();
}

struct ClassicBlock {
    Bytes bytes;
    std::size_t count = 0;
};

inline bool ReadClassicBlock(Bytes body, std::size_t& offset, std::size_t elementSize, ClassicBlock& block) {
    if (body.size() - offset < 4) return false;
    // Vice City reads a signed 16-bit value from each four-byte count slot.
    const auto count = ReadU16(body, offset);
    offset += 4;
    if ((count & 0x8000) || count > (body.size() - offset) / elementSize) return false;
    block = {body.subspan(offset, count * elementSize), count};
    offset += block.bytes.size();
    return true;
}

inline bool ParseClassic(Bytes body, Record& record) {
    std::size_t offset = 40;
    ClassicBlock spheres, lines, boxes, vertices, triangles;
    if (!ReadClassicBlock(body, offset, 20, spheres)
        || !ReadClassicBlock(body, offset, 24, lines)
        || !ReadClassicBlock(body, offset, 28, boxes)
        || !ReadClassicBlock(body, offset, 12, vertices)
        || !ReadClassicBlock(body, offset, 16, triangles)
        || offset != body.size() || lines.count > 255) {
        return false;
    }

    for (std::size_t i = 0; i < spheres.bytes.size(); i += 20) {
        const float radius = ReadFloat(spheres.bytes, i);
        if (!std::isfinite(radius) || radius < 0 || !Finite(ReadVec3(spheres.bytes, i + 4))) return false;
    }
    for (std::size_t i = 0; i < boxes.bytes.size(); i += 28) {
        if (!Ordered(ReadVec3(boxes.bytes, i), ReadVec3(boxes.bytes, i + 12))) return false;
    }
    for (std::size_t i = 0; i < vertices.bytes.size(); i += 4) {
        if (!CompressedVertex(ReadFloat(vertices.bytes, i))) return false;
    }
    for (std::size_t i = 0; i < triangles.bytes.size(); i += 16) {
        if (ReadU32(triangles.bytes, i) >= vertices.count
            || ReadU32(triangles.bytes, i + 4) >= vertices.count
            || ReadU32(triangles.bytes, i + 8) >= vertices.count) {
            return false;
        }
    }

    // The retail PC narrow-phase accumulates candidates in fixed arrays. Keep
    // validated bounds from larger records without handing their mesh to it.
    constexpr std::size_t maxSpheres = 128, maxBoxes = 32, maxTriangles = 600;
    record.hasUnsupportedGeometry =
        spheres.count > maxSpheres || boxes.count > maxBoxes || triangles.count > maxTriangles;
    record.hasSolidPrimitives =
        !record.hasUnsupportedGeometry && (spheres.count || boxes.count || triangles.count);
    if (record.hasSolidPrimitives) record.nativePayload.assign(body.begin(), body.end());
    return true;
}

inline bool CompressedBlockFits(Bytes encoded, std::size_t dataStart, std::uint32_t offset,
                                std::size_t count, std::size_t stride) {
    if (!count) return true;
    // Compressed offsets are relative to the size field, at record offset 4.
    if (offset < dataStart - 4 || offset > encoded.size() - 4) return false;
    const auto first = static_cast<std::size_t>(offset) + 4;
    return count <= (encoded.size() - first) / stride;
}

inline bool ParseCompressedBounds(Bytes encoded, Record& record) {
    const std::size_t dataStart = record.version == 2 ? 108 : 120;
    if (encoded.size() < dataStart) return false;
    constexpr std::size_t header = 72;
    const auto spheres = ReadU16(encoded, header);
    const auto boxes = ReadU16(encoded, header + 2);
    const auto faces = ReadU16(encoded, header + 4);
    const auto lines = encoded[header + 6];
    const auto shadowFaces = record.version == 3 ? ReadU32(encoded, header + 36) : 0;
    if (!CompressedBlockFits(encoded, dataStart, ReadU32(encoded, header + 12), spheres, 20)
        || !CompressedBlockFits(encoded, dataStart, ReadU32(encoded, header + 16), boxes, 28)
        || !CompressedBlockFits(encoded, dataStart, ReadU32(encoded, header + 20), lines, 1)
        || !CompressedBlockFits(encoded, dataStart, ReadU32(encoded, header + 24), faces ? 1 : 0, 6)
        || !CompressedBlockFits(encoded, dataStart, ReadU32(encoded, header + 28), faces, 8)) {
        return false;
    }
    if (shadowFaces
        && (!CompressedBlockFits(encoded, dataStart, ReadU32(encoded, header + 40), 1, 6)
            || !CompressedBlockFits(encoded, dataStart, ReadU32(encoded, header + 44), shadowFaces, 8))) {
        return false;
    }
    record.hasUnsupportedGeometry = spheres || boxes || faces || lines || shadowFaces;
    return true;
}

} // namespace detail

// Records are replaced only when every entry in the archive validates.
inline bool Parse(std::span<const std::uint8_t> bytes, std::vector<Record>& records,
                  ParseError* error = nullptr) {
    using namespace detail;
    std::vector<Record> parsed;
    std::size_t offset = 0;
    const auto fail = [&](const char* message) {
        if (error) *error = {offset, message};
        return false;
    };
    if (bytes.empty()) return fail("empty COL archive");
    while (offset < bytes.size()) {
        const auto remaining = bytes.subspan(offset);
        if (remaining.size() < 8) return fail("truncated COL record header");
        if (remaining[0] != 'C' || remaining[1] != 'O' || remaining[2] != 'L') {
            return fail("unknown COL record magic");
        }

        Record record;
        switch (remaining[3]) {
        case 'L': record.version = 1; break;
        case '2': record.version = 2; break;
        case '3': record.version = 3; break;
        default: return fail("unsupported COL version");
        }
        const auto size = ReadU32(remaining, 4);
        if (size < 64 || size > remaining.size() - 8) return fail("invalid COL record size");
        const auto encoded = remaining.first(static_cast<std::size_t>(size) + 8);
        if (!DecodeName(encoded.subspan(8, 22), record.modelName)) return fail("invalid COL model name");

        const auto body = encoded.subspan(32);
        record.bounds = record.version == 1
            ? Bounds{ReadVec3(body, 16), ReadVec3(body, 28), ReadVec3(body, 4), ReadFloat(body, 0)}
            : Bounds{ReadVec3(body, 0), ReadVec3(body, 12), ReadVec3(body, 24), ReadFloat(body, 36)};
        if (!ValidBounds(record.bounds)) return fail("invalid COL AABB or sphere");

        if (record.version == 1) {
            if (!ParseClassic(body, record)) return fail("invalid classic COL primitive payload");
        } else if (!ParseCompressedBounds(encoded, record)) {
            return fail("invalid compressed COL header");
        }
        parsed.push_back(std::move(record));
        offset += encoded.size();
    }
    records = std::move(parsed);
    if (error) *error = {};
    return true;
}

} // namespace vegetation_ipl::col
