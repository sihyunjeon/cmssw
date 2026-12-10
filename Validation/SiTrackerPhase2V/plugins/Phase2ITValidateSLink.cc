// -*- C++ -*-
// Package:    Validation/SiTrackerPhase2V
// Class:      Phase2ITValidateSLink
// Description: Validate the per-slink occupancy DQM
//
// Author: Lacey Dishman, Sihyun Jeon (Boston University)
// Written: August 2026

#include <algorithm>
#include <string>
#include <vector>

#include "CondFormats/DataRecord/interface/TrackerDetToDTCELinkCablingMapRcd.h"
#include "CondFormats/SiPhase2TrackerObjects/interface/TrackerDetToDTCELinkCablingMap.h"
#include "DataFormats/Common/interface/Handle.h"
#include "DataFormats/FEDRawData/interface/RawDataBuffer.h"
#include "DQM/SiTrackerPhase2/interface/TrackerPhase2DQMUtil.h"
#include "DQMServices/Core/interface/DQMEDAnalyzer.h"
#include "DQMServices/Core/interface/DQMStore.h"
#include "DQMServices/Core/interface/MonitorElement.h"
#include "FWCore/Framework/interface/Event.h"
#include "FWCore/Framework/interface/EventSetup.h"
#include "FWCore/Framework/interface/MakerMacros.h"
#include "FWCore/MessageLogger/interface/MessageLogger.h"
#include "FWCore/ParameterSet/interface/ConfigurationDescriptions.h"
#include "FWCore/ParameterSet/interface/ParameterSet.h"
#include "FWCore/ParameterSet/interface/ParameterSetDescription.h"
#include "FWCore/Utilities/interface/ESGetToken.h"
#include "FWCore/Utilities/interface/InputTag.h"
#include "FWCore/Utilities/interface/TransitionAction.h"

namespace {
  // Books the PSet's histogram for one label: name '<name>_<label>', the label goes into the title's {}
  dqm::reco::MonitorElement* book1DPerLabel(const edm::ParameterSet& hpars,
                                            dqm::reco::DQMStore::IBooker& ibooker,
                                            const std::string& label) {
    edm::ParameterSet ps;
    ps.copyForModify(hpars);
    ps.addParameter<std::string>("name", hpars.getParameter<std::string>("name") + "_" + label);
    return phase2tkutil::book1DFromPSet(ps, ibooker, label);
  }
}  // namespace

class Phase2ITValidateSLink : public DQMEDAnalyzer {
public:
  explicit Phase2ITValidateSLink(const edm::ParameterSet& iConfig);
  ~Phase2ITValidateSLink() override = default;
  void dqmBeginRun(const edm::Run& iRun, const edm::EventSetup& iSetup) override;
  void analyze(const edm::Event& iEvent, const edm::EventSetup& iSetup) override;
  void bookHistograms(DQMStore::IBooker& ibooker, edm::Run const& iRun, edm::EventSetup const& iSetup) override;
  static void fillDescriptions(edm::ConfigurationDescriptions& descriptions);

private:
  void bookDTCHistos(DQMStore::IBooker& ibooker, double occMin, double occMax);

  const edm::ParameterSet config_;
  const edm::EDGetTokenT<RawDataBuffer> rawDataToken_;
  const edm::ESGetToken<TrackerDetToDTCELinkCablingMap, TrackerDetToDTCELinkCablingMapRcd> cablingMapToken_;

  const double trigger_rate_;
  const double slink_bandwidth_;
  const std::string folder_;

  const TrackerDetToDTCELinkCablingMap* cablingMap_ = nullptr;

  // dtcIds_ / nDTCs_ are populated from the cabling map in dqmBeginRun
  int nDTCs_ = 36;
  int nslinksPerDTC_ = 16;
  std::vector<int> dtcIds_;

  MonitorElement* me_nEvents_ = nullptr;  // event counter, used by the harvester for normalization
  MonitorElement* me_slinkOccupancy_ = nullptr;

  // Per-DTC: 16 SLink bins, <occupancy> with across-event RMS error bars
  std::vector<MonitorElement*> mes_slinkOccupancyPerDTC_;
  std::vector<MonitorElement*> mes_slinkSpectrumOccupancyPerDTC_;

  // Per-DTC data size per event, summed over the 16 SLinks of the DTC
  std::vector<MonitorElement*> mes_dataSizePerDTC_;

  // Cross-DTC overview + 2D heatmap
  MonitorElement* me_slinkOccupancyByDTC_ = nullptr;
  MonitorElement* me_slinkOccupancyMap_ = nullptr;

  // Full spectrum occupancy per DTC
  MonitorElement* me_slinkOccupancyVsDTC_ = nullptr;
};

