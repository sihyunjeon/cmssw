// Compares the digis of the Alpaka unpacker with those of RawToPixelProducer, and its whole collection, row by row,
// with the one that the Alpaka unpacker makes on the serial backend. The job fails if anything differs.

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <vector>

#include "DataFormats/Common/interface/DetSetVector.h"
#include "DataFormats/SiPixelDigi/interface/PixelDigi.h"
#include "DataFormats/SiPixelDigiSoA/interface/SiPixelDigisHost.h"
#include "FWCore/Framework/interface/Event.h"
#include "FWCore/Framework/interface/MakerMacros.h"
#include "FWCore/Framework/interface/one/EDAnalyzer.h"
#include "FWCore/MessageLogger/interface/MessageLogger.h"
#include "FWCore/ParameterSet/interface/ParameterSet.h"
#include "FWCore/Utilities/interface/Exception.h"

class Phase2ITDigiCompare : public edm::one::EDAnalyzer<> {
public:
  explicit Phase2ITDigiCompare(const edm::ParameterSet& iConfig)
      : cpuToken_(consumes(iConfig.getParameter<edm::InputTag>("cpu"))),
        alpakaToken_(consumes(iConfig.getParameter<edm::InputTag>("alpaka"))),
        serialToken_(consumes(iConfig.getParameter<edm::InputTag>("serial"))) {}

  void analyze(const edm::Event& iEvent, const edm::EventSetup&) override {
    // a digi as one number: module (32 bits), row (12), column (12) and ADC (8)
    auto key = [](uint32_t detId, uint32_t row, uint32_t col, uint32_t adc) {
      return (uint64_t(detId) << 32) | (row << 20) | (col << 8) | adc;
    };
    std::vector<uint64_t> cpu;
    for (const auto& module : iEvent.get(cpuToken_))
      for (const auto& digi : module)
        cpu.push_back(key(module.id, digi.row(), digi.column(), digi.adc()));
    const auto& digis = iEvent.get(alpakaToken_);
    const auto a = digis.const_view();
    std::vector<uint64_t> alpaka;
    for (uint32_t i = 0; i < digis.nDigis(); ++i)
      alpaka.push_back(key(a[i].rawIdArr(), a[i].xx(), a[i].yy(), a[i].adc()));
    std::ranges::sort(cpu);
    std::ranges::sort(alpaka);
    std::vector<uint64_t> onlyCpu, onlyAlpaka;
    std::ranges::set_difference(cpu, alpaka, std::back_inserter(onlyCpu));
    std::ranges::set_difference(alpaka, cpu, std::back_inserter(onlyAlpaka));

    // all columns, with the spare row after the digis
    const auto s = iEvent.get(serialToken_).const_view();
    const auto [common, all] = std::minmax({a.metadata().size(), s.metadata().size()});
    uint64_t otherRows = all - common;
    for (int i = 0; i < common; ++i)
      otherRows += a[i].clus() != s[i].clus() || a[i].pdigi() != s[i].pdigi() || a[i].rawIdArr() != s[i].rawIdArr() ||
                   a[i].adc() != s[i].adc() || a[i].xx() != s[i].xx() || a[i].yy() != s[i].yy() ||
                   a[i].moduleId() != s[i].moduleId() || a[i].rawADC() != s[i].rawADC();

    ++nEvents_;
    nCpu_ += cpu.size();
    nAlpaka_ += alpaka.size();
    nOnlyCpu_ += onlyCpu.size();
    nOnlyAlpaka_ += onlyAlpaka.size();
    nOtherRows_ += otherRows;
    if (!onlyCpu.empty() || !onlyAlpaka.empty() || otherRows != 0)
      edm::LogPrint("Phase2ITDigiCompare")
          << "DIFFERENT: event " << iEvent.id().event() << ", digis " << cpu.size() << " cpu and " << alpaka.size()
          << " alpaka, only cpu " << onlyCpu.size() << ", only alpaka " << onlyAlpaka.size() << ", rows not as serial "
          << otherRows;
  }

  void endJob() override {
    edm::LogPrint("Phase2ITDigiCompare") << "TOTAL: events " << nEvents_ << ", digis " << nCpu_ << " cpu and "
                                         << nAlpaka_ << " alpaka, only cpu " << nOnlyCpu_ << ", only alpaka "
                                         << nOnlyAlpaka_ << ", rows not as serial " << nOtherRows_;
    if (nOnlyCpu_ + nOnlyAlpaka_ + nOtherRows_ != 0)
      throw cms::Exception("Phase2ITDigiCompare") << "the digis differ";
  }

private:
  const edm::EDGetTokenT<edm::DetSetVector<PixelDigi>> cpuToken_;
  const edm::EDGetTokenT<SiPixelDigisHost> alpakaToken_, serialToken_;
  uint64_t nEvents_ = 0, nCpu_ = 0, nAlpaka_ = 0, nOnlyCpu_ = 0, nOnlyAlpaka_ = 0, nOtherRows_ = 0;
};

DEFINE_FWK_MODULE(Phase2ITDigiCompare);
