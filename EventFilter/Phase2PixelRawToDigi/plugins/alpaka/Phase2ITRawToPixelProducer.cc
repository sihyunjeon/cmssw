// -*- C++ -*-
// Package:    EventFilter/Phase2PixelRawToDigi
// Class:      Phase2ITRawToPixelProducer
// Description: Alpaka version of RawToPixelProducer, decoding the IT raw data into SiPixelDigis
// Maintainer: Si Hyun Jeon, shjeon@cern.ch

#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <alpaka/alpaka.hpp>

#include "DataFormats/FEDRawData/interface/RawDataBuffer.h"
#include "DataFormats/SiPixelDigiSoA/interface/alpaka/SiPixelDigisSoACollection.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2DAQFormatSpecification.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITModuleMapHost.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITModuleMapRecord.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITUnpacker.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/alpaka/Phase2ITModuleMapDevice.h"
#include "FWCore/ParameterSet/interface/ConfigurationDescriptions.h"
#include "FWCore/ParameterSet/interface/ParameterSet.h"
#include "FWCore/ParameterSet/interface/ParameterSetDescription.h"
#include "FWCore/Utilities/interface/Exception.h"
#include "HeterogeneousCore/AlpakaCore/interface/alpaka/EDPutToken.h"
#include "HeterogeneousCore/AlpakaCore/interface/alpaka/ESGetToken.h"
#include "HeterogeneousCore/AlpakaCore/interface/alpaka/Event.h"
#include "HeterogeneousCore/AlpakaCore/interface/alpaka/EventSetup.h"
#include "HeterogeneousCore/AlpakaCore/interface/alpaka/MakerMacros.h"
#include "HeterogeneousCore/AlpakaCore/interface/alpaka/stream/SynchronizingEDProducer.h"
#include "HeterogeneousCore/AlpakaInterface/interface/config.h"
#include "HeterogeneousCore/AlpakaInterface/interface/memory.h"

#include "Phase2ITUnpackerKernels.h"

namespace ALPAKA_ACCELERATOR_NAMESPACE {

  using namespace Phase2DAQFormatSpecification;

  class Phase2ITRawToPixelProducer : public stream::SynchronizingEDProducer<> {
  public:
    explicit Phase2ITRawToPixelProducer(const edm::ParameterSet& iConfig);
    ~Phase2ITRawToPixelProducer() override = default;

    static void fillDescriptions(edm::ConfigurationDescriptions& descriptions);

    // copies the raw data to the device, decodes every chip and counts its hits
    void acquire(device::Event const& iEvent, device::EventSetup const& iSetup) override;
    // writes the digis, now that their number is known
    void produce(device::Event& iEvent, device::EventSetup const& iSetup) override;

  private:
    const edm::EDGetTokenT<RawDataBuffer> rawToken_;
    const device::EDPutToken<SiPixelDigisSoACollection> digiPutToken_;
    // Module map, built per IOV by Phase2ITModuleMapESProducer
    const device::ESGetToken<Phase2ITModuleMapDevice, Phase2ITModuleMapRecord> mapToken_;
    const edm::ESGetToken<Phase2ITModuleMapHost, Phase2ITModuleMapRecord> mapHostToken_;
    // Must match the dropTot setting that produced the bitstream.
    const bool dropTot_;
    // Must match the encoder's handleGapPixels mode.
    const bool keepMode_;
    // Threads per block for the kernels
    const uint32_t blockSize_;

    // decoded hits waiting for their digi positions; kept between events, as allocating it each time is slow on the CPU
    std::optional<cms::alpakatools::device_buffer<Device, Phase2ITUnpackerKernels::DecodedHit[]>> mediatorD_;
    // kept from acquire to produce: each chip's stream and hit count, and the malformed input found
    std::optional<cms::alpakatools::device_buffer<Device, Phase2ITUnpackerKernels::ChipStream[]>> chipsD_;
    std::optional<cms::alpakatools::device_buffer<Device, uint32_t[]>> countsD_;
    std::optional<cms::alpakatools::host_buffer<uint32_t[]>> countsH_;
    std::optional<cms::alpakatools::host_buffer<Phase2ITUnpacker::MalformedCounts>> badH_;
  };

