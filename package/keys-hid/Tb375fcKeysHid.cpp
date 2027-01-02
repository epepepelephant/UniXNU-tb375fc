// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB375FC macOS 27.3 (26C5035r) power / volume key HID device.
//
// What this is: an IOHIDDevice published for the three physical keys (Power, Volume Up,
// Volume Down) whose vtable is adopted at runtime, exactly like
// package/touch-m4/Tb375fcTouchHidMacos.cpp does for the touch pointer. macOS 27.3 has no
// DriverKit IOUserHIDEventService here (kernelmanagerd is not available), so a plain
// IOService cannot deliver key events; the prelinked IOHIDDevice vtable is copied, every
// slot is re-signed for the adopted table and only two slots are overridden
// (getMetaClass, newReportDescriptor). Input reports then go through the *original*
// IOHIDDevice::handleReport, which feeds the IOHIDInterface nubs created by
// IOHIDDevice::start() and lets the kernel HID stack parse the report descriptor and
// translate Consumer Control usages into system events. No event object is hand-built
// and no IOHIDEvent vtable address is hard-coded.
//
// What this is not: a key poller. This file never maps PMIF, MT6363 or the MT6897 KPD
// block. package/power-m9/Tb375fcKeysPolicy.cpp (branch port/audio-power-usb) owns the
// registers and the debounced sampling and calls tb375fc_keys_hid_report(mask) with the
// mask it already computes; see Tb375fcKeysHid.h. Until that call exists the device is
// published and silent.
//
// Boot-args (all default off):
//   keys=1            required: the key poller's own gate (nothing happens without it)
//   keys-hid=0        disable only this HID device while keeping the poller (default: on
//                     whenever keys>=1)
//   keys-power-sys=1  report Power as Generic Desktop / System Power Down (0x01/0x81)
//                     instead of Consumer / Power (0x0C/0x30); default 0
//   keys-hid-log=0/1  log every delivered report (default 1)
//
// Do not enable together with buttons=1 (package/touch-m4, iPadOS ABI): that path is not
// compiled into a 26C5035r kernel and the poller would fight it over PMIF SWINF_2.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <ptrauth.h>
#include <stdint.h>
#include <string.h>

#include "Tb375fcHidSlots26C5035r.h"
#include "Tb375fcKeysHid.h"

extern kmod_info_t g_kernel_kmod_info;