Phase2ITValidateSLink::Phase2ITValidateSLink(const edm::ParameterSet& iConfig)
    : config_(iConfig),
      rawDataToken_(consumes<RawDataBuffer>(iConfig.getParameter<edm::InputTag>("src"))),
      cablingMapToken_(esConsumes<TrackerDetToDTCELinkCablingMap,
                                  TrackerDetToDTCELinkCablingMapRcd,
                                  edm::TransitionAction::BeginRun>()),
      trigger_rate_(iConfig.getUntrackedParameter<double>("trigger_rate", 750.0e3)),
      slink_bandwidth_(iConfig.getUntrackedParameter<double>("slink_bandwidth", 25.0e9)),
      folder_(iConfig.getUntrackedParameter<std::string>("folder", "InnerTrackerV/SLink")) {
  edm::LogInfo("Phase2ITValidateSLink") << ">>> Construct Phase2ITValidateSLink";
}

void Phase2ITValidateSLink::dqmBeginRun(const edm::Run&, const edm::EventSetup& iSetup) {
  cablingMap_ = &iSetup.getData(cablingMapToken_);

  auto known = cablingMap_->getKnownDTCIdsWithIndex();
  dtcIds_.assign(known.size(), 0);
  for (const auto& [idx, dtcId] : known)
    dtcIds_[idx] = dtcId;
  nDTCs_ = dtcIds_.size();
}

void Phase2ITValidateSLink::bookHistograms(DQMStore::IBooker& ibooker, edm::Run const&, edm::EventSetup const&) {
  ibooker.setCurrentFolder(folder_);

  me_nEvents_ = ibooker.book1D("nEvents", "Processed events;;Events", 1, 0., 1.);

  // the occupancy axis of every ME follows the slinkOccupancy PSet
  const edm::ParameterSet occPSet = config_.getParameter<edm::ParameterSet>("slinkOccupancy");
  const int occBins = occPSet.getParameter<int32_t>("NxBins");
  const double occMin = occPSet.getParameter<double>("xmin");
  const double occMax = occPSet.getParameter<double>("xmax");
  me_slinkOccupancy_ = phase2tkutil::book1DFromPSet(occPSet, ibooker);

  bookDTCHistos(ibooker, occMin, occMax);

  // Cross-DTC overview: 1 bin per DTC, <occupancy> with across-event RMS error bars
  me_slinkOccupancyByDTC_ = ibooker.bookProfile("slinkOccupancyByDTC",
                                                "Mean SLink Occupancy Averaged Over DTCs;DTC;<Occupancy>",
                                                nDTCs_,
                                                -0.5,
                                                nDTCs_ - 0.5,
                                                occMin,
                                                occMax);
  me_slinkOccupancyByDTC_->getTH1()->SetMinimum(0);
  me_slinkOccupancyByDTC_->getTH1()->SetMaximum(occMax);

  me_slinkOccupancyMap_ = ibooker.bookProfile2D("slinkOccupancyMap",
                                                "Mean SLink Occupancy;DTC;SLink Index;<Occupancy>",
                                                nDTCs_,
                                                -0.5,
                                                nDTCs_ - 0.5,
                                                nslinksPerDTC_,
                                                -0.5,
                                                nslinksPerDTC_ - 0.5,
                                                occMin,
                                                occMax);
  me_slinkOccupancyMap_->getTH1()->SetStats(false);
  me_slinkOccupancyMap_->getTH1()->SetMinimum(0);
  me_slinkOccupancyMap_->getTH1()->SetMaximum(occMax);
  me_slinkOccupancyMap_->getTH1()->SetOption("COLZ");

  me_slinkOccupancyVsDTC_ = ibooker.book2D("slinkOccupancyVsDTC",
                                           "Full Spectrum SLink Occupancy;DTC;Occupancy",
                                           nDTCs_,
                                           -0.5,
                                           nDTCs_ - 0.5,
                                           occBins,
                                           occMin,
                                           occMax);
  me_slinkOccupancyVsDTC_->getTH1()->SetStats(false);
  me_slinkOccupancyVsDTC_->getTH1()->SetOption("COLZ");

  // Label DTC axes with the real DTC numbers (11-19, 21-29, ...) instead of index
  for (int i = 0; i < nDTCs_; ++i) {
    me_slinkOccupancyByDTC_->setBinLabel(i + 1, std::to_string(dtcIds_[i]), 1);
    me_slinkOccupancyMap_->setBinLabel(i + 1, std::to_string(dtcIds_[i]), 1);
    me_slinkOccupancyVsDTC_->setBinLabel(i + 1, std::to_string(dtcIds_[i]), 1);
  }
}

