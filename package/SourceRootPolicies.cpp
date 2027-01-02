// SPDX-License-Identifier: BSD-2-Clause-Patent
// Authenticate the firmware's root-policy sidecar with a compiled-in owner key.
//
// Two policy shapes are accepted:
//   * a complete envelope (544-byte signed header + block_count * 32-byte hash table) inlined in
//     the /chosen/memory-map/RootPolicies handoff, and
//   * a header-only policy (exactly 544 bytes) whose bare hash table lives in the SHNGROOT v2
//     image on GPT #85 "macos" as a flags-3 data object named "<Window>.vroot".
//
// The second shape is opt-in through the `tbroot_policies=<lba>` boot argument (the 4 KiB LBA of
// the SHNGROOT manifest block). Without that argument a header-only entry is rejected exactly as
// before, so the default behaviour of this file is unchanged. The table is read through the
// read-only Tb375fcUfsTransport, spliced behind the signed header and handed to the *unmodified*
// vr_open(), which re-checks the RSA-3072 signature and sha256(table) == header[88:120].
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
#include <vm/vm_kern_xnu.h>
#include <mach/mach_vm.h>
#include <pexpert/pexpert.h>
#include "verified_root.h"
#include "VerifiedBlockPolicy.h"
#include "Tb375fcUfsTransport.h"

extern "C" {
extern const uint8_t verified_root_key[];
extern const struct vr_crypto vr_xnu_crypto;
NativeVerifiedBlockPolicy verified_root_policies[16];
uint64_t verified_root_policy_count;
}

static uint64_t read64(const uint8_t *p)
{
    uint64_t n = 0;
    for (unsigned i = 0; i != 8; ++i) n |= uint64_t(p[i]) << (i * 8);
    return n;
}

static uint32_t read32(const uint8_t *p)
{
    uint32_t n = 0;
    for (unsigned i = 0; i != 4; ++i) n |= uint32_t(p[i]) << (i * 8);
    return n;
}

// GPT #85 "macos" on LUN2, 4 KiB LBAs (docs/macos-partition-write.md).
static const uint32_t kMacosFirstLba = 28233728u;
static const uint32_t kMacosEndExcl = 62410744u;
// SHNGROOT manifest: "SHNGROOT", u32 version, u32 count, u64 image_bytes, count * 128-byte
// entries {char name[32], u64 offset, u64 size, u32 block_size, u32 flags, u8 sha256[32], 40},
// then the SHA-256 of bytes 0..4063 at 4064.
static const uint32_t kShngrootHeaderBytes = 24u;
static const uint32_t kShngrootEntryBytes = 128u;
static const uint32_t kShngrootMaxEntries = 8u;
static const uint32_t kShngrootDigestAt = 4064u;
static const uint64_t kMaxTableBytes = 512ULL * 1024 * 1024;

// One scratch block for the manifest; the loader runs once, before any window is published.
static uint8_t manifestBlock[TB375FC_UFS_BLOCK];

static bool readLbaBlocks(uint32_t lba, uint32_t blocks, uint8_t *out)
{
    while (blocks) {
        const uint32_t chunk = blocks > TB375FC_UFS_MAX_BLOCKS ? TB375FC_UFS_MAX_BLOCKS : blocks;
        int error;
        for (unsigned retry = 0;; ++retry) {
            error = tb375fc_ufs_read_blocks(lba, chunk, out);
            if (error != -(int)TB375FC_UFS_BUSY || retry >= 1000) break;
            IOSleep(1);
        }
        if (error) return false;
        lba += chunk;
        out += (size_t)chunk * TB375FC_UFS_BLOCK;
        blocks -= chunk;
    }
    return true;
}

