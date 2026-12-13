// -*- C++ -*-
// Package:    EventFilter/Phase2PixelRawToDigi
// Class:      Phase2ITUnpackerKernels
// Description: Device code of Phase2ITRawToPixelProducer
// Maintainer: Si Hyun Jeon, shjeon@cern.ch

#include <type_traits>

#include <alpaka/alpaka.hpp>

#include "DataFormats/Phase2TrackerDigi/interface/Phase2ITChip.h"
#include "DataFormats/SiPixelClusterSoA/interface/ClusteringConstants.h"
#include "DataFormats/SiPixelDetId/interface/PixelChannelIdentifier.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2DAQFormatSpecification.h"
#include "FWCore/MessageLogger/interface/MessageLogger.h"
#include "FWCore/Utilities/interface/Exception.h"
#include "HeterogeneousCore/AlpakaInterface/interface/devices.h"
#include "HeterogeneousCore/AlpakaInterface/interface/workdivision.h"

#include "Phase2ITUnpackerKernels.h"

namespace ALPAKA_ACCELERATOR_NAMESPACE::Phase2ITUnpackerKernels {

  using namespace Phase2DAQFormatSpecification;

  ALPAKA_FN_ACC inline uint32_t readWord(const uint8_t* bytes, int wordIdx) {
    const uint8_t* p = bytes + wordIdx * BYTES_PER_WORD;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
  }

  // MSB-first reader over a byte buffer, as Phase2ITBitReader; a read past the end gives 0 and sets past
  struct BitReader {
    const uint8_t* bytes;
    uint32_t len;
    uint32_t pos = 0;
    bool past = false;

    ALPAKA_FN_ACC bool next() {
      const bool b = (bytes[pos >> 3] >> (7 - (pos & 7))) & 1;
      ++pos;
      return b;
    }
    ALPAKA_FN_ACC bool nextOr0() {
      if (pos < len)
        return next();
      past = true;
      return false;
    }
    ALPAKA_FN_ACC uint32_t bits(int n) {
      uint32_t r = 0;
      for (int i = 0; i < n; ++i)
        r = (r << 1) | (nextOr0() ? 1u : 0u);
      return r;
    }
    ALPAKA_FN_ACC bool atEnd() const { return pos >= len; }
    // nothing has run past the end and n more bits are left
    ALPAKA_FN_ACC bool has(uint32_t n) const { return !past && pos + n <= len; }
  };

  // The same reads from a 64-bit window refilled one 32-bit word at a time, loading nothing past the stream
  struct WindowReader {
    const uint32_t* words;
    uint32_t len;
    uint64_t win = 0;     // unread bits, the next one at bit 63
    uint32_t avail = 0;   // unread bits in win
    uint32_t loaded = 0;  // words put into win

    // a chip's stream starts on a word, so its words are 4-byte aligned
    ALPAKA_FN_ACC WindowReader(const uint8_t* bytes, uint32_t nBits)
        : words(reinterpret_cast<const uint32_t*>(bytes)), len(nBits) {}

    // at least n <= 32 unread bits in win
    ALPAKA_FN_ACC void need(uint32_t n) {
      if (avail >= n)
        return;
      const uint32_t first = loaded * 32;
      uint32_t w = 0;
      if (first < len) {
        const uint32_t raw = words[loaded];  // stored big-endian
        w = (raw >> 24) | ((raw >> 8) & 0xff00u) | ((raw << 8) & 0xff0000u) | (raw << 24);
        if (len - first < 32)
          w &= ~0u << (32 - (len - first));
      }
      win |= uint64_t(w) << (32 - avail);
      avail += 32;
      ++loaded;
    }
    ALPAKA_FN_ACC uint32_t peek(uint32_t n) const { return uint32_t(win >> (64 - n)); }
    ALPAKA_FN_ACC void skip(uint32_t n) {
      win <<= n;
      avail -= n;
    }
    ALPAKA_FN_ACC uint32_t bits(uint32_t n) {
      need(n);
      const uint32_t r = peek(n);
      skip(n);
      return r;
    }
    ALPAKA_FN_ACC bool nextOr0() { return bits(1) != 0; }
    // bits taken so far, counting those past the end
    ALPAKA_FN_ACC uint32_t taken() const { return loaded * 32 - avail; }
    ALPAKA_FN_ACC bool atEnd() const { return taken() >= len; }
    ALPAKA_FN_ACC bool has(uint32_t n) const { return taken() + n <= len; }
  };