void Phase2ITValidateSLink::bookDTCHistos(DQMStore::IBooker& ibooker, double occMin, double occMax) {
  const edm::ParameterSet spectrumPSet = config_.getParameter<edm::ParameterSet>("slinkSpectrumOccupancyPerDTC");
  const edm::ParameterSet dataSizePSet = config_.getParameter<edm::ParameterSet>("dataSizePerDTC");
  mes_slinkOccupancyPerDTC_.assign(nDTCs_, nullptr);
  mes_slinkSpectrumOccupancyPerDTC_.assign(nDTCs_, nullptr);
  mes_dataSizePerDTC_.assign(nDTCs_, nullptr);

  for (int i = 0; i < nDTCs_; ++i) {
    const std::string dtc = std::to_string(dtcIds_[i]);
    mes_slinkOccupancyPerDTC_[i] =
        ibooker.bookProfile(("slinkOccupancyPerDTC_" + dtc).c_str(),
                            ("Mean SLink Occupancy, DTC " + dtc + ";SLink Index;<Occupancy>").c_str(),
                            nslinksPerDTC_,
                            -0.5,
                            nslinksPerDTC_ - 0.5,
                            occMin,
                            occMax);
    mes_slinkOccupancyPerDTC_[i]->getTH1()->SetMinimum(0);
    mes_slinkOccupancyPerDTC_[i]->getTH1()->SetMaximum(occMax);

    mes_slinkSpectrumOccupancyPerDTC_[i] = book1DPerLabel(spectrumPSet, ibooker, dtc);
    mes_dataSizePerDTC_[i] = book1DPerLabel(dataSizePSet, ibooker, dtc);
  }
}

void Phase2ITValidateSLink::analyze(const edm::Event& iEvent, const edm::EventSetup&) {
  edm::Handle<RawDataBuffer> raw;
  iEvent.getByToken(rawDataToken_, raw);
  if (!raw.isValid())
    return;

  me_nEvents_->Fill(0.5);

  // Data size of this event per DTC, accumulated over its SLinks
  std::vector<double> dtcBits(nDTCs_, 0.);

  // fedId = dtcIndex * SLINKS_PER_DTC + slinkId.
  for (auto it = raw->map().cbegin(); it != raw->map().cend(); ++it) {
    const int fid = static_cast<int>(it->first);

    const int dtcIdx = fid / nslinksPerDTC_;
    const int slinkId = fid % nslinksPerDTC_;
    if (dtcIdx >= nDTCs_)
      continue;

    const double fragBits = static_cast<double>(raw->fragmentData(it).size()) * 8.0;
    const double occupancy = (fragBits * trigger_rate_) / slink_bandwidth_;

    if (me_slinkOccupancy_)
      me_slinkOccupancy_->Fill(occupancy);
    mes_slinkOccupancyPerDTC_[dtcIdx]->Fill(slinkId, occupancy);
    if (auto* me = mes_slinkSpectrumOccupancyPerDTC_[dtcIdx])
      me->Fill(occupancy);
    me_slinkOccupancyByDTC_->Fill(dtcIdx, occupancy);
    me_slinkOccupancyMap_->Fill(dtcIdx, slinkId, occupancy);
    me_slinkOccupancyVsDTC_->Fill(dtcIdx, occupancy);
    dtcBits[dtcIdx] += fragBits;
  }

  for (int i = 0; i < nDTCs_; ++i) {
    if (dtcBits[i] > 0. && mes_dataSizePerDTC_[i] != nullptr)
      mes_dataSizePerDTC_[i]->Fill(dtcBits[i] / 1000.);  // bits -> kb
  }
}

void Phase2ITValidateSLink::fillDescriptions(edm::ConfigurationDescriptions& descriptions) {
  edm::ParameterSetDescription desc;
  desc.add<edm::InputTag>("src", edm::InputTag("BitStreamToRawProducer"));
  desc.addUntracked<double>("trigger_rate", 750.0e3);
  desc.addUntracked<double>("slink_bandwidth", 25.0e9);
  desc.addUntracked<std::string>("folder", "InnerTrackerV/SLink");
  phase2tkutil::add1DDesc(desc,
                          "slinkOccupancy",
                          "slinkOccupancy",
                          "Full Spectrum SLink Occupancy",
                          "Occupancy",
                          "Per-event SLink entries",
                          80,
                          0.,
                          1.6);
  phase2tkutil::add1DDesc(desc,
                          "slinkSpectrumOccupancyPerDTC",
                          "slinkSpectrumOccupancyPerDTC",
                          "Full Spectrum SLink Occupancy, DTC {}",
                          "Occupancy",
                          "Per-event SLink entries",
                          80,
                          0.,
                          1.6);
  phase2tkutil::add1DDesc(desc,
                          "dataSizePerDTC",
                          "dataSizePerDTC",
                          "Data Size per Event, DTC {}",
                          "data size [kb]",
                          "Events",
                          100,
                          0.,
                          800.);
  descriptions.add("Phase2ITValidateSLink", desc);
}

DEFINE_FWK_MODULE(Phase2ITValidateSLink);
