// Test only: copies the IT RawDataBuffer and damages every N-th module in one chosen way, so that the CPU and
// Alpaka unpackers can be compared on malformed input.
//   kind = offset   : the module's offset points past the FED's data block
//          overrun  : its first chip's payload size runs past the module's end
//          truncate : its first non-empty chip's stream is cut 3 bits short, inside its last quarter core
//          extrachip: an empty chip header is written into the padding after its last chip
//          all      : the four above, taking turns over the damaged modules

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string>

#include "CondFormats/DataRecord/interface/TrackerDetToDTCELinkCablingMapRcd.h"
#include "CondFormats/SiPhase2TrackerObjects/interface/TrackerDetToDTCELinkCablingMap.h"
#include "DataFormats/FEDRawData/interface/RawDataBuffer.h"
#include "DataFormats/FEDRawData/interface/SLinkRocketHeaders.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2DAQFormatSpecification.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/SLinkModuleMap.h"
#include "FWCore/Framework/interface/Event.h"
#include "FWCore/Framework/interface/EventSetup.h"
#include "FWCore/Framework/interface/MakerMacros.h"
#include "FWCore/Framework/interface/Run.h"
#include "FWCore/Framework/interface/stream/EDProducer.h"
#include "FWCore/ParameterSet/interface/ConfigurationDescriptions.h"
#include "FWCore/ParameterSet/interface/ParameterSet.h"
#include "FWCore/ParameterSet/interface/ParameterSetDescription.h"
#include "FWCore/Utilities/interface/Exception.h"

using namespace Phase2DAQFormatSpecification;

namespace {
  void writeWord(unsigned char* p, int wordIdx, uint32_t w) {
    p[4 * wordIdx] = w >> 24;
    p[4 * wordIdx + 1] = (w >> 16) & 0xFF;
    p[4 * wordIdx + 2] = (w >> 8) & 0xFF;
    p[4 * wordIdx + 3] = w & 0xFF;
  }
  uint32_t readWord(const unsigned char* p, int wordIdx) {
    p += 4 * wordIdx;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
  }
  // first of the last HEADER_TRAILER_LINES trailer words of an IT body, or -1
  int findTrailerStart(const unsigned char* body, int bodyWords) {
    for (int i = bodyWords - HEADER_TRAILER_LINES; i >= HEADER_TRAILER_LINES; --i) {
      bool found = true;
      for (int k = 0; k < HEADER_TRAILER_LINES; ++k)
        found = found && readWord(body, i + k) == HEADER_TRAILER_PATTERN;
      if (found)
        return i;
    }
    return -1;
  }
  bool isChipHeader(uint32_t w) { return ((w >> 28) & 0xF) == CHIP_HEADER_MAGIC; }
  constexpr std::array<const char*, 4> kKinds = {"offset", "overrun", "truncate", "extrachip"};
}  // namespace

class Phase2ITRawCorruptor : public edm::stream::EDProducer<edm::stream::WatchRuns> {
public:
  explicit Phase2ITRawCorruptor(const edm::ParameterSet& iConfig)
      : srcToken_(consumes<RawDataBuffer>(iConfig.getParameter<edm::InputTag>("src"))),
        cablingToken_(
            esConsumes<TrackerDetToDTCELinkCablingMap, TrackerDetToDTCELinkCablingMapRcd, edm::TransitionAction::BeginRun>()),
        kind_(iConfig.getParameter<std::string>("kind")),
        every_(iConfig.getParameter<uint32_t>("every")) {
    if (kind_ != "all" && std::find(kKinds.begin(), kKinds.end(), kind_) == kKinds.end())
      throw cms::Exception("Phase2ITRawCorruptor") << "unknown kind '" << kind_ << "'";
    if (every_ == 0)
      throw cms::Exception("Phase2ITRawCorruptor") << "every must be at least 1";
    produces<RawDataBuffer>();
  }

  static void fillDescriptions(edm::ConfigurationDescriptions& descriptions) {
    edm::ParameterSetDescription desc;
    desc.add<edm::InputTag>("src", edm::InputTag("BitStreamToRawProducer"));
    desc.add<std::string>("kind", "all");
    desc.add<uint32_t>("every", 7);
    descriptions.addWithDefaultLabel(desc);
  }