  // a load per bit is cheap on a CPU, but on a GPU it costs far more than the window's shifts
  using ChipReader = std::conditional_t<std::is_same_v<alpaka::Dev<Acc1D>, alpaka::DevCpu>, BitReader, WindowReader>;

  // Huffman pair: returns (first << 1 | second), mirroring decPairBits
  ALPAKA_FN_ACC inline int decPair(BitReader& br) {
    if (!br.nextOr0())  // "0 -> 01" substitute
      return 0b01;
    return br.nextOr0() ? 0b11 : 0b10;
  }
  // the same from both bits at once
  ALPAKA_FN_ACC inline int decPair(WindowReader& br) {
    br.need(2);
    const int p = int(br.peek(2));
    br.skip(p < 0b10 ? 1 : 2);
    return p < 0b10 ? 0b01 : p;
  }

  // a pair's first half -> bit k, its second -> bit k + 1
  ALPAKA_FN_ACC inline uint32_t pairBits(int p, int k) {
    return uint32_t((p >> 1) & 1) << k | uint32_t(p & 1) << (k + 1);
  }

  // decChunk(n=8): fixed 8 -> 4 -> 2 tree traversal, the pixels returned as bits 0-7
  template <typename TReader>
  ALPAKA_FN_ACC inline uint32_t decChunk8(TReader& br) {
    const int halves = decPair(br);  // pixels 0-3 and 4-7
    uint32_t quarters = 0;           // bit q: pixels 2q and 2q + 1
    if (halves & 2)
      quarters |= pairBits(decPair(br), 0);
    if (halves & 1)
      quarters |= pairBits(decPair(br), 2);
    uint32_t pixels = 0;
    for (int q = 0; q < 4; ++q)
      if (quarters & (1u << q))
        pixels |= pairBits(decPair(br), 2 * q);
    return pixels;
  }

  // the 16-pixel hitmap as bits 0-15
  template <typename TReader>
  ALPAKA_FN_ACC inline uint32_t decodeHitmap(TReader& br) {
    const int p = decPair(br);
    uint32_t hm = 0;
    if (p & 2)
      hm |= decChunk8(br);
    if (p & 1)
      hm |= decChunk8(br) << 8;
    return hm;
  }

  // row and column of the chip's first pixel in its module (Phase2ITChip::chipOrigin)
  ALPAKA_FN_ACC inline void chipOrigin(bool rowHalf, bool colHalf, bool keepMode, int& rowOffset, int& colOffset) {
    const int rowsPerChip = keepMode ? Phase2ITChip::kRowsPerChipKeep : Phase2ITChip::kRowsPerChip;
    const int largePixelNRows = keepMode ? Phase2ITChip::kLargePixelNRowsKeep : Phase2ITChip::kLargePixelNRows;
    const int colsPerChip = keepMode ? Phase2ITChip::kColsPerChipKeep : Phase2ITChip::kColsPerChip;
    const int largePixelNCols = keepMode ? Phase2ITChip::kLargePixelNColsKeep : Phase2ITChip::kLargePixelNCols;
    rowOffset = rowHalf ? (rowsPerChip + largePixelNRows) : 0;
    colOffset = colHalf ? (colsPerChip + largePixelNCols) : 0;
  }