namespace {

constexpr uint16_t kMetaClassBaseDiversity = 0xcda1; /* "_ZTV15OSMetaClassBase" */
/* Verified 26C5035r com.apple.iokit.IOHIDFamily unslid kernel VAs (prelink-kernel.macho),
 * the same three the touch pointer bridge uses. */
constexpr uintptr_t kHidMetaClassVa = 0xfffffff00cc24958ULL; /* __ZN11IOHIDDevice10gMetaClassE */
constexpr uintptr_t kHidVtableVa    = 0xfffffff0085ef6e0ULL; /* __ZTV11IOHIDDevice + 0x10 (slot 0) */
constexpr uintptr_t kHidC2Va        = 0xfffffff00ab353f0ULL; /* __ZN11IOHIDDeviceC2EPK11OSMetaClass */

constexpr uint32_t kHIDReportTypeInput = 0u;

/* One Application collection (Consumer Control 0x0C/0x01) with three 1-bit momentary
 * fields; bit 0 = Power, bit 1 = Volume Increment, bit 2 = Volume Decrement, bits 3..7
 * padding. Each usage is preceded by its own Usage Page item so the parser cannot carry
 * a stale page into the next field. */
static const uint8_t kKeysReportDescriptorConsumerPower[] = {
    0x05, 0x0C,        /* Usage Page (Consumer)                    */
    0x09, 0x01,        /* Usage (Consumer Control)                */
    0xA1, 0x01,        /* Collection (Application)                */
    0x15, 0x00,        /*   Logical Minimum (0)                   */
    0x25, 0x01,        /*   Logical Maximum (1)                   */
    0x75, 0x01,        /*   Report Size (1)                       */
    0x95, 0x03,        /*   Report Count (3)                      */
    0x05, 0x0C, 0x09, 0x30, /*   Usage Page (Consumer) / Power     */
    0x05, 0x0C, 0x09, 0xE9, /*   Usage Page (Consumer) / Volume Increment */
    0x05, 0x0C, 0x09, 0xEA, /*   Usage Page (Consumer) / Volume Decrement  */
    0x81, 0x02,        /*   Input (Data, Var, Abs)                */
    0x75, 0x05,        /*   Report Size (5)                       */
    0x95, 0x01,        /*   Report Count (1)                      */
    0x81, 0x01,        /*   Input (Const)                         */
    0xC0               /* End Collection                          */
};

/* Same layout, but the power field is Generic Desktop / System Power Down (0x01/0x81),
 * which is what an Apple keyboard's power key sends. */
static const uint8_t kKeysReportDescriptorSystemPower[] = {
    0x05, 0x0C,        /* Usage Page (Consumer)                    */
    0x09, 0x01,        /* Usage (Consumer Control)                */
    0xA1, 0x01,        /* Collection (Application)                */
    0x15, 0x00,        /*   Logical Minimum (0)                   */
    0x25, 0x01,        /*   Logical Maximum (1)                   */
    0x75, 0x01,        /*   Report Size (1)                       */
    0x95, 0x03,        /*   Report Count (3)                      */
    0x05, 0x01, 0x09, 0x81, /*   Usage Page (Generic Desktop) / System Power Down */
    0x05, 0x0C, 0x09, 0xE9, /*   Usage Page (Consumer) / Volume Increment */
    0x05, 0x0C, 0x09, 0xEA, /*   Usage Page (Consumer) / Volume Decrement  */
    0x81, 0x02,        /*   Input (Data, Var, Abs)                */
    0x75, 0x05,        /*   Report Size (5)                       */
    0x95, 0x01,        /*   Report Count (1)                      */
    0x81, 0x01,        /*   Input (Const)                         */
    0xC0               /* End Collection                          */
};

typedef IOReturn (*HidHandleReportFn)(void *self, IOMemoryDescriptor *report,
                                      uint32_t reportType, uint32_t options);

class Tb375fcKeysMetaClass final : public OSMetaClass {
public:
    static void *operator new(size_t, void *p) noexcept { return p; }
    Tb375fcKeysMetaClass(const char *name, const OSMetaClass *superClass, unsigned int size)
        : OSMetaClass(name, superClass, size) {}
    OSObject *alloc() const override { return nullptr; }
};

alignas(Tb375fcKeysMetaClass) static unsigned char gKeysMetaStorage[sizeof(Tb375fcKeysMetaClass)];
static const OSMetaClass *gKeysMeta = nullptr;
static uint64_t gAdoptedHidVtable[TB710FU_HID_VTABLE_SLOTS];
static IOService *gKeysHidDevice = nullptr;
static IOService *gKeysEventDriver = nullptr;
static HidHandleReportFn gHandleReportFn = nullptr;
static const uint8_t *gDescriptor = kKeysReportDescriptorConsumerPower;
static uint32_t gDescriptorLength = sizeof(kKeysReportDescriptorConsumerPower);
static uint32_t gLog = 1u;
static uint8_t gLastMask = 0u;
static bool gPublished = false;
static bool gEventDriverAttempted = false;

static bool is_kernel_pointer(const void *p)
{
    uintptr_t addr = (uintptr_t)p;
    return (addr >> 48) == 0xffffull && (addr & 3u) == 0u;
}

static const OSMetaClass *hid_get_meta_class(const void *self)
{
    (void)self;
    return gKeysMeta;
}

static IOReturn hid_new_report_descriptor(const void *self, IOMemoryDescriptor **descriptor)
{
    (void)self;
    if (!descriptor) return kIOReturnBadArgument;
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::withBytes(
        gDescriptor, gDescriptorLength, kIODirectionNone);
    if (!buf) return kIOReturnNoMemory;
    *descriptor = buf;
    return kIOReturnSuccess;
}

static void install_hid_override(uint64_t *table, unsigned slot, void *fn)
{
    void *raw = ptrauth_strip(fn, ptrauth_key_function_pointer);
    table[slot] = (uint64_t)(uintptr_t)ptrauth_sign_unauthenticated(
        raw, ptrauth_key_function_pointer,
        ptrauth_blend_discriminator(&table[slot], tb710fu_hid_slot_diversity[slot]));
}

/* Re-sign the adopted IOHIDDevice::handleReport entry as a plain function pointer
 * (discriminator 0), the same shape package/touch-m4 uses for the event helpers. The
 * entry itself was already verified to strip into kernel text by the adoption loop. */
static HidHandleReportFn resolve_handle_report(void)
{
    const unsigned slot = TB710FU_HID_SLOT_HANDLE_REPORT;
    const uint16_t div = tb710fu_hid_slot_diversity[slot];
    void *resigned = ptrauth_auth_and_resign(
        (void *)(uintptr_t)gAdoptedHidVtable[slot],
        ptrauth_key_function_pointer,
        ptrauth_blend_discriminator((void *)&gAdoptedHidVtable[slot], div),
        ptrauth_key_function_pointer, 0);
    void *raw = ptrauth_strip(resigned, ptrauth_key_function_pointer);
    if (!raw || !is_kernel_pointer(raw)) {
        IOLog("Tb375fcKeysHid: handleReport slot %u does not strip to kernel text (%p)\n",
              slot, raw);
        return nullptr;
    }
    return reinterpret_cast<HidHandleReportFn>(resigned);
}

static IOService *keys_hid_allocate(void)
{
    const OSSymbol *sym = OSSymbol::withCString("IOHIDDevice");
    const OSMetaClass *hidMeta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
    if (sym) sym->release();
    if (!hidMeta) {
        IOLog("Tb375fcKeysHid: IOHIDDevice metaclass not found\n");
        return nullptr;
    }
    if (hidMeta->getClassSize() != TB710FU_HID_INSTANCE_BYTES) {
        IOLog("Tb375fcKeysHid: IOHIDDevice size=0x%x != 0x%x\n",
              hidMeta->getClassSize(), TB710FU_HID_INSTANCE_BYTES);
        return nullptr;
    }
    if (!gKeysMeta) {
        IOLog("Tb375fcKeysHid: metaclass not registered (preModLoad/postModLoad missing)\n");
        return nullptr;
    }

    const uintptr_t metaAddr = (uintptr_t)hidMeta;
    const uintptr_t slide = metaAddr - kHidMetaClassVa;
    if ((slide & 0x3fffULL) != 0ULL) {
        IOLog("Tb375fcKeysHid: unaligned slide=0x%llx (meta=%p)\n",
              (unsigned long long)slide, (const void *)hidMeta);
        return nullptr;
    }

    const uintptr_t liveVtableAddr = kHidVtableVa + slide;
    const uintptr_t c2Addr = kHidC2Va + slide;
    if (!is_kernel_pointer((const void *)liveVtableAddr) || (liveVtableAddr & 7u) != 0u ||
        !is_kernel_pointer((const void *)c2Addr) || (c2Addr & 3u) != 0u) {
        IOLog("Tb375fcKeysHid: invalid vtable=%p or c2=%p\n",
              (void *)liveVtableAddr, (void *)c2Addr);
        return nullptr;
    }

    uint32_t c2Prologue = 0;
    memcpy(&c2Prologue, (const void *)c2Addr, sizeof(c2Prologue));
    if (c2Prologue != 0xd503245fu) {
        IOLog("Tb375fcKeysHid: C2 prologue 0x%08x != bti c at %p\n",
              c2Prologue, (void *)c2Addr);
        return nullptr;
    }

    const volatile uint64_t *liveVtable = (const volatile uint64_t *)liveVtableAddr;
    for (unsigned i = 0; i < TB710FU_HID_VTABLE_SLOTS; ++i) {
        const uint64_t entry = liveVtable[i];
        const void *raw = ptrauth_strip((const void *)(uintptr_t)entry, ptrauth_key_function_pointer);
        if (!entry || !is_kernel_pointer(raw)) {
            IOLog("Tb375fcKeysHid: bad live vtable slot %u (%p)\n", i, raw);
            return nullptr;
        }
    }

    for (unsigned i = 0; i < TB710FU_HID_VTABLE_SLOTS; ++i) {
        const uint16_t div = tb710fu_hid_slot_diversity[i];
        void *resigned = ptrauth_auth_and_resign(
            (void *)(uintptr_t)liveVtable[i],
            ptrauth_key_function_pointer,
            ptrauth_blend_discriminator((void *)(uintptr_t)&liveVtable[i], div),
            ptrauth_key_function_pointer,
            ptrauth_blend_discriminator((void *)&gAdoptedHidVtable[i], div));
        gAdoptedHidVtable[i] = (uint64_t)(uintptr_t)resigned;
    }
    install_hid_override(gAdoptedHidVtable, TB710FU_HID_SLOT_GET_META_CLASS, (void *)&hid_get_meta_class);
    install_hid_override(gAdoptedHidVtable, TB710FU_HID_SLOT_NEW_REPORT_DESC, (void *)&hid_new_report_descriptor);

    /* Resolve the report entry point before any object is allocated: without it the
     * device could be published but never fed. */
    gHandleReportFn = resolve_handle_report();
    if (!gHandleReportFn) return nullptr;

    void *rawObj = OSObject::operator new(TB710FU_HID_INSTANCE_BYTES);
    if (!rawObj) {
        IOLog("Tb375fcKeysHid: OSObject::operator new(0x%x) failed\n", TB710FU_HID_INSTANCE_BYTES);
        return nullptr;
    }
    memset(rawObj, 0, TB710FU_HID_INSTANCE_BYTES);

    typedef void (*C2Fn)(void *, const OSMetaClass *);
    C2Fn c2 = reinterpret_cast<C2Fn>(
        ptrauth_sign_unauthenticated((void *)c2Addr, ptrauth_key_function_pointer, 0));
    c2(rawObj, gKeysMeta);

    void *signedVptr = ptrauth_sign_unauthenticated(
        (void *)gAdoptedHidVtable, ptrauth_key_cxx_vtable_pointer,
        ptrauth_blend_discriminator(rawObj, kMetaClassBaseDiversity));
    memcpy(rawObj, &signedVptr, sizeof(signedVptr));

    IOService *dev = reinterpret_cast<IOService *>(rawObj);
    gKeysHidDevice = dev;
    IOLog("Tb375fcKeysHid: allocated & adopted %u IOHIDDevice slots (size=0x%x slide=0x%llx)\n",
          TB710FU_HID_VTABLE_SLOTS, hidMeta->getClassSize(), (unsigned long long)slide);
    return dev;
}

/* Mirror of the touch bridge's tree walk: the macOS 27 kernelcache omits the generic
 * IOHIDEventDriver personalities (they moved to DriverKit), so when no event driver
 * shows up under the IOHIDInterface nub one is instantiated from the prelinked class. */
static void keys_hid_inspect_tree(void)
{
    if (!gKeysHidDevice) return;
    OSIterator *c_it = gKeysHidDevice->getChildIterator(gIOServicePlane);
    if (!c_it) return;
    while (IORegistryEntry *iface = OSDynamicCast(IORegistryEntry, c_it->getNextObject())) {
        const char *icls = iface->getMetaClass() ? iface->getMetaClass()->getClassName() : "?";
        bool foundChild = false;
        OSIterator *g_it = iface->getChildIterator(gIOServicePlane);
        if (g_it) {
            while (IORegistryEntry *esvc = OSDynamicCast(IORegistryEntry, g_it->getNextObject())) {
                const char *ecls = esvc->getMetaClass() ? esvc->getMetaClass()->getClassName() : "?";
                IOService *esvcSvc = OSDynamicCast(IOService, esvc);
                if (!gKeysEventDriver && esvcSvc && strcmp(ecls, "IOHIDEventDriver") == 0) {
                    esvcSvc->retain();
                    gKeysEventDriver = esvcSvc;
                }
                IOLog("Tb375fcKeysHid[hid-tree]: iface=%s eventSvc=%s drv=%p\n",
                      icls, ecls, (void *)gKeysEventDriver);
                foundChild = true;
            }
            g_it->release();
        }
        if (!foundChild && !gEventDriverAttempted && strcmp(icls, "IOHIDInterface") == 0) {
            gEventDriverAttempted = true;
            IOService *ifaceSvc = OSDynamicCast(IOService, iface);
            OSObject *rawDrv = OSMetaClass::allocClassWithName("IOHIDEventDriver");
            IOService *drv = OSDynamicCast(IOService, rawDrv);
            if (ifaceSvc && drv) {
                OSDictionary *dprops = OSDictionary::withCapacity(2);
                bool inited = dprops && drv->init(dprops);
                if (dprops) dprops->release();
                bool attached = inited && drv->attach(ifaceSvc);
                bool started = attached && drv->start(ifaceSvc);
                if (started) {
                    drv->retain();
                    gKeysEventDriver = drv;
                    drv->registerService();
                    IOLog("Tb375fcKeysHid: attached IOHIDEventDriver=%p to IOHIDInterface=%p (OK)\n",
                          (void *)drv, (void *)ifaceSvc);
                } else {
                    IOLog("Tb375fcKeysHid: IOHIDEventDriver init=%d attach=%d start=%d FAILED\n",
                          (int)inited, (int)attached, (int)started);
                    if (attached) drv->detach(ifaceSvc);
                }
                drv->release();
            } else {
                IOLog("Tb375fcKeysHid: allocClassWithName(IOHIDEventDriver) failed (raw=%p iface=%p)\n",
                      (void *)rawDrv, (void *)ifaceSvc);
                if (rawDrv) rawDrv->release();
            }
        }
    }
    c_it->release();
}

static bool keys_hid_publish(void)
{
    IOService *root = IOService::getPlatform();
    if (!root) return false;

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        IOLog("Tb375fcKeysHid: preModLoad failed\n");
        return false;
    }
    if (!gKeysMeta) {
        const OSSymbol *sym = OSSymbol::withCString("IOHIDDevice");
        const OSMetaClass *hidMeta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
        if (sym) sym->release();
        if (hidMeta) {
            gKeysMeta = new (gKeysMetaStorage)
                Tb375fcKeysMetaClass("Tb375fcKeysHid", hidMeta, hidMeta->getClassSize());
        }
    }
    OSReturn postKr = OSMetaClass::postModLoad(handle);
    IOLog("Tb375fcKeysHid: postModLoad=0x%x meta=%p\n", postKr, (const void *)gKeysMeta);
    if (postKr != kOSReturnSuccess || !gKeysMeta) return false;

