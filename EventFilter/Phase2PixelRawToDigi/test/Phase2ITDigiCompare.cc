// Compares the digis of the Alpaka unpacker with those of RawToPixelProducer, and its whole collection, row by row,
// with the one that the Alpaka unpacker makes on the serial backend. Unless 'packed' is empty, both unpackers are also
// compared with the digis that went into the packer. The job fails if anything differs.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "DataFormats/Common/interface/DetSetVector.h"
#include "DataFormats/SiPixelDigi/interface/PixelDigi.h"
#include "DataFormats/SiPixelDigiSoA/interface/SiPixelDigisHost.h"
#include "FWCore/Framework/interface/Event.h"
#include "FWCore/Framework/interface/MakerMacros.h"
#include "FWCore/Framework/interface/global/EDAnalyzer.h"
#include "FWCore/MessageLogger/interface/MessageLogger.h"
#include "FWCore/ParameterSet/interface/ParameterSet.h"
#include "FWCore/Utilities/interface/Exception.h"

namespace {
  // a digi as one number: module (32 bits), row (12), column (12) and ADC (8)
  uint64_t key(uint32_t detId, uint32_t row, uint32_t col, uint32_t adc) {
    return (uint64_t(detId) << 32) | (row << 20) | (col << 8) | adc;
  }

  // the digis that only one of two sorted lists has
  std::vector<uint64_t> difference(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
    std::vector<uint64_t> d;
    std::ranges::set_symmetric_difference(a, b, std::back_inserter(d));
    return d;
  }

  // What the unpackers should give back, sorted. The pixels between a module's chips, rows 672-681 and columns 216-217,
  // are left out by DROP and added to the nearest pixel of a chip, up to an ADC of 15, by AGGREGATE.
  std::vector<uint64_t> expected(const edm::DetSetVector<PixelDigi>& packed, const std::string& gapMode, bool dropTot) {
    std::vector<uint64_t> digis;
    for (const auto& module : packed)
      for (const auto& digi : module) {
        int row = digi.row(), col = digi.column();
        const bool rowGap = row >= 672 && row <= 681, colGap = col == 216 || col == 217;
        if (gapMode == "DROP" && (rowGap || colGap))
          continue;
        if (gapMode == "AGGREGATE" && rowGap)
          row = row <= 676 ? 671 : 682;
        if (gapMode == "AGGREGATE" && colGap)
          col = col == 216 ? 215 : 218;
        digis.push_back(key(module.id, row, col, digi.adc()));
      }
    std::ranges::sort(digis);
    std::vector<uint64_t> merged;
    merged.reserve(digis.size());
    for (const uint64_t digi : digis) {
      if (!merged.empty() && merged.back() >> 8 == digi >> 8)
        merged.back() = (digi >> 8 << 8) | std::min<uint64_t>(15, (merged.back() & 0xFF) + (digi & 0xFF));
      else
        merged.push_back(digi);
    }
    if (dropTot)
      for (uint64_t& digi : merged)
        digi = digi >> 8 << 8;
    return merged;
  }
}  // namespace

class Phase2ITDigiCompare : public edm::global::EDAnalyzer<> {
public:
  explicit Phase2ITDigiCompare(const edm::ParameterSet& iConfig)
      : cpuToken_(consumes(iConfig.getParameter<edm::InputTag>("cpu"))),
        alpakaToken_(consumes(iConfig.getParameter<edm::InputTag>("alpaka"))),
        serialToken_(consumes(iConfig.getParameter<edm::InputTag>("serial"))),
        gapMode_(iConfig.getParameter<std::string>("gapMode")),
        dropTot_(iConfig.getParameter<bool>("dropTot")) {
    const auto packed = iConfig.getParameter<edm::InputTag>("packed");
    if (!packed.label().empty())
      packedToken_ = consumes(packed);
  }