  // hitmap index + qcore address -> row/col in the module, from the chip's origin, as the CPU decodeChip
  ALPAKA_FN_ACC inline void hitToRowCol(int rowOffset, int colOffset, int ccol, int qrow, int i, int& row, int& col) {
    // The readout chip numbers a quarter core's hitmap bits as 2 rows of 8, each covering 2 sensor rows
    constexpr int kRocRows = 2;
    constexpr int kRocRowBits = HITMAP_SIZE / kRocRows;
    constexpr int kSensorRowsPerRocRow = HITMAP_ROW / kRocRows;
    constexpr int kQCorePixels = Phase2ITChip::kHitmapRows * Phase2ITChip::kHitmapCols;
    const int rocRow = i / kRocRowBits;
    const int rocCol = i % kRocRowBits;
    const int shifted =
        (rocRow * kSensorRowsPerRocRow + (rocCol % kSensorRowsPerRocRow)) * HITMAP_COL + rocCol / kSensorRowsPerRocRow;
    const int adjusted = (shifted + kQCorePixels / 2) % kQCorePixels;
    const int localRow = adjusted / Phase2ITChip::kHitmapCols;
    const int localCol = adjusted % Phase2ITChip::kHitmapCols;
    row = rowOffset + qrow * HITMAP_COL + localRow;
    col = colOffset + ccol * HITMAP_ROW + localCol;
  }

  // Word span [start, end) of one module inside a FED body
  struct ModuleSpan {
    int start;       // first word of the module
    int end;         // one past its last word: where the next module starts, or the IT trailer
    bool badOffset;  // offset outside the data block, so the module was dropped
  };

  // Same rules as the CPU forEachModule
  ALPAKA_FN_ACC inline ModuleSpan moduleSpan(const uint8_t* fedBytes, int trailerStart, int numModules, int idxInFed) {
    const int offsetStart = HEADER_TRAILER_LINES;
    const int offsetBits = numModules * BITS_PER_WORD;
    const int padWords = ((BITS_PER_CHUNK - (offsetBits % BITS_PER_CHUNK)) % BITS_PER_CHUNK) / BITS_PER_WORD;
    const int dataBlockStart = offsetStart + numModules + padWords;
    // a malformed offset drops the module
    ModuleSpan s{0, 0, true};
    // the offset block itself has to end before the trailer
    if (dataBlockStart > trailerStart)
      return s;
    const uint32_t dataWords = uint32_t(trailerStart - dataBlockStart);
    const uint32_t startOffset = readWord(fedBytes, offsetStart + idxInFed);
    if (startOffset >= dataWords)
      return s;
    uint32_t endOffset = dataWords;
    if (idxInFed + 1 < numModules) {
      const uint32_t next = readWord(fedBytes, offsetStart + idxInFed + 1);
      endOffset = next < dataWords ? next : dataWords;
    }
    if (endOffset < startOffset)
      endOffset = startOffset;
    s.start = dataBlockStart + int(startOffset);
    s.end = dataBlockStart + int(endOffset);
    s.badOffset = false;
    return s;
  }

  // Same rules as the CPU forEachChip: calls chip(chipId, firstPayloadWord, bitLen, overrun) for the first maxChips
  // chips; returns true if a further chip header follows them.
  template <typename TChip>
  ALPAKA_FN_ACC bool forEachChip(const uint8_t* bytes, ModuleSpan span, int maxChips, TChip&& chip) {
    int cursor = span.start;
    for (int chipId = 0; cursor < span.end; ++chipId) {
      const uint32_t hdr = readWord(bytes, cursor);
      if (((hdr >> 28) & 0xF) != CHIP_HEADER_MAGIC)
        break;  // end padding: module exhausted
      if (chipId >= maxChips)
        return true;
      const uint32_t endBit = (hdr >> 16) & 0x1F;
      const uint32_t sizeWords = hdr & 0xFFFF;
      // a payload past the module's end, or an end bit with no words, is malformed: the chip is read as empty
      const bool overrun = (sizeWords == 0 && endBit != 0) || cursor + 1 + int(sizeWords) > span.end;
      const uint32_t bitLen = overrun         ? 0u
                              : (endBit == 0) ? sizeWords * BITS_PER_WORD
                                              : (sizeWords - 1) * BITS_PER_WORD + endBit;
      chip(chipId, cursor + 1, bitLen, overrun);
      cursor += 1 + int(sizeWords);
    }
    return false;
  }

