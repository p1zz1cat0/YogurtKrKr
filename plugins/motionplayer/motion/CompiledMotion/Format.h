//
// Relocatable read-only Motion Image wire format, record definitions, section
// list, and pure CRC-32C checksum helper.
//
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif

#include "../../player/PlayerCurves.h"
#include "../MotionChannels.h"
#include "../RoutedTransition.h"

namespace motion::detail {

    using ImageFingerprint = std::array<std::uint8_t, 32>;

    inline constexpr std::array<char, 8> kImageMagic{
        'Y', 'M', 'O', 'T', 'I', 'M', 'G', '\0'
    };
    inline constexpr std::uint32_t kImageFormatVersion = 1u;
    inline constexpr std::uint32_t kImageCompilerSemanticVersion = 1u;
    inline constexpr std::uint32_t kImageByteOrderTag = 0x01020304u;
    inline constexpr std::uint32_t kImageFlagHasTimelineList = 1u << 0;
    inline constexpr std::uint32_t kImageKnownFlagsMask =
        kImageFlagHasTimelineList;

    // Limits defend validation and mmap mapping against corrupt or crafted
    // inputs.
    inline constexpr std::uint64_t kMaxImageBytes =
        256ull * 1024ull * 1024ull;
    inline constexpr std::uint32_t kMaxStringPoolBytes =
        64u * 1024u * 1024u;
    inline constexpr std::uint32_t kMaxSectionElements =
        16u * 1024u * 1024u;
    inline constexpr std::uint32_t kMaxClipNodes = 262144u;
    inline constexpr std::uint32_t kInvalidIndex = UINT32_MAX;
    inline constexpr std::size_t kSectionAlignment = 8u;

    static_assert(std::endian::native == std::endian::little,
                  "Motion Image wire format requires little-endian host");

    struct SectionDesc {
        std::uint32_t offset = 0; // 8-byte aligned offset from file start.
        std::uint32_t count = 0;
        std::uint32_t byteSize = 0; // Must equal count * elementSize.
        std::uint32_t reserved = 0;
    };
    static_assert(sizeof(SectionDesc) == 16);

    struct ScreenSizeRecord {
        double originX = 0.0;
        double originY = 0.0;
        double width = 0.0;
        double height = 0.0;
    };
    static_assert(sizeof(ScreenSizeRecord) == 32);

    struct StringRef {
        std::uint32_t offset = 0; // Relative to StringPool start.
        std::uint32_t length = 0; // Excludes trailing '\0'.
    };
    static_assert(sizeof(StringRef) == 8);

    struct Range32 {
        std::uint32_t first = 0;
        std::uint32_t end = 0; // Half-open [first, end).
    };
    static_assert(sizeof(Range32) == 8);

    // Entries in an index section are strictly sorted by unsigned UTF-8 byte
    // order with no duplicate labels.
    struct LabelIndexEntry {
        StringRef label;
        std::uint32_t targetIndex = 0;
        std::uint32_t reserved = 0;
    };
    static_assert(sizeof(LabelIndexEntry) == 16);

    // Event type values: 0 = Action, 1 = Sync.
    struct EventRecord {
        std::uint8_t type = 0;
        std::uint8_t pad[7]{};
        double time = 0.0;
        StringRef action;
        StringRef layer;
    };
    static_assert(sizeof(EventRecord) == 32);

    // ControllerRole values: 0 = Other, 1 = Label, 2 = TalkLabel.
    struct VariableRecord {
        StringRef label;
        Range32 frames;
        double minValue = 0.0;
        double maxValue = 0.0;
        std::int32_t controllerType = -1;
        std::uint8_t controllerRole = 0;
        std::uint8_t mirrored = 0;
        std::uint8_t listed = 0;
        std::uint8_t pad0 = 0;
        std::uint32_t selectorIndex = kInvalidIndex;
        std::uint32_t routedGraphIndex = kInvalidIndex;
        std::uint32_t reserved0 = 0;
        std::uint32_t reserved1 = 0;
    };
    static_assert(sizeof(VariableRecord) == 56);

