bool Ath10kPCIDevice::prepareRXReserve()
{
    if (!ATH10K_RX_RESERVE)
        return true;

    // Preparation is called before the data path is enabled. If a previous
    // attempt left a partial resource set (or a caller retries preparation),
    // drain it before replacing any pointer. releaseRXReserve() is idempotent.
    if (_rxReserveRuntime.hasResources() || _rxReserveRuntime.count())
        releaseRXReserve();
    if (!_rxReserveRuntime.beginPrepare())
        return false;

    _rxReserveTimerContext = new Ath10kRXReserveTimerContext;
    if (!_rxReserveTimerContext || !_rxReserveTimerContext->initializeContext()) {
        if (_rxReserveTimerContext)
            _rxReserveTimerContext->release();
        _rxReserveTimerContext = nullptr;
        _rxReserveRuntime.beginRelease();
        _rxReserveRuntime.drain(this);
        _rxReserveRuntime.releaseHandles();
        return false;
    }
    _rxReserveTimerContext->device = this;

    auto rollback = [this]() {
        releaseRXReserve();
        return false;
    };

    if (!_rxReserveRuntime.prepare(_rxReserveTimerContext, rxReserveTimerFired))
        return rollback();

    // Before starting data service, prime a bounded reserve. Individual mbuf
    // allocation failures remain recoverable and retain direct-allocation
    // fallback; only failure to arm the refill timer aborts preparation.
    for (UInt32 i = 0; i < Ath10k::kRXReserveCapacity / Ath10k::kRXReserveRefillBudget; ++i)
        refillRXReserve();
    if (!_rxReserveRuntime.arm(10))
        return rollback();
    if (!_rxReserveRuntime.activate())
        return rollback();
    return true;
}
mbuf_t Ath10kPCIDevice::allocateRXReservePacket(UInt32 size)
{
    return allocatePacket(size);
}
bool Ath10kPCIDevice::validateRXReservePacket(mbuf_t packet, UInt32 size)
{
    return packet && !mbuf_next(packet) && mbuf_len(packet) >= size;
}
void Ath10kPCIDevice::freeRXReservePacket(mbuf_t packet)
{
    freePacket(packet);
}
void Ath10kPCIDevice::finalizeRXReservePacket(mbuf_t packet, UInt32 size)
{
    // Reserve entries are single mbufs, so both lengths can shrink without
    // leaving trailing data in an mbuf chain.
    mbuf_setlen(packet, size);
    mbuf_pkthdr_setlen(packet, size);
}
void Ath10kPCIDevice::refillRXReserve()
{
    _rxReserveRuntime.refill(
        Ath10k::kRXReserveRefillBudget, Ath10k::kEthernetFrameMax, *this,
        _perf.reserveFailures, _perf.reserveRefills);
}
void Ath10kPCIDevice::rxReserveTimerFired(OSObject *owner, IOTimerEventSource *timer)
{
    auto *context = OSDynamicCast(Ath10kRXReserveTimerContext, owner);
    auto *self = context ? context->device : nullptr;
    if (!self)
        return;
    // The OSObject proxy is independently owned from the embedded C++ Runtime.
    // Scheduling policy and low-water/rearm handling remain in the Runtime.
    self->_rxReserveRuntime.timerFired(
        timer, Ath10k::kRXReserveLowWater,
        [self]() { self->refillRXReserve(); }, self->_perf.reserveFailures);
}
mbuf_t Ath10kPCIDevice::takeRXPacket(UInt32 length)
{
    return _rxReserveRuntime.take(
        length, Ath10k::kEthernetFrameMax, *this,
        _perf.reserveHits, _perf.reserveMisses);
}
bool Ath10kPCIDevice::pauseRXReserve()
{
    // A failed WorkLoop barrier must prevent timer/lock destruction. The caller
    // may retry teardown; the Runtime keeps its handles intact until drained.
    return _rxReserveRuntime.drain(this);
}
void Ath10kPCIDevice::releaseRXReserve()
{
    // Caller contract: the WMI/runtime WorkLoop has already been stopped and
    // drained before this method is entered. RX consumers call takeRXPacket()
    // only from that serialized runtime path. First drain the independent
    // reserve WorkLoop; only then may timer, mbufs, and lock be destroyed.
    if (!_rxReserveRuntime.releasing() && !_rxReserveRuntime.beginRelease())
        return;
    if (!pauseRXReserve())
        return;
    // Runtime is already stopped and the reserve worker has been drained.
    _rxReserveRuntime.releasePackets(*this);
    if (!_rxReserveRuntime.releaseHandles())
        return;
    if (_rxReserveTimerContext) {
        _rxReserveTimerContext->device = nullptr;
        _rxReserveTimerContext->release();
        _rxReserveTimerContext = nullptr;
    }
}
