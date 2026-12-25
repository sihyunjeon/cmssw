// Test only: makes up digis for all modules of the cabling map, to pack in place of the simulated ones. Five patterns
// take turns with the event number, so that the events differ a lot in size:
//   0  no digis at all
//   1  one digi per module, and none in every 5th
//   2  as 1, with each of the 65535 hitmaps of a quarter core once, in one chip of 8 modules
//   3  random digis, on 1e-5 to 2e-3 of a module's pixels, and on 30% of them in every 500th module
//   4  as 1, with every pixel hit in one module each of 1, 2 and 4 chips
// The ADCs are random, 0 included.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "CondFormats/DataRecord/interface/TrackerDetToDTCELinkCablingMapRcd.h"
#include "CondFormats/SiPhase2TrackerObjects/interface/TrackerDetToDTCELinkCablingMap.h"
#include "DataFormats/Common/interface/DetSetVector.h"
#include "DataFormats/Phase2TrackerDigi/interface/ChipModuleMap.h"
#include "DataFormats/SiPixelDigi/interface/PixelDigi.h"
#include "FWCore/Framework/interface/Event.h"
#include "FWCore/Framework/interface/EventSetup.h"
#include "FWCore/Framework/interface/MakerMacros.h"
#include "FWCore/Framework/interface/global/EDProducer.h"
#include "FWCore/ParameterSet/interface/ParameterSet.h"

class Phase2ITDigiPattern : public edm::global::EDProducer<> {
public:
  explicit Phase2ITDigiPattern(const edm::ParameterSet&) : cablingToken_(esConsumes()), digiPutToken_(produces()) {}

  void produce(edm::StreamID, edm::Event& iEvent, const edm::EventSetup& iSetup) const override {
    const auto& cabling = iSetup.getData(cablingToken_);
    auto detIds = cabling.getKnownDetIds();
    std::ranges::sort(detIds);
    const uint32_t event = iEvent.id().event();
    const uint32_t pattern = event % 5;
    std::mt19937 random(event);
    // the modules that get more than the others start at another one in each event
    const uint32_t first = random() % detIds.size();

    constexpr int kQCoreRows = 168, kQCores = kQCoreRows * 54;  // of a chip
    int hitmap = 0;
    std::array<bool, 5> full{};  // by the number of chips
    std::vector<edm::DetSet<PixelDigi>> modules;
    modules.reserve(detIds.size());
    for (uint32_t m = 0; m < detIds.size(); ++m)
      modules.emplace_back(detIds[m]);
    for (uint32_t i = 0; i < detIds.size() && pattern != 0; ++i) {
      auto& module = modules[(first + i) % detIds.size()];
      const int nChips = ChipModuleMap::nChips(cabling.getModuleInfo(module.id).subtype);
      const int nRows = nChips == 4 ? 1354 : 672;
      const int nCols = nChips == 1 ? 216 : 434;
      const int nPixels = nRows * nCols;
      auto hit = [&](int row, int col) { module.push_back(PixelDigi(row, col, random() % 16)); };

      if (pattern == 2 && hitmap < 65535) {
        const int row = nChips == 4 && random() % 2 ? 682 : 0;
        const int col = nChips > 1 && random() % 2 ? 218 : 0;
        for (int q = 0; q < kQCores && hitmap < 65535; ++q) {
          ++hitmap;
          for (int bit = 0; bit < 16; ++bit)
            if (hitmap >> bit & 1)
              hit(row + 4 * (q % kQCoreRows) + bit / 4, col + 4 * (q / kQCoreRows) + bit % 4);
        }
      } else if (pattern == 3) {
        const double fraction = i % 500 == 0 ? 0.3 : 1e-5 * std::pow(200., random() / 4294967296.);
        std::geometric_distribution<int> skip(fraction);
        for (int pixel = skip(random); pixel < nPixels; pixel += 1 + skip(random))
          hit(pixel / nCols, pixel % nCols);
      } else if (pattern == 4 && !full[nChips]) {
        full[nChips] = true;
        for (int pixel = 0; pixel < nPixels; ++pixel)
          hit(pixel / nCols, pixel % nCols);
      } else if (i % 5 != 0) {
        const int pixel = random() % nPixels;
        hit(pixel / nCols, pixel % nCols);
      }
    }
    iEvent.put(digiPutToken_, std::make_unique<edm::DetSetVector<PixelDigi>>(modules, true));
  }

private:
  const edm::ESGetToken<TrackerDetToDTCELinkCablingMap, TrackerDetToDTCELinkCablingMapRcd> cablingToken_;
  const edm::EDPutTokenT<edm::DetSetVector<PixelDigi>> digiPutToken_;
};

DEFINE_FWK_MODULE(Phase2ITDigiPattern);
