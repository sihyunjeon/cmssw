#ifndef EventFilter_Phase2PixelRawToDigi_plugins_alpaka_Phase2ITUnpackerKernels_h
#define EventFilter_Phase2PixelRawToDigi_plugins_alpaka_Phase2ITUnpackerKernels_h

#include <cstdint>

#include "DataFormats/SiPixelDigiSoA/interface/SiPixelDigisSoA.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITModuleMapSoA.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITUnpacker.h"
#include "HeterogeneousCore/AlpakaInterface/interface/config.h"

namespace ALPAKA_ACCELERATOR_NAMESPACE::Phase2ITUnpackerKernels {

  // Threads per block on GPU; elements per thread on the CPU backends
  inline constexpr uint32_t kDefaultBlockSize = 128;

  // Where a FED's IT body sits in the joined raw data, in 32-bit words
  struct FedBody {
    int32_t firstWord;
    int32_t trailerStart;  // word of its IT trailer, inside its body
  };

  // Where a chip's stream sits in the joined raw data. Every module has CHIPS_PER_MODULE of them, chip k of module m
  // being CHIPS_PER_MODULE * m + k; those without a chip have no bits.
  struct ChipStream {
    uint32_t firstWord;  // first payload word, after the chip header
    uint32_t nBits;
  };

  // A decoded hit, kept in the mediator until its digi position is known
  struct DecodedHit {
    uint16_t row;
    uint16_t col;
    uint16_t adc;
  };

  // A hit takes at least 6 stream bits (2 without ToT): a quarter core with k hits has >= 2 header, >= 2k - 2 hitmap
  // and 4k ToT bits. A chip's slots start at its first bit divided by this, so chips never share a slot.
  ALPAKA_FN_HOST_ACC inline constexpr uint32_t minBitsPerHit(bool dropTot) { return dropTot ? 2u : 6u; }
  inline uint32_t mediatorSize(uint32_t nBytes, bool dropTot) {
    return uint32_t(uint64_t(nBytes) * 8 / minBitsPerHit(dropTot)) + 1;
  }

  // Find each chip's stream, with one block per FED; chips[] comes zeroed
  void runChipTableKernel(Queue& queue,
                          const uint8_t* bytes,
                          const FedBody* feds,
                          Phase2ITModuleMapSoAConstView map,
                          ChipStream* chips,
                          Phase2ITUnpacker::MalformedCounts* bad,
                          uint32_t blockSize);

  // Decode each chip into its mediator slots, with one thread per chip; counts[c] is chip c's hits
  void runDigiDecodeKernel(Queue& queue,
                           const uint8_t* bytes,
                           Phase2ITModuleMapSoAConstView map,
                           const ChipStream* chips,
                           bool dropTot,
                           bool keepMode,
                           DecodedHit* mediator,
                           uint32_t* counts,
                           Phase2ITUnpacker::MalformedCounts* bad,
                           uint32_t blockSize);

  // Copy the hits into the digis, chip c from row offsets[c] on, with one block per module
  void runDigiCopyKernel(Queue& queue,
                         Phase2ITModuleMapSoAConstView map,
                         const ChipStream* chips,
                         bool dropTot,
                         const DecodedHit* mediator,
                         const uint32_t* counts,
                         const uint32_t* offsets,
                         SiPixelDigisSoAView digis,
                         uint32_t blockSize);

  // Throws if the device cannot launch that block size; 'who' names the module
  void checkBlockSize(uint32_t blockSize, const char* who);

}  // namespace ALPAKA_ACCELERATOR_NAMESPACE::Phase2ITUnpackerKernels

#endif  // EventFilter_Phase2PixelRawToDigi_plugins_alpaka_Phase2ITUnpackerKernels_h