    IOService *hid = keys_hid_allocate();
    if (!hid) return false;

    OSDictionary *props = OSDictionary::withCapacity(4);
    if (!props || !hid->init(props)) {
        if (props) props->release();
        hid->release();
        return false;
    }
    props->release();
    hid->setName("Tb375fcKeysHid");
    /* External USB-style transport without Built-In/DisplayIntegrated, like the touch
     * pointer bridge: hidd must classify it as a plain consumer-control device. */
    hid->setProperty("Transport", "USB");
    hid->setProperty("Manufacturer", "Lenovo");
    hid->setProperty("Product", "TB375FC Keys");
    hid->setProperty("VendorID", 0x17EFULL, 32);
    hid->setProperty("ProductID", 0x375FULL, 32);
    hid->setProperty("PrimaryUsagePage", 0x0CULL, 32);
    hid->setProperty("PrimaryUsage", 0x01ULL, 32);

    bool attached = hid->attach(root);
    bool started = attached && hid->start(root);
    if (!started) {
        IOLog("Tb375fcKeysHid: attach=%d start=%d FAILED\n", attached ? 1 : 0, started ? 1 : 0);
        if (attached) hid->detach(root);
        hid->release();
        return false;
    }
    hid->registerService();
    gPublished = true;
    IOLog("Tb375fcKeysHid: PUBLISHED (Consumer Control 0x0C/0x01, power=%s)\n",
          (gDescriptor == kKeysReportDescriptorSystemPower) ? "system-power-down" : "consumer-power");