    struct VariableFrameRecord {
        StringRef label;
        double value = 0.0;
    };
    static_assert(sizeof(VariableFrameRecord) == 16);

    struct SelectorRecord {
        std::uint32_t variable = 0;
        std::uint32_t reserved = 0;
        Range32 options;
    };
    static_assert(sizeof(SelectorRecord) == 16);

    struct SelectorOptionRecord {
        std::uint32_t variable = 0;
        std::uint32_t reserved = 0;
        double offValue = 0.0;
        double onValue = 0.0;
    };
    static_assert(sizeof(SelectorOptionRecord) == 24);

    struct ClampRecord {
        std::int32_t type = 0;
        std::uint32_t variableLr = 0;
        std::uint32_t variableUd = 0;
        std::uint32_t reserved = 0;
        double minValue = 0.0;
        double maxValue = 0.0;
    };
    static_assert(sizeof(ClampRecord) == 32);

    struct TimelineControlRecord {
        double loopBegin = -1.0;
        double loopEnd = -1.0;
        double lastTime = -1.0;
        Range32 tracks;
    };
    static_assert(sizeof(TimelineControlRecord) == 32);

    struct TimelineTrackRecord {
        std::uint32_t variable = 0;
        std::uint8_t instantVariable = 0;
        std::uint8_t pad[3]{};
        Range32 frames;
    };
    static_assert(sizeof(TimelineTrackRecord) == 16);

    struct TimelineFrameRecord {
        double time = 0.0;
        double easingWeight = 1.0;
        float value = 0.0f;
        std::uint8_t isTypeZero = 1;
        std::uint8_t pad[3]{};
    };
    static_assert(sizeof(TimelineFrameRecord) == 24);

    struct RoutedGraphRecord {
        Range32 edges;
        Range32 nodeGroups;
    };
    static_assert(sizeof(RoutedGraphRecord) == 16);

    struct ClipRecord {
        StringRef owner;
        StringRef label;
        double totalFrames = 0.0;
        double loopTime = -1.0;
        Range32 nodes;
        Range32 nodeIndex;
        Range32 drawOrder;
        Range32 parameters;
        Range32 sourceCandidates;
        Range32 frames;
        Range32 masks;
        Range32 particleSettings;
        std::int32_t defaultAxis = -1;
        std::uint32_t reserved = 0;
    };
    static_assert(sizeof(ClipRecord) == 104);

    // `frames` and `masks` are global ranges contained in the parent clip's
    // ranges. `particleSettingsIndex` is clip-local (-1 or < clip count).
    struct NodeRecord {
        StringRef layerName;
        std::int32_t parentIndex = -1;
        std::int32_t nodeType = 0;
        std::int32_t coordinateMode = 0;
        std::int32_t parameterizeIndex = -1;
        std::int32_t objTriPriority = 0;
        std::int32_t inheritFlags = 0x1FC;
        std::int32_t transformOrder[4] = { 0, 1, 2, 3 };
        std::int32_t meshType = 0;
        std::int32_t meshFlags = 0;
        std::int32_t meshDivision = 0;
        std::int32_t stencilTypeBase = 0;
        std::int32_t shapeType = 0;
        std::int32_t anchorType = 0;
        std::int32_t forcedPriorDraw = 0;
        std::int32_t particleSettingsIndex = -1;
        Range32 frames;
        Range32 masks;
        std::uint8_t groundCorrection = 0;
        std::uint8_t hasSource = 0;
        std::uint8_t isStructuralGroup = 0;
        std::uint8_t holdsFirstFrame = 0;
        std::uint8_t pad[4]{};
    };
    static_assert(sizeof(NodeRecord) == 104);

    struct ParameterAxisRecord {
        StringRef id;
        double rangeBegin = 0.0;
        double rangeEnd = 0.0;
        double rangeScale = 1.0;
        std::uint8_t discretization = 0;
        std::uint8_t pad[7]{};
    };
    static_assert(sizeof(ParameterAxisRecord) == 40);

