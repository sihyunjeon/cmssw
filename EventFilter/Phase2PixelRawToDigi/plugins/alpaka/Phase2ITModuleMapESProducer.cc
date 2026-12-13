// -*- C++ -*-
// Package:    EventFilter/Phase2PixelRawToDigi
// Class:      Phase2ITModuleMapESProducer
// Description: Flattens the cabling map and tracker geometry into the unpacking kernels' tables, once per IOV
// Maintainer: Si Hyun Jeon, shjeon@cern.ch

#include <optional>
#include <stdexcept>
#include <vector>

#include "CondFormats/SiPhase2TrackerObjects/interface/TrackerDetToDTCELinkCablingMap.h"
#include "DataFormats/Phase2TrackerDigi/interface/ChipModuleMap.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITModuleMapHost.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITModuleMapRecord.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/SLinkModuleMap.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/alpaka/Phase2ITModuleMapDevice.h"
#include "FWCore/ParameterSet/interface/ConfigurationDescriptions.h"
#include "FWCore/ParameterSet/interface/ParameterSet.h"
#include "FWCore/ParameterSet/interface/ParameterSetDescription.h"
#include "FWCore/Utilities/interface/ESGetToken.h"
#include "FWCore/Utilities/interface/Exception.h"
#include "Geometry/CommonTopologies/interface/GeomDet.h"
#include "Geometry/CommonTopologies/interface/SimplePixelTopology.h"
#include "Geometry/TrackerGeometryBuilder/interface/TrackerGeometry.h"
#include "HeterogeneousCore/AlpakaCore/interface/alpaka/ESProducer.h"
#include "HeterogeneousCore/AlpakaInterface/interface/config.h"
#include "HeterogeneousCore/AlpakaInterface/interface/memory.h"

namespace ALPAKA_ACCELERATOR_NAMESPACE {

  namespace {
    // SiPixelClustersSoA's size, which the clusterizer indexes by moduleId (SiPixelPhase2DigiToCluster.cc)
    constexpr int kMaxModuleId = pixelTopology::Phase2::numberOfModules;
  }  // namespace

  class Phase2ITModuleMapESProducer : public ESProducer {
  public:
    Phase2ITModuleMapESProducer(edm::ParameterSet const& iConfig) : ESProducer(iConfig) {
      auto cc = setWhatProduced(this);
      cablingToken_ = cc.consumes();
      geomToken_ = cc.consumes();
    }

    static void fillDescriptions(edm::ConfigurationDescriptions& descriptions) {
      edm::ParameterSetDescription desc;
      descriptions.addWithDefaultLabel(desc);
    }

    std::optional<Phase2ITModuleMapHost> produce(const Phase2ITModuleMapRecord& iRecord) {
      auto cabling = iRecord.getTransientHandle(cablingToken_);
      auto geom = iRecord.getTransientHandle(geomToken_);

      // FED order follows SLinkModuleMap
      SLinkModuleMap slinkMap(*cabling);
      std::vector<int32_t> fedIds, modStart;
      std::vector<uint16_t> modGeomIdx;
      std::vector<uint32_t> modDetId;
      std::vector<uint8_t> modNChips, modRowHalves, modColHalves;

      for (const auto& [fedId, detIds] : slinkMap.fedIdToDetIds()) {
        modStart.push_back(static_cast<int32_t>(modDetId.size()));
        fedIds.push_back(fedId);
        for (uint32_t detId : detIds) {
          if (!cabling->hasModuleInfo(detId))
            throw cms::Exception("Phase2ITModuleMapESProducer") << "No ModuleInfo in cabling map for detId " << detId;
          const auto* det = geom->idToDetUnit(DetId(detId));
          if (det == nullptr)
            throw cms::Exception("Phase2ITModuleMapESProducer") << "No GeomDetUnit for detId " << detId;
          // an unknown subtype is a cabling error: it stops the job here, as it does in RawToPixelProducer
          const int subtype = static_cast<int>(cabling->getModuleInfo(detId).subtype);
          int nChips = 0;
          uint8_t rowHalves = 0, colHalves = 0;
          try {
            nChips = ChipModuleMap::nChips(subtype);
            for (int k = 0; k < nChips; ++k) {
              const auto [x, y] = ChipModuleMap::quadrantOf(subtype, k);
              rowHalves |= (x > 0) << k;
              colHalves |= (y > 0) << k;
            }
          } catch (const std::runtime_error& e) {
            throw cms::Exception("Phase2ITModuleMapESProducer") << e.what() << " for detId " << detId;
          }
          // checked before the narrowing cast
          const int geomIdx = det->index();
          if (geomIdx < 0 || geomIdx >= static_cast<int>(kMaxModuleId))
            throw cms::Exception("Phase2ITModuleMapESProducer")
                << "GeomDetUnit index " << geomIdx << " for detId " << detId << " is outside [0, " << kMaxModuleId
                << "); it is written to SiPixelDigisSoA::moduleId, which the clusterizer uses to index "
                << "SiPixelClustersSoA, allocated with that many entries.";
          modDetId.push_back(detId);
          modGeomIdx.push_back(static_cast<uint16_t>(geomIdx));
          modNChips.push_back(static_cast<uint8_t>(nChips));
          modRowHalves.push_back(rowHalves);
          modColHalves.push_back(colHalves);
        }
      }
      modStart.push_back(static_cast<int32_t>(modDetId.size()));

      const int32_t nModules = static_cast<int32_t>(modDetId.size());
      const int32_t nFeds = static_cast<int32_t>(fedIds.size());

      Phase2ITModuleMapHost product(cms::alpakatools::host(), nModules, nFeds + 1);
      auto mods = product.view().modules();
      for (int32_t m = 0; m < nModules; ++m) {
        mods[m].detId() = modDetId[m];
        mods[m].geomIdx() = modGeomIdx[m];
        mods[m].nChips() = modNChips[m];
        mods[m].rowHalves() = modRowHalves[m];
        mods[m].colHalves() = modColHalves[m];
      }
      auto feds = product.view().feds();
      for (int32_t f = 0; f <= nFeds; ++f) {
        feds[f].modStart() = modStart[f];
        feds[f].fedId() = (f < nFeds) ? fedIds[f] : -1;
      }
      return product;
    }

  private:
    edm::ESGetToken<TrackerDetToDTCELinkCablingMap, TrackerDetToDTCELinkCablingMapRcd> cablingToken_;
    edm::ESGetToken<TrackerGeometry, TrackerDigiGeometryRecord> geomToken_;
  };

}  // namespace ALPAKA_ACCELERATOR_NAMESPACE

#include "HeterogeneousCore/AlpakaCore/interface/alpaka/ModuleFactory.h"
DEFINE_FWK_EVENTSETUP_ALPAKA_MODULE(Phase2ITModuleMapESProducer);