  Phase2ITRawToPixelProducer::Phase2ITRawToPixelProducer(const edm::ParameterSet& iConfig)
      : SynchronizingEDProducer(iConfig),
        rawToken_(consumes<RawDataBuffer>(iConfig.getParameter<edm::InputTag>("fedRawDataCollection"))),
        digiPutToken_(produces()),
        mapToken_(esConsumes()),
        mapHostToken_(esConsumes()),
        dropTot_(iConfig.getParameter<bool>("dropTot")),
        keepMode_(Phase2ITUnpacker::parseKeepMode(iConfig.getParameter<std::string>("handleGapPixels"),
                                                  "Phase2ITRawToPixelProducer")),
        blockSize_(iConfig.getParameter<uint32_t>("blockSize")) {
    Phase2ITUnpackerKernels::checkBlockSize(blockSize_, "Phase2ITRawToPixelProducer");
  }

  void Phase2ITRawToPixelProducer::fillDescriptions(edm::ConfigurationDescriptions& descriptions) {
    edm::ParameterSetDescription desc;
    desc.add<edm::InputTag>("fedRawDataCollection", edm::InputTag("BitStreamToRawProducer"));
    desc.add<bool>("dropTot", false);
    desc.add<std::string>("handleGapPixels", "DROP");
    desc.add<uint32_t>("blockSize", Phase2ITUnpackerKernels::kDefaultBlockSize);
    descriptions.addWithDefaultLabel(desc);
  }

  void Phase2ITRawToPixelProducer::acquire(device::Event const& iEvent, device::EventSetup const& iSetup) {
    auto& queue = iEvent.queue();
    const auto map = iSetup.getData(mapToken_).const_view();
    const int nChips = map.modules().metadata().size() * CHIPS_PER_MODULE;
    if (nChips == 0)
      return;

    // same input checks as RawToPixelProducer
    const auto rawHandle = iEvent.getHandle(rawToken_);
    if (!rawHandle.isValid())
      throw cms::Exception("Phase2ITRawToPixelProducer") << "Invalid RawDataBuffer";

    // Strip each FED's SLinkRocket wrapper and find the place of its IT body in the joined data
    const auto fedMap = iSetup.getData(mapHostToken_).const_view().feds();
    const int nFeds = fedMap.metadata().size() - 1;  // trailing row closes the last range
    auto fedsH = cms::alpakatools::make_host_buffer<Phase2ITUnpackerKernels::FedBody[]>(queue, nFeds);
    std::vector<std::span<const unsigned char>> bodies(nFeds);
    int32_t totalWords = 0;
    for (int f = 0; f < nFeds; ++f) {
      const int fedId = fedMap[f].fedId();
      const auto frag = rawHandle->fragmentData(static_cast<uint32_t>(fedId));
      if (!frag.isValid())
        throw cms::Exception("Phase2ITRawToPixelProducer")
            << "Missing RawDataBuffer fragment for fed " << fedId
            << ": cabling map lists this FED but the buffer has no source for it.";
      const auto span = frag.data();
      int bodyWords = 0;
      const unsigned char* body = Phase2ITUnpacker::stripSLinkWrapper(span.data(), span.size(), fedId, bodyWords);
      if (!Phase2ITUnpacker::verifyHeaderTrailerPattern(body, 0))
        throw cms::Exception("Phase2ITRawToPixelProducer") << "Invalid header in FEDRawData for fed " << fedId;
      const int trailerStart = Phase2ITUnpacker::findTrailerStart(body, bodyWords);
      if (trailerStart < 0)
        throw cms::Exception("Phase2ITRawToPixelProducer") << "Invalid trailer in FEDRawData for fed " << fedId;
      fedsH[f] = {totalWords, trailerStart};
      bodies[f] = {body, static_cast<size_t>(bodyWords) * BYTES_PER_WORD};
      totalWords += bodyWords;
    }

    // Join the bodies and copy them to the device; these buffers are queue-ordered, so they outlive the work queued here
    const uint32_t totalBytes = totalWords * BYTES_PER_WORD;
    auto bytesH = cms::alpakatools::make_host_buffer<uint8_t[]>(queue, totalBytes);
    for (int f = 0; f < nFeds; ++f)
      std::memcpy(bytesH.data() + fedsH[f].firstWord * BYTES_PER_WORD, bodies[f].data(), bodies[f].size());
    auto bytesD = cms::alpakatools::make_device_buffer<uint8_t[]>(queue, totalBytes);
    auto fedsD = cms::alpakatools::make_device_buffer<Phase2ITUnpackerKernels::FedBody[]>(queue, nFeds);
    alpaka::memcpy(queue, bytesD, bytesH);
    alpaka::memcpy(queue, fedsD, fedsH);

    // Find the chips
    auto badD = cms::alpakatools::make_device_buffer<Phase2ITUnpacker::MalformedCounts>(queue);
    alpaka::memset(queue, badD, 0);
    chipsD_ = cms::alpakatools::make_device_buffer<Phase2ITUnpackerKernels::ChipStream[]>(queue, nChips);
    alpaka::memset(queue, *chipsD_, 0);
    Phase2ITUnpackerKernels::runChipTableKernel(
        queue, bytesD.data(), fedsD.data(), map, chipsD_->data(), badD.data(), blockSize_);

    // Decode them
    const uint32_t nSlots = Phase2ITUnpackerKernels::mediatorSize(totalBytes, dropTot_);
    if (!mediatorD_ || alpaka::getExtentProduct(*mediatorD_) < nSlots)
      mediatorD_ = cms::alpakatools::make_device_buffer<Phase2ITUnpackerKernels::DecodedHit[]>(queue, nSlots);
    countsD_ = cms::alpakatools::make_device_buffer<uint32_t[]>(queue, nChips);
    Phase2ITUnpackerKernels::runDigiDecodeKernel(queue,
                                                 bytesD.data(),
                                                 map,
                                                 chipsD_->data(),
                                                 dropTot_,
                                                 keepMode_,
                                                 mediatorD_->data(),
                                                 countsD_->data(),
                                                 badD.data(),
                                                 blockSize_);

    countsH_ = cms::alpakatools::make_host_buffer<uint32_t[]>(queue, nChips);
    badH_ = cms::alpakatools::make_host_buffer<Phase2ITUnpacker::MalformedCounts>(queue);
    alpaka::memcpy(queue, *countsH_, *countsD_);
    alpaka::memcpy(queue, *badH_, badD);
  }