    // `node` is a clip-local node index, or -1 when another Player owns it.
    struct MaskRefRecord {
        StringRef label;
        std::int32_t node = -1;
        std::uint32_t reserved = 0;
    };
    static_assert(sizeof(MaskRefRecord) == 16);

    struct ParticleSettingsRecord {
        std::int32_t particleType = 0;
        std::int32_t particleMaxNum = 0;
        std::int32_t particleInheritVelocity = 0;
        std::int32_t particleFlyDirection = 0;
        std::int32_t particleApplyZoomToVelocity = 0;
        std::uint8_t particleInheritAngle = 0;
        std::uint8_t particleDeleteOutside = 0;
        std::uint8_t particleTriVolume = 0;
        std::uint8_t pad0 = 0;
        double particleAccelRatio = 0.0;
    };
    static_assert(sizeof(ParticleSettingsRecord) == 32);

    struct FrameRecord {
        double time = 0.0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        double ox = 0.0;
        double oy = 0.0;
        double opacity = 1.0;
        double angle = 0.0;
        double scaleX = 1.0;
        double scaleY = 1.0;
        double slantX = 0.0;
        double slantY = 0.0;
        std::uint32_t packedColors[4] = { 0xFF808080u, 0xFF808080u,
                                          0xFF808080u, 0xFF808080u };
        std::int32_t type = 0; // 0 = invisible, 2 = static, 3 = interpolate.
        std::int32_t blendMode = 16;
        std::int32_t source = 0; // Index into Sources; 0 is empty string.
        std::uint32_t meshIndex = kInvalidIndex;
        std::uint32_t curvesIndex = kInvalidIndex;
        std::uint32_t subMotionIndex = kInvalidIndex;
        std::uint32_t particleIndex = kInvalidIndex;
        std::uint8_t visible = 0;
        std::uint8_t hasSync = 0;
        std::uint8_t flipX = 0;
        std::uint8_t flipY = 0;

        [[nodiscard]] bool interpolates() const noexcept {
            return visible != 0 && type == 3;
        }
    };
    static_assert(sizeof(FrameRecord) == 144);

    struct EasingCurvesRecord {
        Range32 cccX;
        Range32 cccY;
        Range32 accX;
        Range32 accY;
        Range32 zccX;
        Range32 zccY;
        Range32 sccX;
        Range32 sccY;
        Range32 cpX;
        Range32 cpY;
        Range32 cpT;
        Range32 cpSegments;
    };
    static_assert(sizeof(EasingCurvesRecord) == 96);

    struct SubMotionPayloadRecord {
        double motionDofst = 0.0;
        double motionTimeOffset = 0.0;
        std::int32_t motionFlags = 0;
        std::int32_t motionDt = 0;
        std::int32_t motionTarget = -1; // Clip-local node index or -1.
        std::uint8_t motionDocmpl = 0;
        std::uint8_t pad[3]{};
    };
    static_assert(sizeof(SubMotionPayloadRecord) == 32);

    struct ParticlePayloadRecord {
        double prtFmin = 10.0;
        double prtF = 10.0;
        double prtVmin = 0.0;
        double prtV = 0.0;
        double prtAmin = 0.0;
        double prtA = 0.0;
        double prtZmin = 1.0;
        double prtZ = 1.0;
        double prtRange = 0.0;
        std::int32_t prtTrigger = 0;
        std::uint32_t reserved = 0;
        Range32 motions; // Slice into ParticleMotions (indices into Sources).
    };
    static_assert(sizeof(ParticlePayloadRecord) == 88);