// Find the flags-3 data object "<window>.vroot" whose window has exactly imageBytes bytes.
static bool locateTable(uint32_t manifestLba, uint64_t imageBytes, uint64_t tableBytes,
                        uint32_t *tableLba)
{
    if (manifestLba < kMacosFirstLba || manifestLba >= kMacosEndExcl) return false;
    if (!readLbaBlocks(manifestLba, 1, manifestBlock)) return false;
    if (memcmp(manifestBlock, "SHNGROOT", 8)) return false;
    const uint32_t version = read32(manifestBlock + 8);
    const uint32_t count = read32(manifestBlock + 12);
    if (version < 2 || !count || count > kShngrootMaxEntries) return false;
    if (kShngrootHeaderBytes + count * kShngrootEntryBytes > kShngrootDigestAt) return false;
    uint8_t digest[32];
    if (!vr_xnu_crypto.sha256(manifestBlock, kShngrootDigestAt, digest) ||
        memcmp(digest, manifestBlock + kShngrootDigestAt, 32)) return false;
    const uint8_t *window = nullptr;
    for (uint32_t i = 0; i != count; ++i) {
        const uint8_t *entry = manifestBlock + kShngrootHeaderBytes + i * kShngrootEntryBytes;
        if (read32(entry + 52) == 1 && read32(entry + 48) == 512 && read64(entry + 40) == imageBytes) {
            if (window) return false; // two windows of the same size: refuse to guess
            window = entry;
        }
    }
    if (!window) return false;
    uint8_t wanted[32] = {};
    size_t nameBytes = 0;
    while (nameBytes < 32 && window[nameBytes]) ++nameBytes;
    if (!nameBytes || nameBytes > 32 - sizeof(".vroot")) return false;
    memcpy(wanted, window, nameBytes);
    memcpy(wanted + nameBytes, ".vroot", sizeof(".vroot"));
    const uint8_t *object = nullptr;
    for (uint32_t i = 0; i != count; ++i) {
        const uint8_t *entry = manifestBlock + kShngrootHeaderBytes + i * kShngrootEntryBytes;
        if (read32(entry + 52) == 3 && read32(entry + 48) == TB375FC_UFS_BLOCK &&
            !memcmp(entry, wanted, 32)) {
            if (object) return false;
            object = entry;
        }
    }
    if (!object) return false;
    const uint64_t offset = read64(object + 32);
    if (read64(object + 40) != tableBytes || (offset & (TB375FC_UFS_BLOCK - 1))) return false;
    const uint64_t first = (uint64_t)manifestLba + offset / TB375FC_UFS_BLOCK;
    const uint64_t end = first + (tableBytes + TB375FC_UFS_BLOCK - 1) / TB375FC_UFS_BLOCK;
    if (first < kMacosFirstLba || end > kMacosEndExcl) return false;
    *tableLba = (uint32_t)first;
    return true;
}