    keys_hid_inspect_tree();
    if (!gKeysEventDriver) {
        IOSleep(50);
        keys_hid_inspect_tree();
    }
    if (!gKeysEventDriver) {
        IOLog("Tb375fcKeysHid: no IOHIDEventDriver yet; reports stay queued in the HID stack\n");
    }
    return true;
}

static void __attribute__((noreturn)) keysHidWorker(void *param __unused, wait_result_t wr __unused)
{
    /* IOKit and the prelinked IOHIDFamily are not up at EARLY_BOOT; poll for them. */
    for (uint32_t attempt = 0; attempt < 60u; ++attempt) {
        IOSleep(250);
        if (!IOService::getPlatform()) continue;
        const OSSymbol *sym = OSSymbol::withCString("IOHIDDevice");
        const OSMetaClass *hidMeta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
        if (sym) sym->release();
        if (!hidMeta) continue;
        if (keys_hid_publish()) {
            IOLog("Tb375fcKeysHid: ready; waiting for tb375fc_keys_hid_report() from the key poller\n");
        } else {
            IOLog("Tb375fcKeysHid: publish failed; key events stay unavailable\n");
        }
        break;
    }
    if (!gPublished) {
        IOLog("Tb375fcKeysHid: IOHIDDevice never became available; driver inert\n");
    }
    for (;;) {
        IOSleep(60000);
    }
}