  void analyze(edm::StreamID, const edm::Event& iEvent, const edm::EventSetup&) const override {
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
    const auto notAsCpu = difference(cpu, alpaka);

    uint64_t nPacked = 0;
    std::vector<uint64_t> cpuNotAsPacked, alpakaNotAsPacked;
    if (!packedToken_.isUninitialized()) {
      const auto packed = expected(iEvent.get(packedToken_), gapMode_, dropTot_);
      nPacked = packed.size();
      cpuNotAsPacked = difference(packed, cpu);
      alpakaNotAsPacked = difference(packed, alpaka);
    }

    // all columns, with the spare row after the digis
    const auto s = iEvent.get(serialToken_).const_view();
    const auto [common, all] = std::minmax({a.metadata().size(), s.metadata().size()});
    uint64_t otherRows = all - common;
    for (int i = 0; i < common; ++i)
      otherRows += a[i].clus() != s[i].clus() || a[i].pdigi() != s[i].pdigi() || a[i].rawIdArr() != s[i].rawIdArr() ||
                   a[i].adc() != s[i].adc() || a[i].xx() != s[i].xx() || a[i].yy() != s[i].yy() ||
                   a[i].moduleId() != s[i].moduleId() || a[i].rawADC() != s[i].rawADC();

    ++nEvents_;
    nPacked_ += nPacked;
    nCpu_ += cpu.size();
    nAlpaka_ += alpaka.size();
    nCpuNotAsPacked_ += cpuNotAsPacked.size();
    nAlpakaNotAsPacked_ += alpakaNotAsPacked.size();
    nNotAsCpu_ += notAsCpu.size();
    nOtherRows_ += otherRows;
    if (cpuNotAsPacked.empty() && alpakaNotAsPacked.empty() && notAsCpu.empty() && otherRows == 0)
      return;
    edm::LogPrint out("Phase2ITDigiCompare");
    out << "DIFFERENT: event " << iEvent.id().event() << ", digis " << nPacked << " packed, " << cpu.size()
        << " cpu and " << alpaka.size() << " alpaka, not as packed " << cpuNotAsPacked.size() << " cpu and "
        << alpakaNotAsPacked.size() << " alpaka, alpaka not as cpu " << notAsCpu.size() << ", rows not as serial "
        << otherRows;
    for (size_t i = 0; i < std::min<size_t>(5, notAsCpu.size()); ++i)
      out << "\n  only " << (std::ranges::binary_search(cpu, notAsCpu[i]) ? "cpu" : "alpaka") << ": module "
          << (notAsCpu[i] >> 32) << ", row " << (notAsCpu[i] >> 20 & 0xFFF) << ", column " << (notAsCpu[i] >> 8 & 0xFFF)
          << ", ADC " << (notAsCpu[i] & 0xFF);
  }

  void endJob() override {
    edm::LogPrint("Phase2ITDigiCompare") << "TOTAL: events " << nEvents_ << ", digis " << nPacked_ << " packed, "
                                         << nCpu_ << " cpu and " << nAlpaka_ << " alpaka, not as packed "
                                         << nCpuNotAsPacked_ << " cpu and " << nAlpakaNotAsPacked_
                                         << " alpaka, alpaka not as cpu " << nNotAsCpu_ << ", rows not as serial "
                                         << nOtherRows_;
    if (nCpuNotAsPacked_ + nAlpakaNotAsPacked_ + nNotAsCpu_ + nOtherRows_ != 0)
      throw cms::Exception("Phase2ITDigiCompare") << "the digis differ";
  }

private:
  const edm::EDGetTokenT<edm::DetSetVector<PixelDigi>> cpuToken_;
  const edm::EDGetTokenT<SiPixelDigisHost> alpakaToken_, serialToken_;
  edm::EDGetTokenT<edm::DetSetVector<PixelDigi>> packedToken_;
  const std::string gapMode_;
  const bool dropTot_;
  mutable std::atomic<uint64_t> nEvents_{0}, nPacked_{0}, nCpu_{0}, nAlpaka_{0}, nCpuNotAsPacked_{0},
      nAlpakaNotAsPacked_{0}, nNotAsCpu_{0}, nOtherRows_{0};
};

DEFINE_FWK_MODULE(Phase2ITDigiCompare);
