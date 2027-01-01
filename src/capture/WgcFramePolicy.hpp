#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>

namespace wgc::policy {

constexpr std::size_t kMaxFrameBytes = 64u * 1024u * 1024u;
constexpr std::int64_t kMaxFrameAge100ns = 10000000;  // One second.

inline bool validBgraSize(std::uint32_t width, std::uint32_t height,
                          std::uint32_t stride) {
    return width != 0 && height != 0 && width <= kMaxFrameBytes / 4 &&
           stride == width * 4 &&
           static_cast<std::uint64_t>(stride) * height <= kMaxFrameBytes;
}

inline bool freshUndelivered(std::uint64_t frameId,
                             std::uint64_t consumedFrameId,
                             std::int64_t captured100ns,
                             std::int64_t now100ns) {
    return frameId > consumedFrameId && captured100ns > 0 &&
           now100ns >= captured100ns &&
           now100ns - captured100ns <= kMaxFrameAge100ns;
}

struct Representation {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::uint32_t maxWidth = 0;
    std::uint32_t maxHeight = 0;
    std::uint32_t flags = 0;  // Omission is a transport flag, not content.
};

inline bool sameRepresentation(const Representation& a,
                               const Representation& b) {
    return a.width == b.width && a.height == b.height &&
           a.stride == b.stride && a.maxWidth == b.maxWidth &&
           a.maxHeight == b.maxHeight && a.flags == b.flags;
}

inline bool exactPixels(const Representation& current,
                        const std::uint8_t* pixels, std::size_t size,
                        const Representation& delivered,
                        const std::uint8_t* deliveredPixels,
                        std::size_t deliveredSize) {
    return validBgraSize(current.width, current.height, current.stride) &&
           sameRepresentation(current, delivered) &&
           size == static_cast<std::size_t>(current.stride) * current.height &&
           size == deliveredSize && pixels && deliveredPixels &&
           std::memcmp(pixels, deliveredPixels, size) == 0;
}

inline std::uint32_t nextUnchangedCount(bool equal, std::uint32_t previous) {
    if (!equal) return 0;
    return previous == std::numeric_limits<std::uint32_t>::max()
               ? previous
               : previous + 1;
}

inline std::uint64_t contentHash(const Representation& representation,
                                 const std::uint8_t* pixels,
                                 std::size_t size) {
    // A full-output identifier, never proof of equality (exactPixels is).
    std::uint64_t hash = 1469598103934665603ull;
    const auto add = [&hash](std::uint8_t byte) {
        hash ^= byte;
        hash *= 1099511628211ull;
    };
    for (const auto value : {representation.width, representation.height,
                             representation.stride}) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            add(static_cast<std::uint8_t>(value >> shift));
        }
    }
    for (std::size_t index = 0; index < size; ++index) add(pixels[index]);
    return hash;
}

}  // namespace wgc::policy
