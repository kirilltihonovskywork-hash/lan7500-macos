/* SPDX-License-Identifier: GPL-2.0 */

#include <os/log.h>
#include <DriverKit/IOLib.h>
#include <DriverKit/IOUserServer.h>
#include <DriverKit/OSNumber.h>
#include <DriverKit/OSData.h>
#include <DriverKit/OSBoolean.h>
#include <DriverKit/OSArray.h>
#include <DriverKit/OSDictionary.h>
#include <DriverKit/OSString.h>
#include <DriverKit/IOBufferMemoryDescriptor.h>
#include <USBDriverKit/IOUSBHostInterface.h>
#include <USBDriverKit/AppleUSBDefinitions.h>
#include <NetworkingDriverKit/IOUserNetworkEthernet.h>
#include <NetworkingDriverKit/IOUserNetworkPacketBufferPool.h>
#include <NetworkingDriverKit/IOUserNetworkTxSubmissionQueue.h>
#include <NetworkingDriverKit/IOUserNetworkTxCompletionQueue.h>
#include <NetworkingDriverKit/IOUserNetworkRxSubmissionQueue.h>
#include <NetworkingDriverKit/IOUserNetworkRxCompletionQueue.h>
#include <DriverKit/IODispatchQueue.h>
/* For the PHY tuning: snprintf builds the strings it publishes, and
 * clock_gettime_nsec_np(CLOCK_UPTIME_RAW) times it. */
#include <stdio.h>
#include <time.h>

#include "LAN7500Driver.h"
#include "LAN7500Driver_ivars.h"
#include "lan7500_regs.h"
#include "lan7500_proto.h"
#include "lan7500_init.h"
#include "lan7500_mii.h"

#define Log(fmt, ...) os_log(OS_LOG_DEFAULT, "LAN7500: " fmt, ##__VA_ARGS__)

/* The DIAG5 trace: what NetworkingDriverKit asks of this driver, and what we answer.
 * Compiled in only with `make TRACE=1` (see the Makefile's TRACE block). One prefix, so
 * a single predicate selects the whole trace:
 *   log stream --predicate 'eventMessage CONTAINS "DIAG5:"'
 *
 * The disabled form is `if (0) os_log(...)`, not an empty macro, so format strings and
 * arguments stay type-checked in every build. No call site may have a side effect in
 * its arguments; that is what makes discarding the evaluation safe.
 *
 * Pointers are logged as 0x%llx through (uint64_t)(uintptr_t) rather than %p: %p wants
 * a void * and -Wformat objects to anything else. */