  void Phase2ITRawToPixelProducer::produce(device::Event& iEvent, device::EventSetup const& iSetup) {
    auto& queue = iEvent.queue();
    const auto map = iSetup.getData(mapToken_).const_view();
    const int nModules = map.modules().metadata().size();
    if (nModules == 0) {
      SiPixelDigisSoACollection digis(queue, 0);
      digis.zeroInitialise(queue);
      iEvent.emplace(digiPutToken_, std::move(digis));
      return;
    }

    Phase2ITUnpacker::reportMalformed("Phase2ITRawToPixelProducer", *badH_->data(), nModules);

    // Sum up to get each chip's write range, in module then chip order
    const int nChips = nModules * CHIPS_PER_MODULE;
    auto offsetsH = cms::alpakatools::make_host_buffer<uint32_t[]>(queue, nChips);
    uint32_t nDigis = 0;
    for (int c = 0; c < nChips; ++c) {
      offsetsH[c] = nDigis;
      nDigis += (*countsH_)[c];
    }
    auto offsetsD = cms::alpakatools::make_device_buffer<uint32_t[]>(queue, nChips);
    alpaka::memcpy(queue, offsetsD, offsetsH);

    // Copy the hits into the digis
    SiPixelDigisSoACollection digis(queue, nDigis);
    Phase2ITUnpackerKernels::runDigiCopyKernel(queue,
                                               map,
                                               chipsD_->data(),
                                               dropTot_,
                                               mediatorD_->data(),
                                               countsD_->data(),
                                               offsetsD.data(),
                                               digis.view(),
                                               blockSize_);
    iEvent.emplace(digiPutToken_, std::move(digis));

    chipsD_.reset();
    countsD_.reset();
    countsH_.reset();
    badH_.reset();
  }

}  // namespace ALPAKA_ACCELERATOR_NAMESPACE

DEFINE_FWK_ALPAKA_MODULE(Phase2ITRawToPixelProducer);
