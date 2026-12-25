# PixelDigiToRawAlpakaProducer_cfg.py with the digis of its Alpaka unpacker compared to the packed ones, to those of
# RawToPixelProducer, and to those of the same Alpaka unpacker on the serial backend. The job fails if they differ.
#   pattern=1    packs made-up digis in place of the simulated ones, without an input file (Phase2ITDigiPattern.cc)
#   damage=all   damages the raw data of every 7th module first, in four ways that take turns; one way only with offset,
#                overrun, truncate or extrachip (Phase2ITRawCorruptor.cc). Not compared to the packed digis then.
#   copies=8     runs that many Alpaka unpackers on every event, at the same time
#   fill=1       overwrites the GPU's and its host buffers when they are allocated and freed, so that a wrong use shows
import os
import sys

extra = dict(pattern='0', damage='', copies='1', fill='0')
for name in extra:
    for arg in [arg for arg in sys.argv if arg.startswith(name + '=')]:
        extra[name] = arg.split('=', 1)[1]
        sys.argv.remove(arg)
cfg = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'PixelDigiToRawAlpakaProducer_cfg.py')
exec(compile(open(cfg).read(), cfg, 'exec'))

if int(extra['pattern']):
    process.source = cms.Source('EmptySource')
    process.Phase2ITDigiPattern = cms.EDProducer('Phase2ITDigiPattern')
    process.p.insert(0, process.Phase2ITDigiPattern)
    process.PixelToBitStreamProducer.siPixelDigi = cms.InputTag('Phase2ITDigiPattern')

if extra['damage']:
    process.Phase2ITRawCorruptor = cms.EDProducer('Phase2ITRawCorruptor',
        src=cms.InputTag('BitStreamToRawProducer'),
        kind=cms.string(extra['damage']),
        every=cms.uint32(7),
    )
    process.p.insert(process.p.index(process.RawToPixelProducer), process.Phase2ITRawCorruptor)
    for unpacker in (process.RawToPixelProducer, process.Phase2ITRawToPixelProducer):
        unpacker.fedRawDataCollection = cms.InputTag('Phase2ITRawCorruptor')

from HeterogeneousCore.AlpakaCore.functions import makeSerialClone
process.Phase2ITRawToPixelProducerSerial = makeSerialClone(process.Phase2ITRawToPixelProducer)
process.p += process.Phase2ITRawToPixelProducerSerial

for copy in [''] + list(range(1, int(extra['copies']))):
    unpacker = 'Phase2ITRawToPixelProducer%s' % copy
    if copy:
        setattr(process, unpacker, process.Phase2ITRawToPixelProducer.clone())
        process.p.insert(process.p.index(process.Phase2ITRawToPixelProducerSerial), getattr(process, unpacker))
    compare = cms.EDAnalyzer('Phase2ITDigiCompare',
        packed=cms.InputTag('') if extra['damage'] else process.PixelToBitStreamProducer.siPixelDigi,
        cpu=cms.InputTag('RawToPixelProducer'),
        alpaka=cms.InputTag(unpacker),
        serial=cms.InputTag('Phase2ITRawToPixelProducerSerial'),
        gapMode=cms.string(options.gapMode),
        dropTot=cms.bool(dropTot),
    )
    setattr(process, 'Phase2ITDigiCompare%s' % copy, compare)
    process.p += compare

if int(extra['fill']):
    for backend in ('CudaAsync', 'ROCmAsync'):
        process.load('HeterogeneousCore.AlpakaServices.AlpakaService%s_cfi' % backend)
        service = getattr(process, 'AlpakaService' + backend)
        for allocator in (service.hostAllocator, service.deviceAllocator):
            allocator.fillAllocations = True
            allocator.fillCaches = True