#if LAN7500_TRACE
#define Diag(fmt, ...) os_log(OS_LOG_DEFAULT, "LAN7500: DIAG5: " fmt, ##__VA_ARGS__)
#else
#define Diag(fmt, ...) \
    do { if (0) os_log(OS_LOG_DEFAULT, "LAN7500: DIAG5: " fmt, ##__VA_ARGS__); } while (0)
#endif
#define DiagPtr(p)     ((uint64_t)(uintptr_t)(p))

/* Depth of each of the four packet queues. Matches the pool's packet count, which is the
 * real ceiling on packets in flight; generous for a 10 Mb/s half-duplex segment with one
 * transfer in flight per direction. */
#define LAN7500_QUEUE_CAPACITY LAN7500_POOL_PACKET_COUNT

/* Per-role queue ids, taken from the IOReport legend a working Apple driver publishes:
 * submission queues share id 0 across the two directions, while the completion queues
 * take 4 and 5. */
#define LAN7500_QID_TX_SUBMIT     0
#define LAN7500_QID_RX_SUBMIT     0
#define LAN7500_QID_TX_COMPLETE   4
#define LAN7500_QID_RX_COMPLETE   5

/* LAN7500Driver_IVars is defined in LAN7500Driver_ivars.h, shared with
 * LAN7500Driver_datapath.cpp: the class spans two translation units and both need the
 * layout. */

/* Private helper for releasing resources on Start() failure or Stop(). */
static void
ReleaseResources(LAN7500Driver *driver, IOService *provider);

bool
LAN7500Driver::init(void)
{
    if (!super::init()) {
        return false;
    }
    ivars = IONewZero(LAN7500Driver_IVars, 1);
    return ivars != nullptr;
}

void
LAN7500Driver::free(void)
{
    IOSafeDeleteNULL(ivars, LAN7500Driver_IVars, 1);
    super::free();
}

/* Vendor control transfers, identical in shape to the probe's usb_control_in/out:
 * 0xA1 reads a register, 0xA0 writes one, the offset rides in wIndex, and the
 * payload is a little-endian u32.
 *
 * Every transfer shares ctrlBuffer, and they arrive from more than one thread
 * (setInterfaceEnable's PHY work, setPromiscuousModeEnable), so ctrlLock is held from
 * filling the buffer to reading it back. Each transfer is atomic; a caller's sequence of
 * them is not, and needn't be: the callers touch distinct registers. */
kern_return_t
LAN7500Driver::readRegister(uint32_t offset, uint32_t *value)
{
    uint16_t transferred = 0;
    kern_return_t ret;

    if (value == nullptr || ivars->interface == nullptr || ivars->ctrlBuffer == nullptr) {
        return kIOReturnBadArgument;
    }
    if (ivars->ctrlLock == nullptr) {
        return kIOReturnNotReady;
    }

    IOLockLock(ivars->ctrlLock);
    ret = ivars->interface->DeviceRequest(
        (uint8_t)(kIOUSBDeviceRequestDirectionIn | kIOUSBDeviceRequestTypeVendor | kIOUSBDeviceRequestRecipientDevice),
        LAN7500_REQ_READ_REGISTER,
        0,
        (uint16_t)offset,
        sizeof(uint32_t),
        ivars->ctrlBuffer,
        &transferred,
        1000);
    uint32_t got = ((uint32_t)ivars->ctrlBytes[0])
                 | ((uint32_t)ivars->ctrlBytes[1] << 8)
                 | ((uint32_t)ivars->ctrlBytes[2] << 16)
                 | ((uint32_t)ivars->ctrlBytes[3] << 24);
    IOLockUnlock(ivars->ctrlLock);

    if (ret != kIOReturnSuccess) {
        Log("read 0x%03x failed: 0x%x", offset, ret);
        return ret;
    }
    if (transferred != sizeof(uint32_t)) {
        Log("read 0x%03x short: %u of 4 bytes", offset, transferred);
        return kIOReturnUnderrun;
    }

    *value = got;
    return kIOReturnSuccess;
}

kern_return_t
LAN7500Driver::writeRegister(uint32_t offset, uint32_t value)
{
    uint16_t transferred = 0;
    kern_return_t ret;

    if (ivars->interface == nullptr || ivars->ctrlBuffer == nullptr) {
        return kIOReturnBadArgument;
    }
    if (ivars->ctrlLock == nullptr) {
        return kIOReturnNotReady;
    }

    IOLockLock(ivars->ctrlLock);
    ivars->ctrlBytes[0] = (uint8_t)(value & 0xFF);
    ivars->ctrlBytes[1] = (uint8_t)((value >> 8) & 0xFF);
    ivars->ctrlBytes[2] = (uint8_t)((value >> 16) & 0xFF);
    ivars->ctrlBytes[3] = (uint8_t)((value >> 24) & 0xFF);

    ret = ivars->interface->DeviceRequest(
        (uint8_t)(kIOUSBDeviceRequestDirectionOut | kIOUSBDeviceRequestTypeVendor | kIOUSBDeviceRequestRecipientDevice),
        LAN7500_REQ_WRITE_REGISTER,
        0,
        (uint16_t)offset,
        sizeof(uint32_t),
        ivars->ctrlBuffer,
        &transferred,
        1000);
    IOLockUnlock(ivars->ctrlLock);

    if (ret != kIOReturnSuccess) {
        Log("write 0x%03x failed: 0x%x", offset, ret);
        return ret;
    }
    if (transferred != sizeof(uint32_t)) {
        Log("write 0x%03x short: %u of 4 bytes", offset, transferred);
        return kIOReturnUnderrun;
    }
    return kIOReturnSuccess;
}

/* Map the shared layer's own failure codes onto IOReturn. Anything else already IS an
 * IOReturn, because it came back out of one of the register thunks. */
static kern_return_t
sharedResultToIOReturn(int rc)
{
    switch (rc) {
    case 0:                                return kIOReturnSuccess;
    case LAN7500_INIT_ERR_BAD_ARG:        return kIOReturnBadArgument;
    case LAN7500_INIT_ERR_RESET_TIMEOUT:  return kIOReturnTimeout;
    case LAN7500_INIT_ERR_E2P_TIMEOUT:    return kIOReturnTimeout;
    case LAN7500_INIT_ERR_E2P_NO_EEPROM:  return kIOReturnNotFound;
    case LAN7500_INIT_ERR_MII_TIMEOUT:    return kIOReturnTimeout;
    case LAN7500_INIT_ERR_PHY_NOT_READY:  return kIOReturnNotReady;
    case LAN7500_INIT_ERR_PHY_VERIFY:     return kIOReturnIOError;
    default:                               return (kern_return_t)rc;
    }
}

/* Silent thunks for the shared MII and EEPROM layers. Unlike the init thunks below, these
 * do not log per access: per-access logging would flood the log (an EEPROM read is dozens
 * of polls); readRegister/writeRegister log a failed transfer; and every caller logs the
 * mapped IOReturn when the shared layer fails. */
static int
quietRegRead(void *ctx, uint16_t offset, uint32_t *value)
{
    return (int)static_cast<LAN7500Driver *>(ctx)->readRegister(offset, value);
}

static int
quietRegWrite(void *ctx, uint16_t offset, uint32_t value)
{
    return (int)static_cast<LAN7500Driver *>(ctx)->writeRegister(offset, value);
}

/* The sleep the shared init layer polls with: nothing in common/ knows a platform timer. */
static void
dextSleepMs(uint32_t ms)
{
    IOSleep(ms);
}

kern_return_t
LAN7500Driver::miiRead(uint8_t phy, uint8_t reg, uint16_t *value)
{
    lan7500_io io = { this, quietRegRead, quietRegWrite, dextSleepMs };
    return sharedResultToIOReturn(lan7500_phy_read(&io, phy, reg, value));
}

/* ---------------------------------------------------------------------------------------
 * Chip initialisation and EEPROM access.
 *
 * The sequences themselves live in common/lan7500_init.c, shared verbatim with the
 * userspace probe so the two cannot drift. What lives here is the adapter: thunks that
 * turn the shared layer's (ctx, offset, value) callbacks into this class's
 * readRegister/writeRegister, plus per-access logging for the init sequence so a failed
 * init is diagnosable from a single attach rather than needing a USB capture.
 * ------------------------------------------------------------------------------------- */

/* Carried through the shared layer as its opaque `ctx`. The counters are only for the
 * log: they turn "a write failed" into "the eleventh write, AFC_CFG, failed". */
struct LAN7500InitIO {
    LAN7500Driver *driver;
    uint32_t        reads;
    uint32_t        writes;
};

static int
initRegRead(void *ctx, uint16_t offset, uint32_t *value)
{
    LAN7500InitIO *io = static_cast<LAN7500InitIO *>(ctx);
    io->reads++;

    kern_return_t ret = io->driver->readRegister(offset, value);
    if (ret != kIOReturnSuccess) {
        /* readRegister already logs the transport failure; this line adds where in the
         * sequence it happened. */
        Log("init: read #%u %{public}s (0x%03x) FAILED: 0x%x", io->reads,
            lan7500_reg_name(offset), offset, ret);
    } else {
        Log("init: read #%u %{public}s (0x%03x) -> 0x%08x", io->reads,
            lan7500_reg_name(offset), offset, *value);
    }
    /* An IOReturn is 0 on success and non-zero otherwise -- exactly the lan7500_io
     * contract -- so it is returned unchanged and propagates back out to Start(). */
    return (int)ret;
}

static int
initRegWrite(void *ctx, uint16_t offset, uint32_t value)
{
    LAN7500InitIO *io = static_cast<LAN7500InitIO *>(ctx);
    io->writes++;

    kern_return_t ret = io->driver->writeRegister(offset, value);
    /* EVERY write with its value, unconditionally: this is what makes an init that
     * fails on real hardware readable straight out of `log stream`. */
    Log("init: write #%u %{public}s (0x%03x) = 0x%08x -> 0x%x", io->writes,
        lan7500_reg_name(offset), offset, value, ret);
    return (int)ret;
}

kern_return_t
LAN7500Driver::eepromRead(uint16_t offset, uint8_t *buf, size_t len)
{
    /* The poll loop lives in common/lan7500_init.c, shared with the probe; this is
     * only the adapter. */
    lan7500_io io = { this, quietRegRead, quietRegWrite, dextSleepMs };
    return sharedResultToIOReturn(lan7500_eeprom_read(&io, offset, buf, len));
}

/* Publish one registry property to ioreg. A null value is silently ignored and a
 * SetProperties failure only logged: a missing ioreg property must never fail an
 * attach. The caller keeps ownership of `value`. */
static void
publishProperty(LAN7500Driver *driver, const char *key, OSObject *value)
{
    if (value == nullptr) {
        return;
    }
    OSDictionary *props = OSDictionary::withCapacity(1);
    if (props == nullptr) {
        return;
    }
    props->setObject(key, value);
    if (driver->SetProperties(props) != kIOReturnSuccess) {
        Log("SetProperties(%{public}s) failed; the registry property will be absent", key);
    }
    OSSafeReleaseNULL(props);
}

/* ---------------------------------------------------------------------------------------
 * Link state. BMSR is polled once a second on the Default queue (LinkPollExpired) while the
 * interface is enabled; a change is reported with the media the PHY negotiated.
 * shortcut: polling costs ~10 control transfers a second; the interrupt endpoint 0x83
 * would make this event-driven if that ever matters.
 * ------------------------------------------------------------------------------------- */
static MediaWord
mediaWordFor(const lan7500_link_mode &m)
{
    MediaWord w;
    switch (m.speed_mbps) {
    case 1000: w = kIOUserNetworkMediaEthernet1000BaseT; break;
    case 100:  w = kIOUserNetworkMediaEthernet100BaseTX; break;
    case 10:   w = kIOUserNetworkMediaEthernet10BaseT;   break;
    default:   return kIOUserNetworkMediaEthernetAuto;
    }
    return w | (m.full_duplex ? kIOUserNetworkMediaOptionFullDuplex
                              : kIOUserNetworkMediaOptionHalfDuplex);
}

/* A Mac sleep can power the USB port down or reset the chip without the device
 * re-enumerating: afterwards the MAC is unconfigured and the PHY reads BMSR 0x0000, and
 * nothing works until the adapter is replugged. These two detect that and run the full
 * bring-up again. */
static bool
chipLostConfiguration(LAN7500Driver *driver, uint16_t *bmsrOut)
{
    lan7500_io io = { driver, quietRegRead, quietRegWrite, dextSleepMs };
    uint32_t   macRx = 0, addrl = 0, wantLo = 0, wantHi = 0;
    uint16_t   bmsr = 0;

    if (driver->readRegister(LAN7500_REG_MAC_RX, &macRx) != kIOReturnSuccess ||
        driver->readRegister(LAN7500_REG_RX_ADDRL, &addrl) != kIOReturnSuccess ||
        lan7500_phy_read(&io, LAN7500_PHY_ADDR, LAN7500_MII_BMSR, &bmsr) != 0) {
        return true;   /* not answering sensibly: re-init is the only way back */
    }
    lan7500_mac_to_regs(driver->ivars->macAddress, &wantLo, &wantHi);
    *bmsrOut = bmsr;
    return !(macRx & LAN7500_MAC_RX_RXEN) || addrl != wantLo ||
           bmsr == 0x0000 || bmsr == 0xFFFF;
}

static kern_return_t
reinitChip(LAN7500Driver *driver, const char *why)
{
    lan7500_io io = { driver, quietRegRead, quietRegWrite, dextSleepMs };
    uint32_t   pmt = 0;

    Log("chip lost its configuration (%{public}s) -- running the bring-up again", why);
    /* PHY_PWRUP first, as Linux does on resume, in case the PHY was powered down. */
    if (driver->readRegister(LAN7500_REG_PMT_CTL, &pmt) == kIOReturnSuccess) {
        driver->writeRegister(LAN7500_REG_PMT_CTL, pmt | LAN7500_PMT_CTL_PHY_PWRUP);
    }
    kern_return_t ret = sharedResultToIOReturn(
        lan7500_init_seq(&io, driver->ivars->macAddress, false));
    Log("re-init %{public}s: 0x%x", ret == kIOReturnSuccess ? "done" : "FAILED", ret);
    /* The link restarts autoneg: let the next poll report it fresh. */
    driver->ivars->linkReported = true;
    driver->ivars->linkMedia    = 0;
    return ret;
}

void
LAN7500Driver::pollLink(void)
{
    if (ivars->stopping) {
        return;
    }
    lan7500_io io = { this, quietRegRead, quietRegWrite, dextSleepMs };
    uint16_t   bmsr = 0;

    /* Two reads: BMSR's link bit latches low, the first read clears a stale drop. */
    if (lan7500_phy_read(&io, LAN7500_PHY_ADDR, LAN7500_MII_BMSR, &bmsr) != 0 ||
        lan7500_phy_read(&io, LAN7500_PHY_ADDR, LAN7500_MII_BMSR, &bmsr) != 0) {
        return;   /* readRegister logged it; try again next tick */
    }
    if (bmsr == 0x0000 || bmsr == 0xFFFF) {
        /* A real PHY never reads all zeros or all ones: the chip was reset under us. */
        reinitChip(this, "PHY reads BMSR 0x0000/0xFFFF while polling");
        return;
    }
    bool up = lan7500_bmsr_link_up(bmsr) && (bmsr & LAN7500_BMSR_ANEG_DONE);
    MediaWord media = kIOUserNetworkMediaEthernetAuto;

    if (up) {
        uint16_t adv = 0, lpa = 0, c1k = 0, s1k = 0;
        if (lan7500_phy_read(&io, LAN7500_PHY_ADDR, LAN7500_MII_ADVERTISE, &adv) != 0 ||
            lan7500_phy_read(&io, LAN7500_PHY_ADDR, LAN7500_MII_LPA, &lpa) != 0 ||
            lan7500_phy_read(&io, LAN7500_PHY_ADDR, LAN7500_MII_CTRL1000, &c1k) != 0 ||
            lan7500_phy_read(&io, LAN7500_PHY_ADDR, LAN7500_MII_STAT1000, &s1k) != 0) {
            return;
        }
        lan7500_link_mode m = lan7500_resolve_link(adv, lpa, c1k, s1k);
        media = mediaWordFor(m);
        if (up != ivars->linkReported || media != ivars->linkMedia) {
            Log("link UP: %u Mb/s %{public}s duplex (BMSR 0x%04x ADV 0x%04x LPA 0x%04x "
                "STAT1000 0x%04x)", m.speed_mbps, m.full_duplex ? "full" : "half", bmsr, adv,
                lpa, s1k);
        }
    } else if (ivars->linkReported) {
        Log("link DOWN (BMSR 0x%04x)", bmsr);
    }

    if (up != ivars->linkReported || media != ivars->linkMedia) {
        IOReturn r = reportLinkStatus(up ? kIOUserNetworkLinkStatusActive
                                         : kIOUserNetworkLinkStatusInactive, media);
        if (r == kIOReturnSuccess) {
            ivars->linkReported = up;
            ivars->linkMedia    = media;
        } else {
            Log("reportLinkStatus(%{public}s) failed: 0x%x", up ? "up" : "down", r);
        }
    }
}

static void
armLinkTimer(LAN7500Driver_IVars *ivars)
{
    if (ivars->linkTimer == nullptr || !ivars->linkPolling || ivars->stopping) {
        return;
    }
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    ivars->linkTimer->WakeAtTime(kIOTimerClockUptimeRaw, now + 1000000000ull, 100000000ull);
}

void
IMPL(LAN7500Driver, LinkPollExpired)
{
    (void)action;
    (void)time;
    if (!ivars->linkPolling) {
        return;   /* a deadline armed before the interface went down */
    }
    pollLink();
    armLinkTimer(ivars);
}

/* Release every resource the driver holds. Must be safe to call after any subset of ivars
 * has been populated, and is idempotent (OSSafeReleaseNULL nulls as it releases).
 *
 * MUST NOT be called while anything can still be running on the driver's dispatch queue:
 * the datapath callbacks dereference the packet queues, the pool and the RX buffer, so
 * releasing these under a live handler is exactly the use-after-free this ordering exists
 * to prevent. Callers guarantee that by having quiesced and cancelled first -- see Stop().
 *
 * The order is fixed: the datapath first, then the four queues before the pool they hold
 * references to, then the interface, then the dispatch queue last. */
static void
ReleaseResources(LAN7500Driver *driver, IOService *provider __unused)
{
    /* The datapath goes FIRST: its buffers are what an in-flight transfer would have
     * referenced, and its pipes must be released before the queues that outlive them. */
    driver->releaseDatapath();

    /* Release queues before the pool (they hold references to it). */
    OSSafeReleaseNULL(driver->ivars->txSubmit);
    OSSafeReleaseNULL(driver->ivars->rxSubmit);
    OSSafeReleaseNULL(driver->ivars->txComplete);
    OSSafeReleaseNULL(driver->ivars->rxComplete);

    /* Release the pool after the queues. */
    OSSafeReleaseNULL(driver->ivars->pool);

    if (driver->ivars->interface != nullptr) {
        if (driver->ivars->interfaceOpened) {
            driver->ivars->interface->Close(driver, 0);
            driver->ivars->interfaceOpened = false;
        }
        /* The interface is the matched provider, retained by IOKit for as long as we
         * are attached: close it (above, only if we opened it), never release it, and
         * null it so a second ReleaseResources cannot issue a second Close. */
        driver->ivars->interface = nullptr;
    }
    driver->ivars->ctrlBytes = nullptr;
    OSSafeReleaseNULL(driver->ivars->ctrlBuffer);
    IOLockFreeZero(driver->ivars->ctrlLock);

    /* Release the dispatch queue last. This drops the +1 CopyDispatchQueue handed us, not
     * the service's own reference: the Default queue was created by DriverKit in
     * IOService::init() and outlives this, which is why callbacks can still be delivered
     * on it while Stop unwinds. */
    OSSafeReleaseNULL(driver->ivars->dispatchQueue);
}

kern_return_t
IMPL(LAN7500Driver, Start)
{
    /* Trace anchors: everything the family asks of us during registration happens
     * between these two lines. */
    Diag("Start(provider=0x%llx) entered -- before Start(SUPERDISPATCH)", DiagPtr(provider));
    kern_return_t ret = Start(provider, SUPERDISPATCH);
    Diag("Start: Start(SUPERDISPATCH) returned 0x%x", ret);
    if (ret != kIOReturnSuccess) {
        Log("Start(super) failed: 0x%x", ret);
        return ret;
    }

    Log("Start: matched provider");

    /* Function-scoped because the provenance checks below jump out of their block:
     * macRejectReason names which gate failed, and eeprom_loaded is read at mac_publish. */
    const char *macRejectReason = nullptr;
    bool eeprom_loaded = false;
    /* Function-scoped too: the PHYID block sets it, and it is read before and after the
     * init sequence. */
    uint32_t phyId = 0;

    ivars->interface = OSDynamicCast(IOUSBHostInterface, provider);
    if (ivars->interface == nullptr) {
        Log("provider is not an IOUSBHostInterface");
        Stop(provider, SUPERDISPATCH);
        return kIOReturnNoDevice;
    }

    /* The interface is the only USB object this class needs: DeviceRequest with
     * kIOUSBDeviceRequestRecipientDevice carries register, MII and EEPROM access to the
     * device, and configuration selection belongs to LAN7500USBDevice. So no
     * CopyDevice and no SetConfiguration here.
     *
     * IOUSBHostInterface::Open takes uint8_t * for arg, not uintptr_t. */
    ret = ivars->interface->Open(this, 0, nullptr);
    if (ret != kIOReturnSuccess) {
        Log("interface Open failed: 0x%x", ret);
        goto fail;
    }
    ivars->interfaceOpened = true;

    ret = IOBufferMemoryDescriptor::Create(kIOMemoryDirectionInOut, sizeof(uint32_t), 0,
                                           &ivars->ctrlBuffer);
    if (ret != kIOReturnSuccess) {
        Log("control buffer allocation failed: 0x%x", ret);
        goto fail;
    }
    ivars->ctrlLock = IOLockAlloc();
    if (ivars->ctrlLock == nullptr) {
        Log("control buffer lock allocation failed");
        ret = kIOReturnNoMemory;
        goto fail;
    }
    {
        /* GetAddressRange, not Map: Map creates an IOMemoryMap and returns only the
         * address, leaving no handle to release at teardown. GetAddressRange yields
         * the buffer address with no mapping object to own. */
        IOAddressSegment range = {};
        ret = ivars->ctrlBuffer->GetAddressRange(&range);
        if (ret != kIOReturnSuccess) {
            Log("control buffer address lookup failed: 0x%x", ret);
            goto fail;
        }
        if (range.length < sizeof(uint32_t)) {
            Log("control buffer too small: %llu bytes", range.length);
            ret = kIOReturnNoMemory;
            goto fail;
        }
        ivars->ctrlBytes = reinterpret_cast<uint8_t *>(range.address);
    }

    {
        uint32_t idRev = 0;
        uint16_t chip = 0, rev = 0;

        ret = readRegister(LAN7500_REG_ID_REV, &idRev);
        if (ret != kIOReturnSuccess) {
            goto fail;
        }
        lan7500_id_rev_split(idRev, &chip, &rev);
        Log("ID_REV 0x%08x chip 0x%04x rev 0x%04x", idRev, chip, rev);

        OSNumber *number = OSNumber::withNumber(idRev, 32);
        publishProperty(this, "LAN7500IDRev", number);
        OSSafeReleaseNULL(number);
    }

    /* Read PHY ID (PHYID1 and PHYID2) */
    {
        uint16_t phyid1 = 0, phyid2 = 0;

        ret = miiRead(LAN7500_PHY_ADDR, LAN7500_MII_PHYID1, &phyid1);
        if (ret != kIOReturnSuccess) {
            Log("PHYID1 read failed: 0x%x", ret);
            goto fail;
        }

        ret = miiRead(LAN7500_PHY_ADDR, LAN7500_MII_PHYID2, &phyid2);
        if (ret != kIOReturnSuccess) {
            Log("PHYID2 read failed: 0x%x", ret);
            goto fail;
        }

        phyId = ((uint32_t)phyid1 << 16) | phyid2;
        Log("PHY ID 0x%04x:0x%04x", phyid1, phyid2);

        OSNumber *number = OSNumber::withNumber(phyId, 32);
        publishProperty(this, "LAN7500PHYID", number);
        OSSafeReleaseNULL(number);
    }

    /* Read MAC address from EEPROM with provenance checks */
    {
        uint8_t eeprom_sig = 0;
        uint8_t mac[LAN7500_MAC_LEN] = {0};
        uint32_t e2p_cmd = 0;

        /* Check if EEPROM auto-load succeeded */
        ret = readRegister(LAN7500_REG_E2P_CMD, &e2p_cmd);
        if (ret != kIOReturnSuccess) {
            Log("E2P_CMD read failed: 0x%x", ret);
            goto fail;
        }
        eeprom_loaded = (e2p_cmd & LAN7500_E2P_LOADED) != 0;
        Log("E2P_CMD auto-load %{public}s", eeprom_loaded ? "LOADED" : "NOT loaded");
        if (!eeprom_loaded) {
            /* A provenance signal independent of the signature: if the chip did not
             * finish loading its EEPROM, nothing read out of it can be trusted,
             * however plausible it looks. */
            Log("EEPROM auto-load did not complete; refusing to trust its contents");
            ret = kIOReturnNotFound;
            macRejectReason = "EEPROM auto-load did not complete";
            goto mac_rejected;
        }

        /* Read and verify EEPROM signature at offset 0 */
        ret = eepromRead(LAN7500_EEPROM_SIG_OFFSET, &eeprom_sig, 1);
        if (ret != kIOReturnSuccess) {
            Log("EEPROM signature read failed: 0x%x", ret);
            goto fail;
        }

        if (!lan7500_eeprom_sig_valid(eeprom_sig)) {
            Log("EEPROM signature mismatch: offset 0 read 0x%02x, expected 0x%02x",
                eeprom_sig, LAN7500_EEPROM_SIGNATURE);
            ret = kIOReturnNotFound;
            macRejectReason = "EEPROM signature mismatch";
            goto mac_rejected;
        }

        /* Signature matched, read the MAC address */
        ret = eepromRead(LAN7500_EEPROM_MAC_OFFSET, mac, LAN7500_MAC_LEN);
        if (ret != kIOReturnSuccess) {
            Log("EEPROM MAC read failed: 0x%x", ret);
            goto fail;
        }

        /* Pattern checks: reject all-zeros, all-ones, and multicast. */
        const char *implausible = nullptr;
        switch (lan7500_mac_plausible(mac)) {
        case LAN7500_MAC_PLAUSIBLE:                              break;
        case LAN7500_MAC_ALL_ZEROS: implausible = "all zeros";   break;
        case LAN7500_MAC_ALL_ONES:  implausible = "all ones";    break;
        case LAN7500_MAC_MULTICAST: implausible = "multicast";   break;
        }
        if (implausible != nullptr) {
            Log("EEPROM signature matched but MAC is %{public}s: "
                "%02x:%02x:%02x:%02x:%02x:%02x", implausible,
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            ret = kIOReturnNotFound;
            macRejectReason = "MAC implausible";
            goto mac_rejected;
        }

        Log("MAC %02x:%02x:%02x:%02x:%02x:%02x",
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

        /* All provenance checks have passed: copy the validated MAC to ivars so
         * getHardwareAddress() can serve it to the network stack. */
        for (int i = 0; i < LAN7500_MAC_LEN; i++) {
            ivars->macAddress[i] = mac[i];
        }
        ivars->macValid = true;

        goto mac_publish;
    }

mac_rejected:
    /* A provenance check failed, and this is the ONE place the driver decides not to
     * bring the interface up. Each check logs its own detail; this line states the
     * decision, without which the log explains what was wrong with the EEPROM but never
     * says the interface is therefore not appearing. (%{public}s, not %s: os_log
     * redacts a plain %s to <private>.)
     *
     * There is deliberately no fallback. Inventing a MAC defeats the provenance gate --
     * a stable, plausible-looking wrong value is precisely what re-read-and-compare
     * cannot catch. */
    Log("refusing to bring up the interface: %{public}s",
        macRejectReason ? macRejectReason : "MAC provenance check failed");
    ret = kIOReturnNotFound;
    goto fail;

mac_publish:
    /* ivars->macAddress can only hold a MAC that passed every provenance check by this
     * point; eeprom_loaded reflects the real auto-load status the hardware reported. */
    {
        OSData *macData = OSData::withBytes(ivars->macAddress, LAN7500_MAC_LEN);
        publishProperty(this, "LAN7500MACAddress", macData);
        OSSafeReleaseNULL(macData);
        /* OSBoolean singletons are never released, so no OSSafeReleaseNULL here. */
        publishProperty(this, "LAN7500EEPROMLoaded",
                        eeprom_loaded ? kOSBooleanTrue : kOSBooleanFalse);
    }

    /* Initialise the chip. The placement is load-bearing:
     *  - AFTER the MAC provenance gate above, because the sequence programs the station
     *    address into ADDRL/ADDRH and so needs a MAC it is allowed to use; a rejection
     *    has already jumped to fail before this point.
     *  - BEFORE the pool, the queues and the datapath: a chip that did not initialise
     *    has no business having any of them built, and the lite reset at the head of
     *    the sequence would reset the hardware under an in-flight transfer if the pipes
     *    were already armed.
     * A failure fails Start(): an interface that looks healthy over a chip that is not
     * receiving is worse than no interface at all. */
    {
        LAN7500InitIO ioCtx = { this, 0, 0 };
        lan7500_io    io    = { &ioCtx, initRegRead, initRegWrite, dextSleepMs };

        Log("init: starting chip initialisation for MAC %02x:%02x:%02x:%02x:%02x:%02x "
            "(promiscuous=false)",
            ivars->macAddress[0], ivars->macAddress[1], ivars->macAddress[2],
            ivars->macAddress[3], ivars->macAddress[4], ivars->macAddress[5]);

        /* promiscuous=false: the interface comes up filtering to the station address and
         * broadcast; setPromiscuousModeEnable toggles MAC_CR.PRMS at runtime when the
         * stack asks (tcpdump, a bridge). */
        int irc = lan7500_init_seq(&io, ivars->macAddress, false);
        ret = sharedResultToIOReturn(irc);
        if (ret != kIOReturnSuccess) {
            Log("init: FAILED after %u writes and %u reads: rc %d -> 0x%x -- refusing to "
                "start rather than present an interface over an uninitialised chip",
                ioCtx.writes, ioCtx.reads, irc, ret);
            goto fail;
        }
        Log("init: complete -- %u writes, %u reads; MAC TX/RX enabled, autoneg restarted",
            ioCtx.writes, ioCtx.reads);
    }

    /* The driver's OWN Default queue, not a dedicated one. TxDataAvailable, RxComplete
     * and TxComplete carry no QUEUENAME, so DriverKit delivers them on the queue it
     * created for this IOService in init() (kIOServiceDefaultQueueName). Handing that
     * same queue to the four packet queues below is what makes "everything serialises,
     * so no locking" true by construction -- a dedicated queue would split the datapath
     * across two queues sharing one packet pool, which is a race, not a design.
     * CopyDispatchQueue returns a retained queue, so ReleaseResources' release is correct. */
    ret = CopyDispatchQueue(kIOServiceDefaultQueueName, &ivars->dispatchQueue);
    if (ret != kIOReturnSuccess || ivars->dispatchQueue == nullptr) {
        Log("CopyDispatchQueue(Default) failed: 0x%x", ret);
        ret = (ret == kIOReturnSuccess) ? kIOReturnNoResources : ret;
        goto fail;
    }

    {
        /* 64 packets of 2048 bytes: comfortably above the 1514-byte maximum frame
         * plus the 8-byte TX command header and the 4-byte RX status word, on a
         * 10 Mb/s half-duplex segment where depth buys nothing. */
        IOUserNetworkPacketBufferPoolOptions options = {};
        options.packetCount         = LAN7500_POOL_PACKET_COUNT;
        options.bufferCount         = LAN7500_POOL_PACKET_COUNT;
        options.bufferSize          = LAN7500_POOL_BUFFER_SIZE;
        options.maxBuffersPerPacket = 1;

        /* PoolFlagMapToDext maps the pool into this process's address space; without it
         * getDataVirtualAddress() returns pool-relative offsets, not usable addresses,
         * and the datapath memcpy faults on every frame. Direction flags are relative to
         * the DEVICE, so a pool serving both directions needs both: the device reads
         * frames we transmit and writes frames we receive. */
        options.poolFlags = PoolFlagMapToDext
                          | PoolFlagIODirectionIn
                          | PoolFlagIODirectionOut;

        ret = IOUserNetworkPacketBufferPool::CreateWithOptions(this, "LAN7500Pool",
                                                              &options, &ivars->pool);
        if (ret != kIOReturnSuccess) {
            Log("packet buffer pool creation failed: 0x%x", ret);
            goto fail;
        }
    }

    /* All four queues built the same way, with our own dispatch queue: Create gives each
     * queue its shared-memory data queue, and the TX submission queue's data queue is the
     * doorbell setupDatapath() attaches a handler to. The withPool overload takes no
     * IODispatchQueue, and no shipping Apple network dext uses it.
     *
     * The queue IDs are distinct per role, matching the IOReport legend a working Apple
     * driver publishes: submission queues share id 0 across the two directions while the
     * completion queues take 4 and 5. */
    ret = IOUserNetworkTxSubmissionQueue::Create(ivars->pool, this,
                                                LAN7500_QUEUE_CAPACITY,
                                                LAN7500_QID_TX_SUBMIT,
                                                ivars->dispatchQueue, &ivars->txSubmit);
    if (ret != kIOReturnSuccess) { Log("TX submission queue failed: 0x%x", ret); goto fail; }

    ret = IOUserNetworkTxCompletionQueue::Create(ivars->pool, this,
                                                LAN7500_QUEUE_CAPACITY,
                                                LAN7500_QID_TX_COMPLETE,
                                                ivars->dispatchQueue, &ivars->txComplete);
    if (ret != kIOReturnSuccess) { Log("TX completion queue failed: 0x%x", ret); goto fail; }

    ret = IOUserNetworkRxSubmissionQueue::Create(ivars->pool, this,
                                                LAN7500_QUEUE_CAPACITY,
                                                LAN7500_QID_RX_SUBMIT,
                                                ivars->dispatchQueue, &ivars->rxSubmit);
    if (ret != kIOReturnSuccess) { Log("RX submission queue failed: 0x%x", ret); goto fail; }

    ret = IOUserNetworkRxCompletionQueue::Create(ivars->pool, this,
                                                LAN7500_QUEUE_CAPACITY,
                                                LAN7500_QID_RX_COMPLETE,
                                                ivars->dispatchQueue, &ivars->rxComplete);
    if (ret != kIOReturnSuccess) { Log("RX completion queue failed: 0x%x", ret); goto fail; }

    Log("pool and four queues created (queue ids tx-sub %u, tx-cmp %u, rx-sub %u, rx-cmp %u)",
        LAN7500_QID_TX_SUBMIT, LAN7500_QID_TX_COMPLETE,
        LAN7500_QID_RX_SUBMIT, LAN7500_QID_RX_COMPLETE);

    /* Bulk pipes, transfer buffers and the two completion actions. Acquired after the
     * pool and the queues so that ReleaseResources' order -- datapath, queues, pool -- is the
     * exact reverse of setup. No RX read is armed here; that happens in
     * setInterfaceEnable, once the stack is ready to receive. */
    ret = setupDatapath();
    if (ret != kIOReturnSuccess) {
        Log("datapath setup failed: 0x%x", ret);
        goto fail;
    }

    {
        /* The NDK_24 overload, which takes the MAC, NOT the NDK_22 one that does not:
         * the no-MAC overload leaves the family's interface descriptor with an all-zero
         * hardware address, and Skywalk reads the descriptor as well as the getter.
         * One pool serves both directions, which the header permits; submission queues
         * first, then completion. */
        IOUserNetworkPacketQueue *queues[4] = {
            ivars->txSubmit, ivars->rxSubmit, ivars->txComplete, ivars->rxComplete
        };

        ether_addr_t hwAddr = {};
        memcpy(hwAddr.octet, ivars->macAddress, LAN7500_MAC_LEN);
        Diag("registerEthernetInterface: passing MAC %02x:%02x:%02x:%02x:%02x:%02x "
             "via the NDK_24 overload so the family descriptor is populated",
             hwAddr.octet[0], hwAddr.octet[1], hwAddr.octet[2],
             hwAddr.octet[3], hwAddr.octet[4], hwAddr.octet[5]);

        ret = registerEthernetInterface(hwAddr, queues, 4, ivars->pool, ivars->pool);
        if (ret != kIOReturnSuccess) {
            /* NOT the synchronous fail path below: registration was attempted, so the
             * family may have touched the queues even though it reported failure. Tear
             * down through the same joined path as Stop(); super::Stop runs from the
             * last cancellation handler. */
            Log("registerEthernetInterface failed: 0x%x", ret);
            quiesceDatapath();
            finishStop(provider);
            return ret;
        }
        Log("ethernet interface registered");
        Diag("registerEthernetInterface returned 0x%x -- everything after this point is "
             "the family driving us", ret);

        /* The queues are NOT enabled here; they are enabled from setInterfaceEnable(true)
         * once the interface itself is enabled. Enabling them at registration time has
         * txSubmit and rxComplete refuse with kIOReturnNotReady, so two of four queues
         * stay disabled and the stack never enqueues a transmit packet. */
    }

    ret = RegisterService();
    if (ret != kIOReturnSuccess) {
        Log("RegisterService failed: 0x%x -- continuing, the interface is already registered",
            ret);
    }
    return kIOReturnSuccess;

fail:
    /* Synchronous teardown, unlike Stop(), and it is safe here because no handler can be in
     * flight on this path. Every goto fail site is before registerEthernetInterface -- a
     * failure of registration itself takes the joined finishStop path above -- so the
     * family has never been able to call setInterfaceEnable(true): no bulk IN read is posted
     * and no packet queue is enabled. The backoff timer, although enabled, has never been
     * given a WakeAtTime deadline, so it cannot fire either. There is nothing to cancel and
     * wait for. Do not add a goto fail at or after registration without revisiting this. */
    quiesceDatapath();
    ::ReleaseResources(this, provider);
    Stop(provider, SUPERDISPATCH);
    return ret;
}

/* Teardown is ASYNCHRONOUS: Stop() returns without calling super, and super::Stop runs
 * later from the last dispatch-source cancellation handler. finishStop is the shared
 * machinery; Start()'s registration-failure path uses it too, so a partially registered
 * interface is torn down with the same joins as a normal Stop.
 *
 * IOService::Stop requires this: "stop all activity and put your driver in a quiescent
 * state. If your driver has any in-progress asynchronous tasks, cancel those tasks and
 * wait for DriverKit to call the associated cancellation handler before calling the super
 * version of this method."
 *
 * Stop cannot block and wait instead. Stop is delivered on the driver's Default queue,
 * that queue is serial, and every handler below is delivered on it too -- so a
 * cancellation handler cannot run until Stop returns, and waiting for one inside Stop
 * would deadlock. Deferring super::Stop into the handler is the join.
 *
 * What the Cancels do and do not achieve:
 *  - The backoff timer and the TX doorbell ARE genuinely joined. IODispatchSource::Cancel's
 *    handler fires after that source's in-flight callbacks complete, which is what makes it
 *    safe to release the sources and everything the datapath callbacks dereference.
 *  - The two pipe completions are NOT joined, by anything available here. Neither the
 *    synchronous Abort nor OSAction::Cancel prevents an aborted RxComplete from arriving
 *    after the buffers have been released. The completion handlers' own null guards are
 *    what make that safe; see the long comment in quiesceDatapath. rxAction and txAction
 *    are still counted and cancelled below, because that is the documented way to stop a
 *    FUTURE invocation.
 *
 * SetEnable(false) only stops future deliveries and says nothing about a handler already
 * executing, so it cannot replace any of these Cancels; see
 * reference/teardown-quiescence.txt for each primitive's documented guarantee.
 *
 * The driver and provider are retained across the asynchronous gap and released once
 * super::Stop has returned. The atomic counter is what makes super::Stop run exactly once,
 * on whichever cancellation completes last. */
kern_return_t
LAN7500Driver::finishStop(IOService *provider)
{
    uint32_t cancelCount = 0;
    if (ivars->rxBackoffTimer != nullptr) { ++cancelCount; }   /* idle-RX backoff timer   */
    if (ivars->linkTimer      != nullptr) { ++cancelCount; }   /* link poll timer         */
    if (ivars->txDataQueue    != nullptr) { ++cancelCount; }   /* TX doorbell source      */
    if (ivars->rxAction       != nullptr) { ++cancelCount; }   /* bulk IN  completion     */
    if (ivars->txAction       != nullptr) { ++cancelCount; }   /* bulk OUT completion     */
    /* The countdown lives in ivars, not on this stack frame: the handlers run after Stop
     * has returned, and the retain on `this` below keeps ivars alive until the last one. */
    ivars->stopCancelsPending = cancelCount;

    if (cancelCount == 0) {
        /* Nothing asynchronous to cancel, so the whole teardown can finish in this frame. */
        Diag("Stop: nothing to cancel -- releasing and calling super inline");
        ::ReleaseResources(this, provider);
        return Stop(provider, SUPERDISPATCH);
    }

    this->retain();
    provider->retain();

    /* One block, handed to every Cancel. Cancel copies it to the heap, which is what makes
     * passing the same local block to all four calls correct. */
    void (^finalize)(void) = ^{
        /* Release-acquire so the countdown joins the handlers' effects even if the
         * cancellation handlers are ever delivered on different queues. */
        uint32_t prior = __c11_atomic_fetch_sub(&ivars->stopCancelsPending, 1U,
                                                __ATOMIC_ACQ_REL);
        if (prior == 0) {
            Log("Stop: a cancellation handler ran with none outstanding -- the cancel "
                "count is wrong if this line ever appears");
        }
        if (prior != 1) {
            return;
        }
        /* Last cancellation: every handler has finished, so the objects the datapath
         * callbacks dereference can finally be released, and super can run.
         *
         * Copied to stack locals first: ReleaseResources drops the two dispatch sources,
         * and this block is running out of storage owned by one of them, so nothing after
         * that point may reach through `this` or read a captured variable again. */
        LAN7500Driver *self = this;
        IOService      *prov = provider;
        Diag("Stop: final cancellation handler -- releasing resources and calling super");
        ::ReleaseResources(self, prov);
        /* Whether a late pipe completion could outlive the release below rests on
         * whatever the runtime still retains at this point; this is the measurement.
         * A count of 1 here means our release is the last one. */
        Diag("Stop: retain count before super::Stop and the final release: %d",
             self->getRetainCount());
        /* Logged BEFORE super, not after: super::Stop can tear this service down and the
         * process with it, so a line placed after it may never be emitted. */
        Log("Stop: joined all cancellations, calling super::Stop now");
        self->Stop(prov, SUPERDISPATCH);
        prov->release();
        self->release();
    };

    /* A failed Cancel means its handler will NEVER run, so the countdown would never reach
     * zero, super::Stop would never be called, and both retains would leak -- silently.
     * Invoking finalize() directly for a failed Cancel keeps the countdown honest, so
     * super::Stop still runs exactly once whatever happens here. */
    if (ivars->rxBackoffTimer != nullptr) {
        kern_return_t cr = ivars->rxBackoffTimer->Cancel(finalize);
        if (cr != kIOReturnSuccess) {
            Log("Stop: Cancel(RX backoff timer) FAILED: 0x%x -- its handler will not run, "
                "so that cancellation is completed here instead", cr);
            finalize();
        }
    }
    if (ivars->linkTimer != nullptr) {
        kern_return_t cr = ivars->linkTimer->Cancel(finalize);
        if (cr != kIOReturnSuccess) {
            Log("Stop: Cancel(link poll timer) FAILED: 0x%x -- its handler will not run, "
                "so that cancellation is completed here instead", cr);
            finalize();
        }
    }
    if (ivars->txDataQueue != nullptr) {
        kern_return_t cr = ivars->txDataQueue->Cancel(finalize);
        if (cr != kIOReturnSuccess) {
            Log("Stop: Cancel(TX doorbell) FAILED: 0x%x -- its handler will not run, so "
                "that cancellation is completed here instead", cr);
            finalize();
        }
    }
    /* The two pipe completions. Cancelling stops any FUTURE invocation; it does not join a
     * completion already queued for delivery behind this Stop -- the completion handlers'
     * null guards cover that late delivery (see the comment above this function). */
    if (ivars->rxAction != nullptr) {
        kern_return_t cr = ivars->rxAction->Cancel(finalize);
        if (cr != kIOReturnSuccess) {
            Log("Stop: Cancel(bulk IN completion) FAILED: 0x%x -- its handler will not run, "
                "so that cancellation is completed here instead", cr);
            finalize();
        }
    }
    if (ivars->txAction != nullptr) {
        kern_return_t cr = ivars->txAction->Cancel(finalize);
        if (cr != kIOReturnSuccess) {
            Log("Stop: Cancel(bulk OUT completion) FAILED: 0x%x -- its handler will not run, "
                "so that cancellation is completed here instead", cr);
            finalize();
        }
    }

    Diag("Stop: returning without super; %u cancellation(s) issued", cancelCount);
    return kIOReturnSuccess;
}

kern_return_t
IMPL(LAN7500Driver, Stop)
{
    Log("Stop");
    Diag("Stop(provider=0x%llx) entered", DiagPtr(provider));

    /* Stop new work and stop the hardware issuing more I/O. This does NOT join anything on
     * the dispatch queue -- finishStop's Cancels are what do that. */
    quiesceDatapath();
    return finishStop(provider);
}

/* The capital-S deprecated form. The live one the stack calls on
 * `ifconfig up`/`down` is the lowercase setInterfaceEnable below; this exists only to
 * satisfy the SDK's declaration. */
kern_return_t
LAN7500Driver::SetInterfaceEnable_Impl(bool isEnable __unused)
{
    return kIOReturnSuccess;
}

/* Deprecated form: exists so the class matches the SDK's declaration. The stack calls
 * the lowercase one below. */
kern_return_t
LAN7500Driver::SetPromiscuousModeEnable_Impl(bool enable __unused)
{
    return kIOReturnSuccess;
}

IOReturn
LAN7500Driver::setPromiscuousModeEnable(bool enable)
{
    /* Read-modify-write of MAC_CR.PRMS: the surrounding bits (RXEN, TXEN, RCVOWN) were
     * programmed by the init sequence and must be preserved. This is not delivered on the
     * driver's dispatch queue, and setInterfaceEnable's PHY work may be running register
     * transfers at the same time; readRegister and writeRegister make each transfer
     * atomic. Nothing else after Start() touches MAC_CR, so the two transfers here need
     * no lock between them. */
    if (ivars->stopping) {
        return kIOReturnOffline;
    }

    uint32_t macCr = 0;
    kern_return_t kr = readRegister(LAN7500_REG_RFE_CTL, &macCr);
    if (kr != kIOReturnSuccess) {
        Log("setPromiscuousModeEnable(%{public}s): RFE_CTL read failed: 0x%x",
            enable ? "true" : "false", kr);
        return kr;
    }

    uint32_t newCr = enable ? (macCr | LAN7500_RFE_CTL_AU)
                            : (macCr & ~LAN7500_RFE_CTL_AU);
    if (newCr != macCr) {
        kr = writeRegister(LAN7500_REG_RFE_CTL, newCr);
        if (kr != kIOReturnSuccess) {
            Log("setPromiscuousModeEnable(%{public}s): RFE_CTL write failed: 0x%x",
                enable ? "true" : "false", kr);
            return kr;
        }
    }
    Log("setPromiscuousModeEnable(%{public}s): RFE_CTL 0x%08x -> 0x%08x",
        enable ? "true" : "false", macCr, newCr);
    return kIOReturnSuccess;
}

/* The live MTU pair. Exactly one MTU is supported: the pool buffers are 2048 bytes and
 * there is no scatter-gather, so anything larger cannot be transmitted. */
IOReturn
LAN7500Driver::setMaxTransferUnit(uint32_t mtu)
{
    /* Refuse before chaining, so the family never records an MTU this driver
     * then rejects. */
    if (mtu != 1500) {
        Log("setMaxTransferUnit(%u) refused -- only 1500 is supported", mtu);
        return kIOReturnUnsupported;
    }
    return super::setMaxTransferUnit(mtu);
}

uint32_t
LAN7500Driver::getMaxTransferUnit()
{
#if LAN7500_TRACE
    uint32_t superMtu = super::getMaxTransferUnit();
    Diag("getMaxTransferUnit(): super -> %u; ours -> 1500", superMtu);
#endif
    return 1500;
}

IOReturn
LAN7500Driver::setInterfaceEnable(bool enable)
{
    Log("setInterfaceEnable(%{public}s)", enable ? "true" : "false");

    /* Teardown has begun: Stop() may already have returned with its cancellation handlers
     * still pending, and those handlers release the buffers an enable would arm I/O into.
     * Refuse before chaining, so the family never records the interface as up. */
    if (enable && ivars->stopping) {
        Log("setInterfaceEnable(true) refused: teardown in progress");
        return kIOReturnOffline;
    }

    /* The family re-enables the interface on wake; make sure the chip survived the sleep.
     * Before the queues and the RX read, so nothing is in flight during a lite reset. */
    if (enable) {
        uint16_t bmsr = 0;
        if (chipLostConfiguration(this, &bmsr)) {
            char why[48];
            snprintf(why, sizeof(why), "at interface enable, BMSR 0x%04x", bmsr);
            reinitChip(this, why);
        }
    }

    static const char *const queueNames[4] = {
        "tx submission", "rx submission", "tx completion", "rx completion"
    };
    IOUserNetworkPacketQueue *queues[4] = {
        ivars->txSubmit, ivars->rxSubmit, ivars->txComplete, ivars->rxComplete
    };

    /* Chain to the base class FIRST, and do not swallow its result:
     * IOUserNetworkEthernet::setInterfaceEnable is what puts the packet queues into a
     * state where the stack will enqueue to them. Without it the interface looks healthy
     * -- UP, RUNNING, correct media -- while the stack never hands it a packet.
     *
     * super:: rather than SUPERDISPATCH because setInterfaceEnable is LOCALONLY
     * (IOUserNetworkEthernet.iig:205): an ordinary in-process C++ virtual call. */
    IOReturn ret = super::setInterfaceEnable(enable);
    Diag("setInterfaceEnable(%{public}s): super -> 0x%x",
         enable ? "true" : "false", ret);
    if (ret != kIOReturnSuccess) {
        Log("super::setInterfaceEnable(%{public}s) failed: 0x%x",
            enable ? "true" : "false", ret);
        return ret;
    }

    if (enable) {
        /* Enable the four packet queues here, after super has enabled the interface,
         * not in Start(): before the interface is enabled, txSubmit and rxComplete
         * refuse setEnable(true) with kIOReturnNotReady and the stack never enqueues
         * a transmit packet. setEnable, not SetEnable: the capital form is the
         * deprecated one. */
        uint32_t enabledCount = 0;

        for (uint32_t i = 0; i < 4; i++) {
            if (queues[i] != nullptr) {
                ret = queues[i]->setEnable(true);
                if (ret != kIOReturnSuccess) {
                    Log("setEnable(true) failed on the %{public}s queue: 0x%x",
                        queueNames[i], ret);
                    goto enable_failed;
                }
            }
            enabledCount = i + 1;
        }
        Log("all four packet queues enabled");

        /* Report the real link state now (a status reported before the interface is
         * enabled is discarded), then keep polling it. Forcing linkReported to the
         * opposite of "down" makes the first poll always report. */
        ivars->linkReported = true;
        ivars->linkMedia    = 0;
        pollLink();
        ivars->linkPolling  = true;
        armLinkTimer(ivars);

        /* Arm the first bulk IN read only now: the RX completion queue refuses
         * deliveries until the interface is enabled, so an earlier completion would
         * have every frame allocated, copied, refused and thrown away. A failure
         * fails the enable rather than leaving an interface that cannot receive.
         *
         * rxRunning is set BEFORE arming: everything serialises on one dispatch
         * queue, so the completion cannot run until this returns, and ordering the
         * state change first keeps "a read is only outstanding while rxRunning"
         * true throughout. The idle-backoff state starts from a clean slate so empty
         * completions from a previous session cannot push a freshly enabled
         * interface straight into backoff. */
        ivars->rxRunning       = true;
        ivars->rxIdleRun       = 0;
        ivars->rxBackoffActive = false;
        ret = armRxRead();
        Diag("setInterfaceEnable(true): armRxRead -> 0x%x", ret);
        if (ret != kIOReturnSuccess) {
            Log("setInterfaceEnable: failed to arm the first RX read: 0x%x", ret);
            ivars->rxRunning = false;
            goto enable_failed;
        }
        Log("setInterfaceEnable: RX armed");
        return kIOReturnSuccess;

enable_failed:
        /* Unwind so the family and the driver agree the interface is down. Without
         * this, a mid-enable failure leaves the interface enabled at the family
         * level with some queues live and, on the arm failure path, a link already
         * reported active over a receive path that is dead. Unwind errors are logged
         * and otherwise ignored: `ret` must keep the original failure. */
        for (uint32_t i = 0; i < enabledCount; i++) {
            if (queues[i] != nullptr) {
                IOReturn er = queues[i]->setEnable(false);
                if (er != kIOReturnSuccess) {
                    Log("enable unwind: setEnable(false) failed on the %{public}s "
                        "queue: 0x%x", queueNames[i], er);
                }
            }
        }
        ivars->linkPolling = false;
        reportLinkStatus(kIOUserNetworkLinkStatusInactive, kIOUserNetworkMediaEthernetAuto);
        IOReturn dr = super::setInterfaceEnable(false);
        if (dr != kIOReturnSuccess) {
            Log("enable unwind: super::setInterfaceEnable(false) failed: 0x%x", dr);
        }
        return ret;
    } else {
        /* Let the receive loop wind down. The outstanding transfer is deliberately NOT
         * aborted -- that belongs to teardown -- so one more completion can still arrive;
         * RxComplete sees rxRunning false, discards it and does not re-arm. */
        ivars->rxRunning = false;
        Log("setInterfaceEnable(false): RX will stop after the outstanding read completes");

        /* Disable the four queues, the mirror of the enable above, in reverse order. A
         * queue left enabled refuses the next setEnable(true) with kIOReturnBadArgument,
         * so without this every disable/enable cycle -- an ifconfig down/up, or the
         * family's own cycle around system sleep -- failed its re-enable and left the
         * interface dead until a replug. Failures are logged and otherwise ignored: the
         * interface is going down regardless. */
        for (int i = 3; i >= 0; i--) {
            if (queues[i] != nullptr) {
                IOReturn er = queues[i]->setEnable(false);
                if (er != kIOReturnSuccess) {
                    Log("setInterfaceEnable(false): setEnable(false) failed on the "
                        "%{public}s queue: 0x%x", queueNames[i], er);
                }
            }
        }

        /* Log totals now as well as at teardown, so a disable/re-enable cycle without a
         * dext restart is summarised per run rather than only once, added together. */
        logDatapathCounters("interface disable");

        /* An armed deadline may still fire once; LinkPollExpired re-arms only while
         * linkPolling holds. */
        ivars->linkPolling = false;
    }
    return kIOReturnSuccess;
}

kern_return_t
LAN7500Driver::SetMulticastAddresses_Impl(const IOUserNetworkMACAddress *addresses __unused,
                                           uint32_t count __unused)
{
    /* The chip accepts all multicast (RFE_CTL.AM, set at init), so any list is already
     * satisfied: succeed so group joins (IPv6 ND, mDNS) are not refused by the stack. */
    return kIOReturnSuccess;
}

kern_return_t
LAN7500Driver::SetAllMulticastModeEnable_Impl(bool enable __unused)
{
    /* All-multicast is always on; see SetMulticastAddresses_Impl above. */
    return kIOReturnSuccess;
}

kern_return_t
LAN7500Driver::SelectMediaType_Impl(IOUserNetworkMediaType mediaType __unused)
{
    return kIOReturnUnsupported;
}

kern_return_t
LAN7500Driver::SetWakeOnMagicPacketEnable_Impl(bool enable __unused)
{
    return kIOReturnUnsupported;
}

kern_return_t
LAN7500Driver::SetMTU_Impl(uint32_t mtu)
{
    /* Accept only the standard MTU; claiming success for anything else would let
     * the stack send frames the hardware path cannot carry. */
    return (mtu == 1500) ? kIOReturnSuccess : kIOReturnUnsupported;
}

kern_return_t
LAN7500Driver::GetMaxTransferUnit_Impl(uint32_t *mtu)
{
    if (mtu == nullptr) {
        return kIOReturnBadArgument;
    }
    *mtu = 1500;                 /* v1 has no jumbo support */
    return kIOReturnSuccess;
}

kern_return_t
LAN7500Driver::SetHardwareAssists_Impl(uint32_t hardwareAssists __unused)
{
    return kIOReturnUnsupported;
}

kern_return_t
LAN7500Driver::GetHardwareAssists_Impl(uint32_t *hardwareAssists)
{
    if (hardwareAssists == nullptr) {
        return kIOReturnBadArgument;
    }
    *hardwareAssists = 0;        /* no checksum offload, no TSO, no VLAN -- v1 scope */
    return kIOReturnSuccess;
}

/* IOUserNetworkEthernet.iig:309 -- getHardwareAddress(ether_addr_t *) LOCALONLY NDK_21.
 * ether_addr_t (octet[6]) is not the deprecated IOUserNetworkMACAddress used by the
 * older RegisterEthernetInterface overload. */
kern_return_t
LAN7500Driver::getHardwareAddress(ether_addr_t *addr)
{
#if LAN7500_TRACE
    {
        /* The family default is read into a LOCAL buffer and only logged; the MAC
         * provenance gate below is the only thing that decides what the stack sees. */
        ether_addr_t  superAddr = {};
        kern_return_t superRet  = super::getHardwareAddress(&superAddr);
        Diag("getHardwareAddress: super -> 0x%x %02x:%02x:%02x:%02x:%02x:%02x; "
             "ours -> 0x%x %02x:%02x:%02x:%02x:%02x:%02x (macValid=%{public}s)",
             superRet,
             superAddr.octet[0], superAddr.octet[1], superAddr.octet[2],
             superAddr.octet[3], superAddr.octet[4], superAddr.octet[5],
             ivars->macValid ? kIOReturnSuccess : kIOReturnNotReady,
             ivars->macAddress[0], ivars->macAddress[1], ivars->macAddress[2],
             ivars->macAddress[3], ivars->macAddress[4], ivars->macAddress[5],
             ivars->macValid ? "true" : "false");
    }
#endif

    if (addr == nullptr) {
        return kIOReturnBadArgument;
    }
    if (!ivars->macValid) {
        /* Never hand back a zero or synthesised address: refusing is what keeps a
         * mis-clocked EEPROM read from reaching the network stack. */
        Log("getHardwareAddress before a validated MAC was available");
        return kIOReturnNotReady;
    }
    /* A loop, not memcpy: the dext currently pulls in no string.h, and there is no
     * reason to add a platform header for six bytes. */
    for (int i = 0; i < LAN7500_MAC_LEN; i++) {
        addr->octet[i] = ivars->macAddress[i];
    }
    return kIOReturnSuccess;
}

/* IOUserNetworkEthernet.iig:185 --
 *   getSupportedMediaArray(MediaWord *mediaArray, uint32_t *mediaCount) LOCALONLY NDK_21
 *
 * Three entries: none, autoselect, then the one real medium. The first two are what
 * System Settings builds its Speed/Duplex dropdowns from, and the family's own initial
 * media is kIOUserNetworkMediaEthernetAuto -- so a list without autoselect leaves the
 * interface starting in a medium absent from its own supported list. Working adapters
 * list none and autoselect first; this matches that shape.
 *
 * mediaCount is an OUTPUT, not a capacity: the stack calls with *mediaCount == 0 and a
 * non-null array, and treating it as a capacity produces SIOCGIFXMEDIA I/O errors. The
 * API offers no way to learn the array's real size; three entries is well inside the
 * smallest list any shipping adapter reports. */
IOReturn
LAN7500Driver::getSupportedMediaArray(MediaWord *mediaArray, uint32_t *mediaCount)
{

    if (mediaCount == nullptr) {
        return kIOReturnBadArgument;
    }
    static const MediaWord media[] = {
        kIOUserNetworkMediaEthernetAuto,
        kIOUserNetworkMediaEthernet10BaseT    | kIOUserNetworkMediaOptionHalfDuplex,
        kIOUserNetworkMediaEthernet10BaseT    | kIOUserNetworkMediaOptionFullDuplex,
        kIOUserNetworkMediaEthernet100BaseTX  | kIOUserNetworkMediaOptionHalfDuplex,
        kIOUserNetworkMediaEthernet100BaseTX  | kIOUserNetworkMediaOptionFullDuplex,
        kIOUserNetworkMediaEthernet1000BaseT  | kIOUserNetworkMediaOptionFullDuplex,
    };
    if (mediaArray != nullptr) {
        memcpy(mediaArray, media, sizeof(media));
    }
    *mediaCount = sizeof(media) / sizeof(media[0]);
    return kIOReturnSuccess;
}

/* Return 0 to prevent the stack from using offloads we do not implement.
 * The deprecated capital-G GetHardwareAssists_Impl is not called by the stack;
 * this is the live method per IOUserNetworkEthernet.iig:228 (LOCALONLY NDK_21). */
uint32_t
LAN7500Driver::getHardwareAssists()
{
#if LAN7500_TRACE
    uint32_t superAssists = super::getHardwareAssists();
    Diag("getHardwareAssists(): super -> 0x%08x; ours -> 0x00000000 (no offloads)",
         superAssists);
#endif
    return 0;
}

/* Advertise no TSO. Per IOUserNetworkEthernet.iig:375 (LOCALONLY NDK_22). */
IOReturn
LAN7500Driver::getTSOOptions(IOUserNetworkTSOOptions *options)
{
#if LAN7500_TRACE
    IOUserNetworkTSOOptions superOptions = {};
    IOReturn superRet = super::getTSOOptions(&superOptions);
    Diag("getTSOOptions: super -> 0x%x mss4 %u mss6 %u; ours -> mss4 0 mss6 0",
         superRet, superOptions.mss4, superOptions.mss6);
#endif
    if (options == nullptr) {
        return kIOReturnBadArgument;
    }
    /* Zero the WHOLE struct: it is a union of {tso_mtu4, tso_mtu6} plus a 56-byte
     * reserved tail, so assigning the two named fields would leave 56 caller-provided
     * bytes untouched while claiming to be zero-initialised. */
    *options = IOUserNetworkTSOOptions{};
    return kIOReturnSuccess;
}

/* Refuse every hardware assist; this hardware offers none. The requested bits are
 * logged because a stack that expects an assist to stick is worth being able to see.
 * Per IOUserNetworkEthernet.iig:369 (LOCALONLY NDK_22). */
IOReturn
LAN7500Driver::setHardwareAssists(uint32_t hardwareAssists, uint32_t hardwareAssistsMask)
{
    /* Refused without chaining, so the family cannot record assist state this
     * driver then disowns. */
    Log("setHardwareAssists: requested=0x%08x, mask=0x%08x -- refused (no offloads)",
        hardwareAssists, hardwareAssistsMask);
    return kIOReturnUnsupported;
}

/* IOUserNetworkEthernet.iig:360 -- getTxDataOffset() LOCALONLY. The data offset the
 * stack reserves ahead of every TX packet, i.e. room for the 8-byte TX command header.
 * The family default is 0; this chip needs 8.
 *
 * getDataVirtualAddress() returns the buffer BASE and does NOT include this offset --
 * the frame begins at base + getDataOff(). Both datapaths add getDataOff() explicitly,
 * so this arithmetic is correct for any value returned here. */
uint16_t
LAN7500Driver::getTxDataOffset()
{
    return (uint16_t)LAN7500_TX_HEADER_LEN;
}
