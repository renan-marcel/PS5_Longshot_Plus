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

#include "offsetAllocator.hpp"

#include <cassert>
#include <cstring>

namespace OffsetAllocator {
namespace {

inline uint32 lzcnt_nonzero(uint32 v) {
    return static_cast<uint32>(__builtin_clz(v));
}

inline uint32 tzcnt_nonzero(uint32 v) {
    return static_cast<uint32>(__builtin_ctz(v));
}

namespace SmallFloat {

static constexpr uint32 MANTISSA_BITS = 3;
static constexpr uint32 MANTISSA_VALUE = 1u << MANTISSA_BITS;
static constexpr uint32 MANTISSA_MASK = MANTISSA_VALUE - 1u;

// Bin sizes follow floating point (exponent + mantissa) distribution.
// 3-bit mantissa gives 8 sub-bins per power-of-2 bucket.
inline uint32 uintToFloatRoundUp(uint32 size) {
    uint32 exp = 0;
    uint32 mantissa = 0;

    if (size < MANTISSA_VALUE) {
        mantissa = size;
    } else {
        uint32 leadingZeros = lzcnt_nonzero(size);
        uint32 highestSetBit = 31u - leadingZeros;

        uint32 mantissaStartBit = highestSetBit - MANTISSA_BITS;
        exp = mantissaStartBit + 1u;
        mantissa = (size >> mantissaStartBit) & MANTISSA_MASK;

        uint32 lowBitsMask = (1u << mantissaStartBit) - 1u;
        if ((size & lowBitsMask) != 0) {
            mantissa++;
        }
    }

    return (exp << MANTISSA_BITS) + mantissa;
}

inline uint32 uintToFloatRoundDown(uint32 size) {
    uint32 exp = 0;
    uint32 mantissa = 0;

    if (size < MANTISSA_VALUE) {
        mantissa = size;
    } else {
        uint32 leadingZeros = lzcnt_nonzero(size);
        uint32 highestSetBit = 31u - leadingZeros;

        uint32 mantissaStartBit = highestSetBit - MANTISSA_BITS;
        exp = mantissaStartBit + 1u;
        mantissa = (size >> mantissaStartBit) & MANTISSA_MASK;
    }

    return (exp << MANTISSA_BITS) | mantissa;
}

inline uint32 floatToUint(uint32 floatValue) {
    uint32 exponent = floatValue >> MANTISSA_BITS;
    uint32 mantissa = floatValue & MANTISSA_MASK;
    if (exponent == 0) {
        return mantissa;
    }
    return (mantissa | MANTISSA_VALUE) << (exponent - 1u);
}

} // namespace SmallFloat

inline uint32 findLowestSetBitAfter(uint32 bitMask, uint32 startBitIndex) {
    if (startBitIndex >= 32u) {
        return Allocation::NO_SPACE;
    }
    uint32 maskBeforeStartIndex = (1u << startBitIndex) - 1u;
    uint32 maskAfterStartIndex = ~maskBeforeStartIndex;
    uint32 bitsAfter = bitMask & maskAfterStartIndex;
    if (bitsAfter == 0) {
        return Allocation::NO_SPACE;
    }
    return tzcnt_nonzero(bitsAfter);
}

} // namespace

Allocator::Allocator(uint32 size, uint32 maxAllocs)
    : m_size(size), m_maxAllocs(maxAllocs) {
    reset();
}

Allocator::Allocator(Allocator&& other) noexcept
    : m_size(other.m_size),
      m_maxAllocs(other.m_maxAllocs),
      m_freeStorage(other.m_freeStorage),
      m_usedBinsTop(other.m_usedBinsTop),
      m_nodes(other.m_nodes),
      m_freeNodes(other.m_freeNodes),
      m_freeCount(other.m_freeCount) {
    std::memcpy(m_usedBins, other.m_usedBins, sizeof(m_usedBins));
    std::memcpy(m_binIndices, other.m_binIndices, sizeof(m_binIndices));

    other.m_nodes = nullptr;
    other.m_freeNodes = nullptr;
    other.m_freeCount = 0;
    other.m_freeStorage = 0;
    other.m_usedBinsTop = 0;
    other.m_maxAllocs = 0;
    other.m_size = 0;
}

Allocator& Allocator::operator=(Allocator&& other) noexcept {
    if (this == &other) {
        return *this;
    }

    delete[] m_nodes;
    delete[] m_freeNodes;

    m_size = other.m_size;
    m_maxAllocs = other.m_maxAllocs;
    m_freeStorage = other.m_freeStorage;
    m_usedBinsTop = other.m_usedBinsTop;
    std::memcpy(m_usedBins, other.m_usedBins, sizeof(m_usedBins));
    std::memcpy(m_binIndices, other.m_binIndices, sizeof(m_binIndices));
    m_nodes = other.m_nodes;
    m_freeNodes = other.m_freeNodes;
    m_freeCount = other.m_freeCount;

    other.m_nodes = nullptr;
    other.m_freeNodes = nullptr;
    other.m_freeCount = 0;
    other.m_freeStorage = 0;
    other.m_usedBinsTop = 0;
    other.m_maxAllocs = 0;
    other.m_size = 0;

    return *this;
}

Allocator::~Allocator() {
    delete[] m_nodes;
    delete[] m_freeNodes;
}

void Allocator::reset() {
    m_freeStorage = 0;
    m_usedBinsTop = 0;
    m_freeCount = m_maxAllocs;

    for (uint32 i = 0; i < NUM_TOP_BINS; i++) {
        m_usedBins[i] = 0;
    }

    for (uint32 i = 0; i < NUM_LEAF_BINS; i++) {
        m_binIndices[i] = Node::unused;
    }

    delete[] m_nodes;
    delete[] m_freeNodes;
    m_nodes = nullptr;
    m_freeNodes = nullptr;

    if (m_maxAllocs > 0) {
        m_nodes = new Node[m_maxAllocs];
        m_freeNodes = new NodeIndex[m_maxAllocs];

        for (uint32 i = 0; i < m_maxAllocs; i++) {
            m_freeNodes[i] = m_maxAllocs - i - 1u;
        }
    }

    if (m_size > 0 && m_freeCount > 0) {
        insertNodeIntoBin(m_size, 0);
    }
}

Allocation Allocator::allocate(uint32 size) {
    if (m_freeCount == 0 || size == 0) {
        return {Allocation::NO_SPACE, Allocation::NO_SPACE};
    }

    uint32 minBinIndex = SmallFloat::uintToFloatRoundUp(size);

    uint32 minTopBinIndex = minBinIndex >> TOP_BINS_INDEX_SHIFT;
    uint32 minLeafBinIndex = minBinIndex & LEAF_BINS_INDEX_MASK;

    if (minTopBinIndex >= NUM_TOP_BINS) {
        return {Allocation::NO_SPACE, Allocation::NO_SPACE};
    }

    uint32 topBinIndex = minTopBinIndex;
    uint32 leafBinIndex = Allocation::NO_SPACE;

    if ((m_usedBinsTop & (1u << topBinIndex)) != 0) {
        leafBinIndex = findLowestSetBitAfter(m_usedBins[topBinIndex], minLeafBinIndex);
    }

    if (leafBinIndex == Allocation::NO_SPACE) {
        topBinIndex = findLowestSetBitAfter(m_usedBinsTop, minTopBinIndex + 1u);
        if (topBinIndex == Allocation::NO_SPACE) {
            return {Allocation::NO_SPACE, Allocation::NO_SPACE};
        }
        leafBinIndex = tzcnt_nonzero(m_usedBins[topBinIndex]);
    }

    uint32 binIndex = (topBinIndex << TOP_BINS_INDEX_SHIFT) | leafBinIndex;

    uint32 nodeIndex = m_binIndices[binIndex];
    Node& node = m_nodes[nodeIndex];
    uint32 nodeTotalSize = node.dataSize;
    node.dataSize = size;
    node.used = true;
    m_binIndices[binIndex] = node.binListNext;
    if (node.binListNext != Node::unused) {
        m_nodes[node.binListNext].binListPrev = Node::unused;
    }
    m_freeStorage -= nodeTotalSize;

    if (m_binIndices[binIndex] == Node::unused) {
        m_usedBins[topBinIndex] &= static_cast<uint8>(~(1u << leafBinIndex));
        if (m_usedBins[topBinIndex] == 0) {
            m_usedBinsTop &= ~(1u << topBinIndex);
        }
    }

    uint32 reminderSize = nodeTotalSize - size;
    if (reminderSize > 0) {
        uint32 newNodeIndex = insertNodeIntoBin(reminderSize, node.dataOffset + size);

        if (node.neighborNext != Node::unused) {
            m_nodes[node.neighborNext].neighborPrev = newNodeIndex;
        }
        m_nodes[newNodeIndex].neighborPrev = nodeIndex;
        m_nodes[newNodeIndex].neighborNext = node.neighborNext;
        node.neighborNext = newNodeIndex;
    }

    return {node.dataOffset, nodeIndex};
}

void Allocator::free(Allocation allocation) {
    if (allocation.metadata == Allocation::NO_SPACE || m_nodes == nullptr) {
        return;
    }

    uint32 nodeIndex = allocation.metadata;
    Node& node = m_nodes[nodeIndex];

    assert(node.used);

    uint32 offset = node.dataOffset;
    uint32 size = node.dataSize;

    NodeIndex neighborPrev = node.neighborPrev;
    NodeIndex neighborNext = node.neighborNext;

    if (neighborPrev != Node::unused && !m_nodes[neighborPrev].used) {
        Node& prevNode = m_nodes[neighborPrev];
        offset = prevNode.dataOffset;
        size += prevNode.dataSize;
        neighborPrev = prevNode.neighborPrev;
        removeNodeFromBin(node.neighborPrev);
    }

    if (neighborNext != Node::unused && !m_nodes[neighborNext].used) {
        Node& nextNode = m_nodes[neighborNext];
        size += nextNode.dataSize;
        neighborNext = nextNode.neighborNext;
        removeNodeFromBin(node.neighborNext);
    }

    node.used = false;
    node.neighborPrev = Node::unused;
    node.neighborNext = Node::unused;
    node.binListPrev = Node::unused;
    node.binListNext = Node::unused;
    m_freeNodes[m_freeCount++] = nodeIndex;

    uint32 combinedNodeIndex = insertNodeIntoBin(size, offset);

    if (neighborNext != Node::unused) {
        m_nodes[combinedNodeIndex].neighborNext = neighborNext;
        m_nodes[neighborNext].neighborPrev = combinedNodeIndex;
    }
    if (neighborPrev != Node::unused) {
        m_nodes[combinedNodeIndex].neighborPrev = neighborPrev;
        m_nodes[neighborPrev].neighborNext = combinedNodeIndex;
    }
}

uint32 Allocator::insertNodeIntoBin(uint32 size, uint32 dataOffset) {
    uint32 binIndex = SmallFloat::uintToFloatRoundDown(size);

    uint32 topBinIndex = binIndex >> TOP_BINS_INDEX_SHIFT;
    uint32 leafBinIndex = binIndex & LEAF_BINS_INDEX_MASK;

    if (m_binIndices[binIndex] == Node::unused) {
        m_usedBins[topBinIndex] |= static_cast<uint8>(1u << leafBinIndex);
        m_usedBinsTop |= 1u << topBinIndex;
    }

    NodeIndex topNodeIndex = m_binIndices[binIndex];
    assert(m_freeCount > 0);
    NodeIndex nodeIndex = m_freeNodes[--m_freeCount];

    m_nodes[nodeIndex] = Node{};
    m_nodes[nodeIndex].dataOffset = dataOffset;
    m_nodes[nodeIndex].dataSize = size;
    m_nodes[nodeIndex].binListNext = topNodeIndex;
    if (topNodeIndex != Node::unused) {
        m_nodes[topNodeIndex].binListPrev = nodeIndex;
    }
    m_binIndices[binIndex] = nodeIndex;

    m_freeStorage += size;

    return nodeIndex;
}

void Allocator::removeNodeFromBin(uint32 nodeIndex) {
    Node& node = m_nodes[nodeIndex];

    if (node.binListPrev != Node::unused) {
        m_nodes[node.binListPrev].binListNext = node.binListNext;
        if (node.binListNext != Node::unused) {
            m_nodes[node.binListNext].binListPrev = node.binListPrev;
        }
    } else {
        uint32 binIndex = SmallFloat::uintToFloatRoundDown(node.dataSize);

        uint32 topBinIndex = binIndex >> TOP_BINS_INDEX_SHIFT;
        uint32 leafBinIndex = binIndex & LEAF_BINS_INDEX_MASK;

        m_binIndices[binIndex] = node.binListNext;
        if (node.binListNext != Node::unused) {
            m_nodes[node.binListNext].binListPrev = Node::unused;
        }

        if (m_binIndices[binIndex] == Node::unused) {
            m_usedBins[topBinIndex] &= static_cast<uint8>(~(1u << leafBinIndex));
            if (m_usedBins[topBinIndex] == 0) {
                m_usedBinsTop &= ~(1u << topBinIndex);
            }
        }
    }

    node.binListPrev = Node::unused;
    node.binListNext = Node::unused;
    node.neighborPrev = Node::unused;
    node.neighborNext = Node::unused;
    m_freeNodes[m_freeCount++] = nodeIndex;

    m_freeStorage -= node.dataSize;
}

uint32 Allocator::allocationSize(Allocation allocation) const {
    if (allocation.metadata == Allocation::NO_SPACE || m_nodes == nullptr) {
        return 0;
    }
    return m_nodes[allocation.metadata].dataSize;
}

StorageReport Allocator::storageReport() const {
    uint32 largestFreeRegion = 0;
    uint32 freeStorage = 0;

    if (m_freeCount > 0) {
        freeStorage = m_freeStorage;
        if (m_usedBinsTop != 0) {
            uint32 topBinIndex = 31u - lzcnt_nonzero(m_usedBinsTop);
            uint32 leafBinIndex = 31u - lzcnt_nonzero(static_cast<uint32>(m_usedBins[topBinIndex]));
            largestFreeRegion = SmallFloat::floatToUint((topBinIndex << TOP_BINS_INDEX_SHIFT) | leafBinIndex);
            assert(freeStorage >= largestFreeRegion);
        }
    }

    return {freeStorage, largestFreeRegion};
}

StorageReportFull Allocator::storageReportFull() const {
    StorageReportFull report{};
    for (uint32 i = 0; i < NUM_LEAF_BINS; i++) {
        uint32 count = 0;
        NodeIndex nodeIndex = m_binIndices[i];
        while (nodeIndex != Node::unused) {
            nodeIndex = m_nodes[nodeIndex].binListNext;
            count++;
        }
        report.freeRegions[i] = {SmallFloat::floatToUint(i), count};
    }
    return report;
}

} // namespace OffsetAllocator