static void keysHidInit(void)
{
    uint32_t keys = 0;
    if (!PE_parse_boot_argn("keys", &keys, sizeof(keys)) || keys == 0u) {
        return; /* default off: no metaclass, no device, no thread */
    }
    uint32_t hid = 1u;
    if (PE_parse_boot_argn("keys-hid", &hid, sizeof(hid)) && hid == 0u) {
        IOLog("Tb375fcKeysHid: disabled by boot-arg keys-hid=0\n");
        return;
    }
    (void)PE_parse_boot_argn("keys-hid-log", &gLog, sizeof(gLog));
    uint32_t powerSys = 0;
    if (PE_parse_boot_argn("keys-power-sys", &powerSys, sizeof(powerSys)) && powerSys != 0u) {
        gDescriptor = kKeysReportDescriptorSystemPower;
        gDescriptorLength = sizeof(kKeysReportDescriptorSystemPower);
    }

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(keysHidWorker, nullptr, &thread) == KERN_SUCCESS && thread != THREAD_NULL) {
        thread_deallocate(thread);
        IOLog("Tb375fcKeysHid: started (keys=%u power=%s log=%u)\n", keys,
              (gDescriptor == kKeysReportDescriptorSystemPower) ? "system" : "consumer", gLog);
    } else {
        IOLog("Tb375fcKeysHid: ERROR: kernel_thread_start failed\n");
    }
}

}  // namespace

extern "C" void tb375fc_keys_hid_report(uint8_t mask)
{
    if (!gPublished || !gHandleReportFn || !gKeysHidDevice) return;
    if (mask == gLastMask) return;
    gLastMask = mask;

    uint8_t report = 0u;
    if (mask & TB375FC_KEY_POWER) report |= 0x01u;
    if (mask & TB375FC_KEY_VOL_UP) report |= 0x02u;
    if (mask & TB375FC_KEY_VOL_DOWN) report |= 0x04u;

    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::withBytes(
        &report, sizeof(report), kIODirectionNone);
    if (!buf) return;
    const IOReturn rc = gHandleReportFn(gKeysHidDevice, buf, kHIDReportTypeInput, 0u);
    buf->release();
    if (gLog) {
        IOLog("Tb375fcKeysHid: report=0x%02x (power=%u volup=%u voldown=%u) rc=0x%x\n",
              report, (report & 0x01u) ? 1u : 0u, (report & 0x02u) ? 1u : 0u,
              (report & 0x04u) ? 1u : 0u, rc);
    }
}

STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, keysHidInit);