  // Decode one chip stream: calls hit(ccol, qrow, hitmapIndex, adc) per fired pixel.
  // Returns true if the stream ends inside a quarter core (malformed): that quarter core's hits are ignored.
  template <typename TAcc, typename TReader, typename THit>
  ALPAKA_FN_ACC bool decodeChip(TAcc const& acc, TReader br, bool dropTot, THit&& hit) {
    bool previousIsLast = true;
    uint32_t ccol = 0;
    int prevRow = -1;
    while (!br.atEnd()) {
      if (previousIsLast)
        ccol = br.bits(6);
      const bool islast = br.nextOr0();
      const bool isneighbor = br.nextOr0();
      const uint32_t qrow = isneighbor ? uint32_t(prevRow + 1) : br.bits(8);

      const uint32_t hm = decodeHitmap(br);
      // complete only if no read ran past the end and all its ToTs are still in the stream
      const uint32_t nHits = alpaka::popcount(acc, hm);
      if (!br.has(dropTot ? 0 : 4 * nHits))
        return true;
      // the fired pixels in ascending hitmap index, as the ToTs are ordered
      for (uint32_t m = hm; m != 0; m &= m - 1) {
        const int i = alpaka::ffs(acc, static_cast<std::int32_t>(m)) - 1;
        const int adc = dropTot ? 0 : int(br.bits(4));
        hit(int(ccol), int(qrow), i, adc);
      }
      previousIsLast = islast;
      prevRow = int(qrow);
    }
    return false;
  }

  // Find each chip's stream in the raw data
  struct ChipTableKernel {
    ALPAKA_FN_ACC void operator()(Acc1D const& acc,
                                  const uint8_t* bytes,
                                  const FedBody* feds,
                                  Phase2ITModuleMapSoAConstView map,
                                  ChipStream* chips,
                                  Phase2ITUnpacker::MalformedCounts* bad) const {
      const auto modules = map.modules();
      const auto fedMap = map.feds();
      // one block per FED, whose threads take its modules; the trailing row of the map closes the last FED
      for (auto f : cms::alpakatools::independent_groups(acc, fedMap.metadata().size() - 1)) {
        const FedBody fed = feds[f];
        const uint8_t* fedBytes = bytes + fed.firstWord * BYTES_PER_WORD;
        const int firstModule = fedMap[f].modStart();
        const int nInFed = fedMap[f + 1].modStart() - firstModule;
        for (auto i : cms::alpakatools::independent_group_elements(acc, nInFed)) {
          const ModuleSpan span = moduleSpan(fedBytes, fed.trailerStart, nInFed, int(i));
          if (span.badOffset) {
            alpaka::atomicAdd(acc, &bad->badOffsetModules, 1u, alpaka::hierarchy::Blocks{});
            continue;
          }
          const int m = firstModule + int(i);
          const bool extra = forEachChip(
              fedBytes, span, modules[m].nChips(), [&](int chipId, int payloadWord, uint32_t nBits, bool overrun) {
                chips[m * CHIPS_PER_MODULE + chipId] = ChipStream{uint32_t(fed.firstWord + payloadWord), nBits};
                if (overrun)
                  alpaka::atomicAdd(acc, &bad->overrunChips, 1u, alpaka::hierarchy::Blocks{});
              });
          if (extra)
            alpaka::atomicAdd(acc, &bad->extraChipModules, 1u, alpaka::hierarchy::Blocks{});
        }
      }
    }
  };

