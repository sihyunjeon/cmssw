#ifndef EventFilter_Phase2PixelRawToDigi_interface_alpaka_Phase2ITModuleMapDevice_h
#define EventFilter_Phase2PixelRawToDigi_interface_alpaka_Phase2ITModuleMapDevice_h

#include "DataFormats/Portable/interface/alpaka/PortableCollection.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITModuleMapHost.h"
#include "EventFilter/Phase2PixelRawToDigi/interface/Phase2ITModuleMapSoA.h"
#include "HeterogeneousCore/AlpakaInterface/interface/config.h"

namespace ALPAKA_ACCELERATOR_NAMESPACE {

  using Phase2ITModuleMapDevice = PortableCollection<Phase2ITModuleMapSoA>;

}  // namespace ALPAKA_ACCELERATOR_NAMESPACE

ASSERT_DEVICE_MATCHES_HOST_COLLECTION(Phase2ITModuleMapDevice, Phase2ITModuleMapHost);

#endif  // EventFilter_Phase2PixelRawToDigi_interface_alpaka_Phase2ITModuleMapDevice_h
