#pragma once

#include <cstdint>

namespace wgc {

constexpr std::uint32_t kMagic = 0x31434757;  // "WGC1" in little-endian
constexpr std::uint16_t kVersion = 1;

enum class MessageType : std::uint16_t {
    Hello = 1,
    Capture = 2,
    Reset = 3,
    Bye = 4,
    Response = 0x8001,
};

enum class CaptureState : std::uint32_t {
    Live = 0,
    Stale = 1,
    Blank = 2,
    Unavailable = 3,
    Minimized = 4,
    Closed = 5,
};

enum class PixelFormat : std::uint32_t {
    Bgra8 = 1,
};

constexpr std::uint32_t kCaptureFlagNoCursor = 1u << 0;
constexpr std::uint32_t kCaptureFlagAllowRestore = 1u << 1;
// Opt-in: pixels may be omitted only for a fresh Live frame exactly equal
// (all BGRA bytes and representation dimensions/options) to the last pixels
// delivered by this session. Callers without a matching visual cache must
// leave this flag clear; unrelated screenshot requests may change the baseline.
constexpr std::uint32_t kCaptureFlagOmitUnchangedPixels = 1u << 2;

#pragma pack(push, 1)
struct MessageHeader {
    std::uint32_t magic = kMagic;
    std::uint16_t version = kVersion;
    std::uint16_t type = 0;
    std::uint32_t requestId = 0;
    std::uint32_t payloadSize = 0;
};

struct CaptureRequest {
    std::uint32_t processId = 0;
    std::uint64_t windowHint = 0;
    std::uint32_t timeoutMs = 500;
    std::uint32_t flags = kCaptureFlagNoCursor;
    std::uint32_t maxWidth = 960;
    std::uint32_t maxHeight = 540;
};

struct CaptureResponse {
    std::uint32_t state =
        static_cast<std::uint32_t>(CaptureState::Unavailable);
    std::int32_t hresult = 0;
    std::uint64_t window = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::uint32_t format = static_cast<std::uint32_t>(PixelFormat::Bgra8);
    std::uint64_t frameId = 0;
    std::uint64_t qpc = 0;  // WGC source timestamp in QPC ticks, not readback time.
    std::uint64_t contentHash = 0;  // Full output bytes/dimensions; not equality proof.
    std::uint32_t blackPermille = 0;
    std::uint32_t unchangedCount = 0;  // Saturating equal-delivery count, not frame count.
    std::uint32_t imageBytes = 0;
};
#pragma pack(pop)

static_assert(sizeof(MessageHeader) == 16, "WGC header layout changed");
static_assert(sizeof(CaptureRequest) == 28, "WGC request layout changed");
static_assert(sizeof(CaptureResponse) == 68, "WGC response layout changed");

}  // namespace wgc
