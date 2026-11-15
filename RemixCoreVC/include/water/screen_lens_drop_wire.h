// Copyright 2026 Remix Plus contributors
// SPDX-License-Identifier: MIT
#pragma once
#include <charconv>
#include <cstdint>
#include <string>

namespace screenlenswire {
template<typename T> inline void append(std::string& wire, T value) {
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    wire.push_back(' ');
    wire.append(buffer, result.ptr);
}
inline void appendDrop(std::string& records, uint32_t id, uint32_t kind, float u, float v,
    float radiusX, float radiusY, float opacity, uint32_t variant) {
    append(records,id); append(records,kind); append(records,u); append(records,v);
    append(records,radiusX); append(records,radiusY);
    records += " 0 1"; append(records,opacity); append(records,variant);
}
inline std::string makeFrame(uint64_t epoch, uint64_t sequence, uint32_t gameFrame, uint32_t gameTime,
    bool paused, uint32_t width, uint32_t height, uint32_t kinds, uint32_t count, const std::string& records) {
    std::string wire;
    wire.reserve(records.size() + 128);
    wire = "1";
    append(wire,epoch); append(wire,sequence); append(wire,gameFrame); append(wire,gameTime);
    append(wire,uint32_t(paused)); append(wire,width); append(wire,height); append(wire,kinds); append(wire,count);
    wire += records;
    return wire;
}
}