  void beginRun(const edm::Run&, const edm::EventSetup& iSetup) override {
    slinkMap_ = std::make_unique<SLinkModuleMap>(iSetup.getData(cablingToken_));
  }
  void endRun(const edm::Run&, const edm::EventSetup&) override {}

  void produce(edm::Event& iEvent, const edm::EventSetup&) override {
    const auto& in = iEvent.get(srcToken_);
    uint32_t total = 0;
    for (const auto& entry : slinkMap_->fedIdToDetIds())
      total += in.fragmentData(entry.first).size();
    auto out = std::make_unique<RawDataBuffer>(total);

    uint32_t module = 0;  // running index over all modules, picks the damaged ones
    for (const auto& [fedId, detIds] : slinkMap_->fedIdToDetIds()) {
      const auto frag = in.fragmentData(fedId);
      if (!frag.isValid())
        throw cms::Exception("Phase2ITRawCorruptor") << "no fragment for fed " << fedId;
      unsigned char* buf = out->addSource(fedId, nullptr, frag.size());
      std::memcpy(buf, frag.data().data(), frag.size());

      constexpr int kWrapperBytes = sizeof(SLinkRocketHeader_v3) + sizeof(SLinkRocketTrailer_v3);
      const int bodyWords = (int(frag.size()) - kWrapperBytes) / BYTES_PER_WORD;
      unsigned char* body = buf + sizeof(SLinkRocketHeader_v3);
      const int trailerStart = findTrailerStart(body, bodyWords);
      const int numModules = detIds.size();
      const int offsetStart = HEADER_TRAILER_LINES;
      const int offsetBits = numModules * BITS_PER_WORD;
      const int dataBlockStart =
          offsetStart + numModules + ((BITS_PER_CHUNK - (offsetBits % BITS_PER_CHUNK)) % BITS_PER_CHUNK) / BITS_PER_WORD;
      if (trailerStart < 0 || dataBlockStart > trailerStart)
        continue;

      for (int m = 0; m < numModules; ++m, ++module) {
        if (module % every_ != 0)
          continue;
        const std::string kind = kind_ == "all" ? kKinds[(module / every_) % kKinds.size()] : kind_;
        // the spans as the packer wrote them, before this module is touched
        const int start = dataBlockStart + int(readWord(body, offsetStart + m));
        const int end =
            m + 1 < numModules ? dataBlockStart + int(readWord(body, offsetStart + m + 1)) : trailerStart;
        if (kind == "offset") {
          writeWord(body, offsetStart + m, 0x00FFFFFF);
          continue;
        }
        if (start >= end || !isChipHeader(readWord(body, start)))
          continue;
        if (kind == "overrun") {
          writeWord(body, start, (readWord(body, start) & 0xFFFF0000u) | 0xFFFFu);
          continue;
        }
        int cursor = start;
        bool done = false;
        while (cursor < end && isChipHeader(readWord(body, cursor))) {
          const uint32_t hdr = readWord(body, cursor);
          const uint32_t endBit = (hdr >> 16) & 0x1F;
          const uint32_t sizeWords = hdr & 0xFFFF;
          if (kind == "truncate" && !done && sizeWords > 0 && (endBit == 0 || endBit > 3)) {
            const uint32_t cutEndBit = endBit == 0 ? BITS_PER_WORD - 3 : endBit - 3;
            writeWord(body, cursor, (hdr & ~(0x1Fu << 16)) | (cutEndBit << 16));
            done = true;
          }
          cursor += 1 + int(sizeWords);
        }
        if (kind == "extrachip" && cursor < end)
          writeWord(body, cursor, CHIP_HEADER_MAGIC << 28);
      }
    }
    iEvent.put(std::move(out));
  }

private:
  const edm::EDGetTokenT<RawDataBuffer> srcToken_;
  const edm::ESGetToken<TrackerDetToDTCELinkCablingMap, TrackerDetToDTCELinkCablingMapRcd> cablingToken_;
  const std::string kind_;
  const uint32_t every_;
  std::unique_ptr<SLinkModuleMap> slinkMap_;
};

DEFINE_FWK_MODULE(Phase2ITRawCorruptor);