    // The one list of image sections: member name and element type. The order
    // of this list is the order on the wire.
#define MOTION_IMAGE_SECTIONS(X)                                               \
    X(stringPool, std::uint8_t)                                                \
    X(sources, StringRef)                                                      \
    X(events, EventRecord)                                                     \
    X(variables, VariableRecord)                                               \
    X(variableFrames, VariableFrameRecord)                                     \
    X(variableIndex, LabelIndexEntry)                                          \
    X(listedLabels, StringRef)                                                 \
    X(fixedOutputs, std::uint32_t)                                             \
    X(talkInputs, std::uint32_t)                                               \
    X(selectors, SelectorRecord)                                               \
    X(selectorOptions, SelectorOptionRecord)                                   \
    X(clamps, ClampRecord)                                                     \
    X(timelines, TimelineControlRecord)                                        \
    X(timelineIndex, LabelIndexEntry)                                          \
    X(timelineTracks, TimelineTrackRecord)                                     \
    X(timelineFrames, TimelineFrameRecord)                                     \
    X(mainTimelineLabels, StringRef)                                           \
    X(diffTimelineLabels, StringRef)                                           \
    X(routedGraphs, RoutedGraphRecord)                                         \
    X(routedEdges, routed::RoutedEdgeRecord)                                   \
    X(routedNodeGroups, routed::RoutedNodeGroupRange)                          \
    X(routedNodeValues, float)                                                 \
    X(clips, ClipRecord)                                                       \
    X(clipIndex, LabelIndexEntry)                                              \
    X(nodes, NodeRecord)                                                       \
    X(nodeIndex, LabelIndexEntry)                                              \
    X(drawOrder, std::uint32_t)                                                \
    X(parameters, ParameterAxisRecord)                                         \
    X(masks, MaskRefRecord)                                                    \
    X(particleSettings, ParticleSettingsRecord)                                \
    X(clipSources, std::uint32_t)                                              \
    X(frames, FrameRecord)                                                     \
    X(meshes, MeshPatch)                                                       \
    X(curves, EasingCurvesRecord)                                              \
    X(splineSegments, motion::internal::SplineSegmentRecord)                   \
    X(curveValues, double)                                                     \
    X(subMotions, SubMotionPayloadRecord)                                      \
    X(particles, ParticlePayloadRecord)                                        \
    X(particleMotions, std::uint32_t)

    enum class SectionId : std::uint32_t {
#define X(name, T) name,
        MOTION_IMAGE_SECTIONS(X)
#undef X
            Count
    };

    inline constexpr std::uint32_t kSectionCount =
        static_cast<std::uint32_t>(SectionId::Count);

    // One table for each section. The builder uses vectors. The reader uses
    // read-only spans.
    template <template <class> class Table>
    struct ImageSections {
#define X(name, T)                                                             \
    static_assert(std::is_trivially_copyable_v<T> &&                           \
                  std::is_standard_layout_v<T> &&                              \
                  alignof(T) <= kSectionAlignment);                            \
    Table<T> name;
        MOTION_IMAGE_SECTIONS(X)
#undef X

        // Calls visit(id, table) for each section in wire order.
        template <class Self, class Visit>
        static void forEach(Self &self, Visit &&visit) {
#define X(name, T) visit(SectionId::name, self.name);
            MOTION_IMAGE_SECTIONS(X)
#undef X
        }
    };

    template <class T>
    using SectionVector = std::vector<T>;
    template <class T>
    using SectionSpan = std::span<const T>;
    using ImageTables = ImageSections<SectionSpan>;

    template <class T>
    inline constexpr std::uint32_t kMaxElements =
        std::is_same_v<T, std::uint8_t> ? kMaxStringPoolBytes
                                        : kMaxSectionElements;

    struct ImageHeader {
        char magic[8]{};
        std::uint32_t formatVersion = kImageFormatVersion;
        std::uint32_t byteOrderTag = kImageByteOrderTag;
        std::uint32_t headerSize = 0;
        std::uint32_t flags = 0;
        std::uint64_t totalSize = 0;
        std::uint32_t payloadCrc32 = 0;
        std::int32_t rootType = -1;
        std::int32_t skippedItems = 0;
        std::uint32_t sectionCount = kSectionCount;
        ScreenSizeRecord screenSize;
        std::uint8_t sourceFingerprint[32]{};
        std::uint32_t reserved0 = 0;
        std::uint32_t reserved1 = 0;
        SectionDesc sections[kSectionCount]{};
    };
    static_assert(std::is_trivially_copyable_v<ImageHeader>);
    static_assert(std::is_standard_layout_v<ImageHeader>);
    static_assert(sizeof(ImageHeader) == 120 + kSectionCount * 16);
    static_assert(sizeof(ImageHeader) % kSectionAlignment == 0);