  // a chip's first mediator slot: its first bit divided by the fewest bits a hit takes
  ALPAKA_FN_ACC inline uint32_t firstSlot(ChipStream const& chip, bool dropTot) {
    return uint32_t(uint64_t(chip.firstWord) * BITS_PER_WORD / minBitsPerHit(dropTot));
  }

  // Decode each chip's stream into its mediator slots
  struct DigiDecodeKernel {
    ALPAKA_FN_ACC void operator()(Acc1D const& acc,
                                  const uint8_t* bytes,
                                  Phase2ITModuleMapSoAConstView map,
                                  const ChipStream* chips,
                                  bool dropTot,
                                  bool keepMode,
                                  DecodedHit* mediator,
                                  uint32_t* counts,
                                  Phase2ITUnpacker::MalformedCounts* bad) const {
      const auto modules = map.modules();
      // one thread per chip
      for (auto c : cms::alpakatools::uniform_elements(acc, modules.metadata().size() * CHIPS_PER_MODULE)) {
        const auto mod = modules[c / CHIPS_PER_MODULE];
        const int chipId = c % CHIPS_PER_MODULE;
        const ChipStream chip = chips[c];
        // the chip's place in its module, looked up once for all its hits
        int rowOffset, colOffset;
        chipOrigin((mod.rowHalves() >> chipId) & 1, (mod.colHalves() >> chipId) & 1, keepMode, rowOffset, colOffset);
        DecodedHit* hits = mediator + firstSlot(chip, dropTot);
        uint32_t n = 0;
        auto store = [&](int ccol, int qrow, int i, int adc) {
          int row, col;
          hitToRowCol(rowOffset, colOffset, ccol, qrow, i, row, col);
          hits[n++] = DecodedHit{uint16_t(row), uint16_t(col), uint16_t(adc)};
        };
        const bool cut =
            decodeChip(acc, ChipReader{bytes + chip.firstWord * BYTES_PER_WORD, chip.nBits}, dropTot, store);
        counts[c] = n;
        if (cut)
          alpaka::atomicAdd(acc, &bad->truncatedChips, 1u, alpaka::hierarchy::Blocks{});
      }
    }
  };

  template <typename TDigi>
  ALPAKA_FN_ACC inline void fillDigi(TDigi d, uint32_t detId, uint16_t moduleId, DecodedHit h) {
    constexpr int kRowShift = PixelChannelIdentifier::thePacking.row_shift;
    constexpr int kColShift = PixelChannelIdentifier::thePacking.column_shift;
    constexpr int kAdcShift = PixelChannelIdentifier::thePacking.adc_shift;
    // not yet clustered; 0 is a valid cluster id, so use the sentinel
    d.clus() = ::pixelClustering::invalidClusterId;
    d.pdigi() = (uint32_t(h.row) << kRowShift) | (uint32_t(h.col) << kColShift) | (uint32_t(h.adc) << kAdcShift);
    d.rawIdArr() = detId;
    d.adc() = h.adc;
    d.xx() = h.row;
    d.yy() = h.col;
    d.moduleId() = moduleId;
    // the adc before the clusterizer calibrates it, as the Run-3 unpacker fills it
    d.rawADC() = uint8_t(h.adc);
  }

  // Copy the hits from the mediator into the digis
  struct DigiCopyKernel {
    ALPAKA_FN_ACC void operator()(Acc1D const& acc,
                                  Phase2ITModuleMapSoAConstView map,
                                  const ChipStream* chips,
                                  bool dropTot,
                                  const DecodedHit* mediator,
                                  const uint32_t* counts,
                                  const uint32_t* offsets,
                                  SiPixelDigisSoAView digis) const {
      // the spare row past the digis (nDigis() + 1 rows), as an unclustered empty digi
      if (cms::alpakatools::once_per_grid(acc))
        fillDigi(digis[digis.metadata().size() - 1], 0, 0, DecodedHit{0, 0, 0});
      const auto modules = map.modules();
      // one block per module; offsets[] gives each chip rows of its own, so no atomics are needed
      for (auto m : cms::alpakatools::independent_groups(acc, modules.metadata().size())) {
        const uint32_t detId = modules[m].detId();
        const uint16_t moduleId = modules[m].geomIdx();
        for (uint32_t c = m * CHIPS_PER_MODULE; c < (m + 1) * CHIPS_PER_MODULE; ++c) {
          const uint32_t first = offsets[c];
          const DecodedHit* hits = mediator + firstSlot(chips[c], dropTot);
          for (auto j : cms::alpakatools::independent_group_elements(acc, counts[c]))
            fillDigi(digis[first + j], detId, moduleId, hits[j]);
        }
      }
    }
  };

