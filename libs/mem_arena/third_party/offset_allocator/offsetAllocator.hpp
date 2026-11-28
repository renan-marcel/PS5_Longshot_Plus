// (C) Sebastian Aaltonen 2023
// MIT License (see https://github.com/sebbbi/OffsetAllocator)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#pragma once

#include <cstdint>

namespace OffsetAllocator {

using uint8 = std::uint8_t;
using uint16 = std::uint16_t;
using uint32 = std::uint32_t;

static constexpr uint32 NUM_TOP_BINS = 32;
static constexpr uint32 BINS_PER_LEAF = 8;
static constexpr uint32 TOP_BINS_INDEX_SHIFT = 3;
static constexpr uint32 LEAF_BINS_INDEX_MASK = 0x7;
static constexpr uint32 NUM_LEAF_BINS = NUM_TOP_BINS * BINS_PER_LEAF;

using NodeIndex = uint32;

struct Allocation {
    uint32 offset = NO_SPACE;
    uint32 metadata = NO_SPACE;

    static constexpr uint32 NO_SPACE = 0xffffffffu;
};

struct StorageReport {
    uint32 totalFreeSpace = 0;
    uint32 largestFreeRegion = 0;
};

struct StorageReportFull {
    struct Region {
        uint32 size = 0;
        uint32 count = 0;
    };

    Region freeRegions[NUM_LEAF_BINS]{};
};

class Allocator {
public:
    Allocator(uint32 size, uint32 maxAllocs = 128 * 1024);
    Allocator(Allocator&& other) noexcept;
    Allocator& operator=(Allocator&& other) noexcept;
    Allocator(const Allocator&) = delete;
    Allocator& operator=(const Allocator&) = delete;
    ~Allocator();

    void reset();

    Allocation allocate(uint32 size);
    void free(Allocation allocation);

    uint32 allocationSize(Allocation allocation) const;
    StorageReport storageReport() const;
    StorageReportFull storageReportFull() const;

private:
    uint32 insertNodeIntoBin(uint32 size, uint32 dataOffset);
    void removeNodeFromBin(uint32 nodeIndex);

    struct Node {
        static constexpr NodeIndex unused = 0xffffffffu;

        uint32 dataOffset = 0;
        uint32 dataSize = 0;
        NodeIndex binListPrev = unused;
        NodeIndex binListNext = unused;
        NodeIndex neighborPrev = unused;
        NodeIndex neighborNext = unused;
        bool used = false;
    };

    uint32 m_size = 0;
    uint32 m_maxAllocs = 0;
    uint32 m_freeStorage = 0;

    uint32 m_usedBinsTop = 0;
    uint8 m_usedBins[NUM_TOP_BINS]{};
    NodeIndex m_binIndices[NUM_LEAF_BINS]{};

    Node* m_nodes = nullptr;
    NodeIndex* m_freeNodes = nullptr;
    uint32 m_freeCount = 0;
};

} // namespace OffsetAllocator