    [[nodiscard]] inline std::string_view
    stringAt(std::span<const std::uint8_t> pool, StringRef ref) noexcept {
        if(ref.length == 0) {
            return {};
        }
        return {
            reinterpret_cast<const char *>(pool.data() + ref.offset),
            ref.length
        };
    }

    [[nodiscard]] constexpr std::size_t
    alignUp8(std::size_t value) noexcept {
        return (value + (kSectionAlignment - 1u)) & ~(kSectionAlignment - 1u);
    }

    namespace crc32c_detail {
        inline constexpr std::uint32_t kPoly = 0x82F63B78u;

        inline constexpr std::array<std::array<std::uint32_t, 256>, 8>
        makeSliceBy8Tables() noexcept {
            std::array<std::array<std::uint32_t, 256>, 8> tables{};
            for(std::uint32_t i = 0; i < 256; ++i) {
                std::uint32_t c = i;
                for(int bit = 0; bit < 8; ++bit) {
                    c = (c & 1u) ? ((c >> 1) ^ kPoly) : (c >> 1);
                }
                tables[0][i] = c;
            }
            for(std::size_t t = 1; t < 8; ++t) {
                for(std::uint32_t i = 0; i < 256; ++i) {
                    const std::uint32_t prev = tables[t - 1][i];
                    tables[t][i] = (prev >> 8) ^ tables[0][prev & 0xFFu];
                }
            }
            return tables;
        }

        inline constexpr auto kTables = makeSliceBy8Tables();
    } // namespace crc32c_detail

    // Deterministic Castagnoli CRC-32C (polynomial 0x82F63B78). Hardware
    // accelerated on ARMv8 CRC32 hosts and slice-by-8 elsewhere; both paths
    // yield bit-identical values.
    [[nodiscard]] inline std::uint32_t
    computePayloadCrc32c(std::span<const std::uint8_t> data) noexcept {
        std::uint32_t crc = 0xFFFFFFFFu;
        const std::uint8_t *ptr = data.data();
        std::size_t remaining = data.size();

#if defined(__ARM_FEATURE_CRC32)
        while(remaining >= 8) {
            std::uint64_t word = 0;
            std::memcpy(&word, ptr, sizeof(word));
            crc = __crc32cd(crc, word);
            ptr += 8;
            remaining -= 8;
        }
        if(remaining >= 4) {
            std::uint32_t word = 0;
            std::memcpy(&word, ptr, sizeof(word));
            crc = __crc32cw(crc, word);
            ptr += 4;
            remaining -= 4;
        }
        if(remaining >= 2) {
            std::uint16_t word = 0;
            std::memcpy(&word, ptr, sizeof(word));
            crc = __crc32ch(crc, word);
            ptr += 2;
            remaining -= 2;
        }
        if(remaining != 0) {
            crc = __crc32cb(crc, *ptr);
        }
#else
        const auto &t = crc32c_detail::kTables;
        while(remaining >= 8) {
            std::uint32_t lo = 0;
            std::uint32_t hi = 0;
            std::memcpy(&lo, ptr, sizeof(lo));
            std::memcpy(&hi, ptr + 4, sizeof(hi));
            crc ^= lo;
            crc = t[7][crc & 0xFFu] ^ t[6][(crc >> 8) & 0xFFu] ^
                t[5][(crc >> 16) & 0xFFu] ^ t[4][(crc >> 24) & 0xFFu] ^
                t[3][hi & 0xFFu] ^ t[2][(hi >> 8) & 0xFFu] ^
                t[1][(hi >> 16) & 0xFFu] ^ t[0][(hi >> 24) & 0xFFu];
            ptr += 8;
            remaining -= 8;
        }
        while(remaining != 0) {
            crc = (crc >> 8) ^ t[0][(crc ^ *ptr) & 0xFFu];
            ++ptr;
            --remaining;
        }
#endif
        return ~crc;
    }

} // namespace motion::detail