  void runChipTableKernel(Queue& queue,
                          const uint8_t* bytes,
                          const FedBody* feds,
                          Phase2ITModuleMapSoAConstView map,
                          ChipStream* chips,
                          Phase2ITUnpacker::MalformedCounts* bad,
                          uint32_t blockSize) {
    // one block per FED
    const auto wd = cms::alpakatools::make_workdiv<Acc1D>(map.feds().metadata().size() - 1, blockSize);
    alpaka::exec<Acc1D>(queue, wd, ChipTableKernel{}, bytes, feds, map, chips, bad);
  }

  void runDigiDecodeKernel(Queue& queue,
                           const uint8_t* bytes,
                           Phase2ITModuleMapSoAConstView map,
                           const ChipStream* chips,
                           bool dropTot,
                           bool keepMode,
                           DecodedHit* mediator,
                           uint32_t* counts,
                           Phase2ITUnpacker::MalformedCounts* bad,
                           uint32_t blockSize) {
    // one thread per chip
    const int n = map.modules().metadata().size() * CHIPS_PER_MODULE;
    const auto wd = cms::alpakatools::make_workdiv<Acc1D>(cms::alpakatools::divide_up_by(n, blockSize), blockSize);
    alpaka::exec<Acc1D>(queue, wd, DigiDecodeKernel{}, bytes, map, chips, dropTot, keepMode, mediator, counts, bad);
  }

  void runDigiCopyKernel(Queue& queue,
                         Phase2ITModuleMapSoAConstView map,
                         const ChipStream* chips,
                         bool dropTot,
                         const DecodedHit* mediator,
                         const uint32_t* counts,
                         const uint32_t* offsets,
                         SiPixelDigisSoAView digis,
                         uint32_t blockSize) {
    // one block per module
    const auto wd = cms::alpakatools::make_workdiv<Acc1D>(map.modules().metadata().size(), blockSize);
    alpaka::exec<Acc1D>(queue, wd, DigiCopyKernel{}, map, chips, dropTot, mediator, counts, offsets, digis);
  }

  void checkBlockSize(uint32_t blockSize, const char* who) {
    if (blockSize == 0)
      throw cms::Exception(who) << "blockSize must be greater than zero";
    // only the GPU backends cap the threads per block; check every device the module can run on
    if constexpr (not cms::alpakatools::requires_single_thread_per_block_v<Acc1D>) {
      bool warned = false;
      for (auto const& dev : cms::alpakatools::devices<Platform>()) {
        const auto maxThreads = alpaka::getAccDevProps<Acc1D>(dev).m_blockThreadCountMax;
        if (blockSize > maxThreads)
          throw cms::Exception(who) << "blockSize " << blockSize << " exceeds the device limit of " << maxThreads
                                    << " threads per block";
        const auto warpSize = alpaka::getPreferredWarpSize(dev);
        if (!warned && blockSize % warpSize != 0) {
          edm::LogWarning(who) << "blockSize " << blockSize << " is not a multiple of the warp size (" << warpSize
                               << "), which wastes threads in every block";
          warned = true;
        }
      }
    }
  }

}  // namespace ALPAKA_ACCELERATOR_NAMESPACE::Phase2ITUnpackerKernels
