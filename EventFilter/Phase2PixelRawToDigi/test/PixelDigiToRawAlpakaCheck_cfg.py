# PixelDigiToRawAlpakaProducer_cfg.py with the digis of its Alpaka unpacker compared to those of RawToPixelProducer, and
# to those of the same Alpaka unpacker on the serial backend. The job fails if they differ.
#   damage=all   damages the raw data of every 7th module first, in four ways that take turns; one way only with offset,
#                overrun, truncate or extrachip (Phase2ITRawCorruptor.cc)
import os
import sys

cfg = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'PixelDigiToRawAlpakaProducer_cfg.py')
damage = [arg.split('=', 1)[1] for arg in sys.argv if arg.startswith('damage=')]
sys.argv = [arg for arg in sys.argv if not arg.startswith('damage=')]
exec(compile(open(cfg).read(), cfg, 'exec'))

from HeterogeneousCore.AlpakaCore.functions import makeSerialClone
process.Phase2ITRawToPixelProducerSerial = makeSerialClone(process.Phase2ITRawToPixelProducer)
process.p += process.Phase2ITRawToPixelProducerSerial

if damage:
    process.Phase2ITRawCorruptor = cms.EDProducer('Phase2ITRawCorruptor',
        src=cms.InputTag('BitStreamToRawProducer'),
        kind=cms.string(damage[0]),
        every=cms.uint32(7),
    )
    process.p.insert(process.p.index(process.RawToPixelProducer), process.Phase2ITRawCorruptor)
    for unpacker in (process.RawToPixelProducer, process.Phase2ITRawToPixelProducer,
                     process.Phase2ITRawToPixelProducerSerial):
        unpacker.fedRawDataCollection = cms.InputTag('Phase2ITRawCorruptor')

process.Phase2ITDigiCompare = cms.EDAnalyzer('Phase2ITDigiCompare',
    cpu=cms.InputTag('RawToPixelProducer'),
    alpaka=cms.InputTag('Phase2ITRawToPixelProducer'),
    serial=cms.InputTag('Phase2ITRawToPixelProducerSerial'),
)
process.p += process.Phase2ITDigiCompare