extern "C" bool native_source_root_policies_load(void)
{
    if (verified_root_policy_count) return true;
    IORegistryEntry *entry = IORegistryEntry::fromPath("/chosen/memory-map", gIODTPlane);
    if (!entry) return false;
    OSData *property = OSDynamicCast(OSData, entry->getProperty("RootPolicies"));
    uint64_t physical = 0, length = 0;
    if (property && property->getLength() == 16) {
        const auto *data = static_cast<const uint8_t *>(property->getBytesNoCopy());
        physical = read64(data);
        length = read64(data + 8);
    }
    entry->release();
    if (!physical || (physical & 4095) || length < 32 || length > 128ULL * 1024 * 1024 ||
        physical > UINT64_MAX - length) return false;
    IOMemoryDescriptor *descriptor = IOMemoryDescriptor::withPhysicalAddress(physical, length, kIODirectionIn);
    if (!descriptor) return false;
    IOMemoryMap *mapping = descriptor->map();
    if (!mapping) { descriptor->release(); return false; }
    vm_offset_t allocation = 0;
    const vm_size_t allocationBytes = round_page(static_cast<vm_size_t>(length));
    const kern_return_t allocated = kmem_alloc(kernel_map, &allocation, allocationBytes,
        static_cast<kma_flags_t>(KMA_KOBJECT | KMA_DATA), VM_KERN_MEMORY_SECURITY);
    if (allocated == KERN_SUCCESS)
        memcpy(reinterpret_cast<void *>(allocation), reinterpret_cast<const void *>(mapping->getVirtualAddress()), length);
    mapping->release();
    descriptor->release();
    if (allocated != KERN_SUCCESS) return false;
    // Protect the copied bytes before authenticating; later firmware or source
    // mappings cannot alter the data from which we publish policy pointers.
    if (mach_vm_protect(kernel_map, allocation, allocationBytes, TRUE, VM_PROT_READ) != KERN_SUCCESS)
        return false;
    const auto *bytes = reinterpret_cast<const uint8_t *>(allocation);
    if (memcmp(bytes, "VROOTB01", 8) || read64(bytes + 8) != 1 || read64(bytes + 24) != length)
        return false;
    const uint64_t count = read64(bytes + 16);
    if (!count || count > 16 || 32 + count * 16 > length) return false;
    // Header-only policies are opt-in: the SHNGROOT manifest LBA must be given explicitly.
    uint32_t manifestLba = 0;
    const bool headerOnly = PE_parse_boot_argn("tbroot_policies", &manifestLba, sizeof(manifestLba)) &&
        manifestLba != 0;
    uint64_t cursor = 32 + count * 16;
    for (uint64_t i = 0; i != count; ++i) {
        const uint64_t offset = read64(bytes + 32 + i * 16);
        const uint64_t size = read64(bytes + 40 + i * 16);
        if (offset != cursor || size < VR_HEADER_BYTES + VR_SIGNATURE_BYTES || size > length - cursor)
            return false;
        const uint8_t *manifest = bytes + offset;
        struct vr_view view = {};
        if (size != VR_HEADER_BYTES + VR_SIGNATURE_BYTES) {
            // Complete envelope in immutable memory (the original TB375FC shape).
            if (vr_open(manifest, size, verified_root_key, 1, &vr_xnu_crypto, &view) != VR_OK)
                return false;
            verified_root_policies[i] = {manifest, size};
            cursor += size;
            continue;
        }
        // Header-only: read the bare table from the SHNGROOT v2 data object and re-authenticate
        // the spliced envelope with the unmodified VerifiedRoot kit.
        if (!headerOnly) return false;
        const uint64_t imageBytes = read64(manifest + 24);
        const uint64_t blockCount = read64(manifest + 32);
        if (!imageBytes || blockCount != (imageBytes + VR_BLOCK_BYTES - 1) / VR_BLOCK_BYTES) return false;
        const uint64_t tableBytes = blockCount * 32;
        if (!tableBytes || tableBytes > kMaxTableBytes) return false;
        uint32_t tableLba = 0;
        if (!locateTable(manifestLba, imageBytes, tableBytes, &tableLba)) return false;
        const uint64_t envelopeBytes = VR_HEADER_BYTES + VR_SIGNATURE_BYTES + tableBytes;
        const uint32_t readBlocks = static_cast<uint32_t>((tableBytes + TB375FC_UFS_BLOCK - 1) / TB375FC_UFS_BLOCK);
        const vm_size_t splicedBytes = round_page(static_cast<vm_size_t>(
            VR_HEADER_BYTES + VR_SIGNATURE_BYTES + static_cast<uint64_t>(readBlocks) * TB375FC_UFS_BLOCK));
        vm_offset_t spliced = 0;
        if (kmem_alloc(kernel_map, &spliced, splicedBytes,
                static_cast<kma_flags_t>(KMA_KOBJECT | KMA_DATA), VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS)
            return false;
        memcpy(reinterpret_cast<void *>(spliced), manifest, VR_HEADER_BYTES + VR_SIGNATURE_BYTES);
        if (!readLbaBlocks(tableLba, readBlocks,
                reinterpret_cast<uint8_t *>(spliced) + VR_HEADER_BYTES + VR_SIGNATURE_BYTES)) return false;
        if (mach_vm_protect(kernel_map, spliced, splicedBytes, TRUE, VM_PROT_READ) != KERN_SUCCESS)
            return false;
        if (vr_open(reinterpret_cast<const uint8_t *>(spliced), envelopeBytes,
                verified_root_key, 1, &vr_xnu_crypto, &view) != VR_OK) return false;
        IOLog("Tb375fcRoot: header-only policy %llu accepted: manifest lba=%u table lba=%u "
              "blocks=%llu bytes=%llu\n", (unsigned long long)i, manifestLba, tableLba,
              (unsigned long long)blockCount, (unsigned long long)tableBytes);
        verified_root_policies[i] = {reinterpret_cast<const uint8_t *>(spliced), envelopeBytes};
        cursor += size;
    }
    if (cursor != length) return false;
    verified_root_policy_count = count;
    return true;
}
