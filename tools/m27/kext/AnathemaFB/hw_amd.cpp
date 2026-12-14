// AMD Cezanne / Vega / DCE 6.0 framebuffer backend.
// Written from AMD's public DCE 6.0 / Vega register documentation and open-source Radeon driver knowledge.
// No GPL code. This backend adopts the firmware-left-running display pipe (same pattern as Intel backend).
// PCI vendor: 0x1022 (AMD). Cezanne device IDs: 0x15E8 (Vega 8), 0x15E9, 0x15EB, etc.
#include "hw.h"

enum {
    // DCE 6.0 per-engine MMIO layout
    // The display engine (DCE) registers start at offset 0x1500 from the per-engine MMIO base
    DCE_BASE = 0x1500,

    // CRTC (display controller) registers - one per CRTC (0 and 1 on Cezanne)
    // CRTC register stride is 0x2000
    CRTC0_BASE = DCE_BASE + 0x6000,
    CRTC1_BASE = DCE_BASE + 0x8000,
    CRTC_STRIDE = 0x2000,

    // CRTC registers (relative to CRTCx_BASE)
    CRTC_H_TOTAL        = 0x0000,
    CRTC_H_DISP         = 0x0004,
    CRTC_H_SYNC_STRT_WID = 0x0008,
    CRTC_V_TOTAL        = 0x000C,
    CRTC_V_DISP         = 0x0010,
    CRTC_V_SYNC_STRT_WID = 0x0014,
    CRTC_CONTROL        = 0x0040,
    CRTC_BLANK_CONTROL  = 0x0044,
    CRTC_INTERLACE_CONTROL = 0x0048,

    // SOURCE (plane) registers - primary plane per CRTC
    // Source register stride matches CRTC stride
    SOURCE0_BASE = DCE_BASE + 0x6800,
    SOURCE1_BASE = DCE_BASE + 0x8800,
    SOURCE_STRIDE = 0x2000,

    // SOURCE registers (relative to SOURCEx_BASE)
    GRPH_ENABLE            = 0x0000,
    GRPH_CONTROL           = 0x0004,
    GRPH_PRIMARY_SURFACE_ADDRESS = 0x0010,
    GRPH_SECONDARY_SURFACE_ADDRESS = 0x0018,
    GRPH_PITCH             = 0x0020,
    GRPH_X_START           = 0x0028,
    GRPH_Y_START           = 0x002C,
    GRPH_X_END             = 0x0030,
    GRPH_Y_END             = 0x0034,
    GRPH_FLIP_CONTROL      = 0x0038,

    // GRPH_CONTROL format bits
    GRPH_DEPTH_8BPP       = 0x0,
    GRPH_DEPTH_16BPP      = 0x1,
    GRPH_DEPTH_32BPP      = 0x2,
    GRPH_DEPTH_64BPP      = 0x3,
    GRPH_FORMAT_ARGB8888  = (GRPH_DEPTH_32BPP << 4) | (0x0 << 0), // linear ARGB8888

    // DCCODE (DAC) registers - for EDID reading via I2C
    DACA_BASE = DCE_BASE + 0x7000,
    DACB_BASE = DCE_BASE + 0x9000,
    DC_STRIDE = 0x2000,

    // I2C / AUX registers for EDID (per DDC engine)
    // DDC engine registers
    DDC0_BASE = DCE_BASE + 0x7800,
    DDC1_BASE = DCE_BASE + 0x9800,
    DDC_STRIDE = 0x2000,

    // DDC registers (relative to DDCx_BASE)
    DDC_CONTROL           = 0x0000,
    DDC_SETUP             = 0x0004,
    DDC_SPEED             = 0x0008,
    DDC_DATA              = 0x000C,
    DDC_ABORT             = 0x0010,
    DDC_STATUS            = 0x0014,

    // GPIO / I2C pin control for EDID
    GPIO_BASE = DCE_BASE + 0x10000,
    GPIO_STRIDE = 0x2000,
    GPIO_0 = 0x0000,
    GPIO_1 = 0x0004,
    GPIO_2 = 0x0008,
    GPIO_3 = 0x000C,
    GPIO_4 = 0x0010,
    GPIO_5 = 0x0014,
    GPIO_6 = 0x0018,
    GPIO_7 = 0x001C,
    GPIO_8 = 0x0020,
    GPIO_9 = 0x0024,
    GPIO_10 = 0x0028,
    GPIO_11 = 0x002C,
    GPIO_12 = 0x0030,
    GPIO_13 = 0x0034,
    GPIO_14 = 0x0038,
    GPIO_15 = 0x003C,

    // HPD / connection detection
    HPD_CONTROL = 0x0040,
    HPD_STATUS  = 0x0044,

    // MMIO BAR0 size requirement (AMD GPU MMIO space)
    AMD_MMIO_MIN_SIZE = 0x200000,  // 2MB minimum

    // VRAM aperture (BAR2 on Cezanne) - typically 256MB or 512MB window
    AMD_VRAM_MIN_SIZE = 0x1000000, // 16MB minimum
};

// Cezanne / Vega mobile device IDs
static const uint16_t kCezanneDeviceIDs[] = {
    0x15E8, // Cezanne (Ryzen 5000 mobile, Vega 8)
    0x15E9, // Cezanne variant
    0x15EB, // Cezanne variant
    0x15ED, // Cezanne variant
    0x1636, // Barcelo (refresh of Cezanne)
    0x1638, // Barcelo variant
    0x0000  // terminator
};

FBKind amdKind(uint16_t did)
{
    for (int i = 0; kCezanneDeviceIDs[i]; i++) {
        if (kCezanneDeviceIDs[i] == did) return kFBAMDCezanne;
    }
    return kFBNone;
}

// Read 32-bit from AMD MMIO with DCE base offset
static inline uint32_t amdRd32(FBHW *h, uint32_t off)
{
    return rd32(h, off);
}

static inline void amdWr32(FBHW *h, uint32_t off, uint32_t v)
{
    wr32(h, off, v);
}

static inline uint32_t crtcRd(FBHW *h, int crtc, uint32_t reg)
{
    return amdRd32(h, (crtc == 0 ? CRTC0_BASE : CRTC1_BASE) + reg);
}

static inline void crtcWr(FBHW *h, int crtc, uint32_t reg, uint32_t v)
{
    amdWr32(h, (crtc == 0 ? CRTC0_BASE : CRTC1_BASE) + reg, v);
}

static inline uint32_t sourceRd(FBHW *h, int crtc, uint32_t reg)
{
    return amdRd32(h, (crtc == 0 ? SOURCE0_BASE : SOURCE1_BASE) + reg);
}

static inline void sourceWr(FBHW *h, int crtc, uint32_t reg, uint32_t v)
{
    amdWr32(h, (crtc == 0 ? SOURCE0_BASE : SOURCE1_BASE) + reg, v);
}

// Simple I2C read for EDID (DDC) - blocking, no interrupts
// This is a minimal implementation; real EDID reads use AUX for DP
static bool ddcReadEDID(FBHW *h, int ddcEngine, uint8_t *edid, uint32_t maxLen)
{
    uint32_t ddcBase = (ddcEngine == 0) ? DDC0_BASE : DDC1_BASE;

    // Reset DDC engine
    amdWr32(h, ddcBase + DDC_CONTROL, 0x00000001); // soft reset
    for (int i = 0; i < 1000; i++) {
        if (!(amdRd32(h, ddcBase + DDC_CONTROL) & 0x00000001)) break;
    }

    // Configure I2C speed (100kHz standard)
    amdWr32(h, ddcBase + DDC_SPEED, 0x0000002C); // ~100kHz
    amdWr32(h, ddcBase + DDC_SETUP, 0x00000007); // 7-bit address, no segment

    // Read EDID block 0 (128 bytes) from address 0x50
    for (uint32_t offset = 0; offset < 128 && offset < maxLen; offset++) {
        amdWr32(h, ddcBase + DDC_CONTROL, 0x00000000); // clear
        amdWr32(h, ddcBase + DDC_DATA, (0x50 << 8) | offset); // address + offset
        amdWr32(h, ddcBase + DDC_CONTROL, 0x00000002); // start read

        // Wait for completion
        uint32_t status = 0;
        for (int i = 0; i < 10000; i++) {
            status = amdRd32(h, ddcBase + DDC_STATUS);
            if (status & 0x00000001) break; // done
            if (status & 0x00000002) return false; // error
        }

        if (!(status & 0x00000001)) return false;
        edid[offset] = (uint8_t)(amdRd32(h, ddcBase + DDC_DATA) & 0xFF);
    }

    // If extension block exists (edid[126] > 0), read block 1
    if (maxLen >= 256 && edid[126] > 0) {
        for (uint32_t offset = 0; offset < 128; offset++) {
            amdWr32(h, ddcBase + DDC_CONTROL, 0x00000000);
            amdWr32(h, ddcBase + DDC_DATA, (0x50 << 8) | (128 + offset) | (1 << 15)); // segment 1
            amdWr32(h, ddcBase + DDC_CONTROL, 0x00000002);

            uint32_t status = 0;
            for (int i = 0; i < 10000; i++) {
                status = amdRd32(h, ddcBase + DDC_STATUS);
                if (status & 0x00000001) break;
                if (status & 0x00000002) return false;
            }

            if (!(status & 0x00000001)) return false;
            edid[128 + offset] = (uint8_t)(amdRd32(h, ddcBase + DDC_DATA) & 0xFF);
        }
    }

    return true;
}

bool amdProbe(FBHW *h)
{
    IOPhysicalAddress pa;

    // Map BAR0 (MMIO)
    if (!fbMapBar(h, kIOPCIConfigBaseAddress0, &h->mmioMap, &h->mmio, &pa, &h->mmioLen)) {
        FB_LOG("amd: no MMIO BAR0");
        return false;
    }
    if (h->mmioLen < AMD_MMIO_MIN_SIZE) {
        FB_LOG("amd: MMIO too small (%llu < %u)", h->mmioLen, AMD_MMIO_MIN_SIZE);
        return false;
    }

    // Map BAR2 (VRAM aperture)
    IODeviceMemory *vram = h->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
    if (!vram) {
        FB_LOG("amd: no VRAM BAR2");
        return false;
    }
    h->apertureBase = vram->getPhysicalAddress();
    h->apertureLen = vram->getLength();
    if (h->apertureLen < AMD_VRAM_MIN_SIZE) {
        FB_LOG("amd: VRAM aperture too small (%llu)", h->apertureLen);
        return false;
    }

    FB_LOG("amd: MMIO %llu bytes at %p, VRAM %llu bytes at 0x%llx",
           h->mmioLen, h->mmio, h->apertureLen, (unsigned long long)h->apertureBase);

    // Find which CRTC (0 or 1) the firmware left running
    int activeCrtc = -1;
    for (int c = 0; c < 2; c++) {
        uint32_t ctrl = crtcRd(h, c, CRTC_CONTROL);
        if (ctrl & 0x00000001) { // CRTC_ENABLE bit
            activeCrtc = c;
            FB_LOG("amd: CRTC%d enabled (control=0x%x)", c, ctrl);
            break;
        }
    }

    if (activeCrtc < 0) {
        FB_LOG("amd: no CRTC enabled by firmware");
        return false;
    }
    h->pipe = activeCrtc;

    // Read timing from the active CRTC
    uint32_t hTotal     = crtcRd(h, activeCrtc, CRTC_H_TOTAL);
    uint32_t hDisp      = crtcRd(h, activeCrtc, CRTC_H_DISP);
    uint32_t hSync      = crtcRd(h, activeCrtc, CRTC_H_SYNC_STRT_WID);
    uint32_t vTotal     = crtcRd(h, activeCrtc, CRTC_V_TOTAL);
    uint32_t vDisp      = crtcRd(h, activeCrtc, CRTC_V_DISP);
    uint32_t vSync      = crtcRd(h, activeCrtc, CRTC_V_SYNC_STRT_WID);

    // Extract fields (DCE 6.0 packing)
    uint16_t hActive  = hDisp & 0xFFFF;
    uint16_t hBlank   = (hTotal & 0xFFFF) - hActive;
    uint16_t hSyncOff = (hSync >> 16) & 0xFFFF;
    uint16_t hSyncW   = hSync & 0xFFFF;

    uint16_t vActive  = vDisp & 0xFFFF;
    uint16_t vBlank   = (vTotal & 0xFFFF) - vActive;
    uint16_t vSyncOff = (vSync >> 16) & 0xFFFF;
    uint16_t vSyncW   = vSync & 0xFFFF;

    // Polarity from blank control
    uint32_t blankCtrl = crtcRd(h, activeCrtc, CRTC_BLANK_CONTROL);
    uint8_t hSyncPos = (blankCtrl & 0x00000001) ? 1 : 0;
    uint8_t vSyncPos = (blankCtrl & 0x00000002) ? 1 : 0;

    // Read source (plane) configuration
    uint32_t grphCtrl = sourceRd(h, activeCrtc, GRPH_CONTROL);
    uint32_t format = (grphCtrl >> 4) & 0xF;
    uint32_t depth  = grphCtrl & 0xF;

    // Require linear 32bpp ARGB8888 (format 0x2, depth 0x2)
    if (format != GRPH_DEPTH_32BPP || depth != GRPH_DEPTH_32BPP) {
        FB_LOG("amd: firmware plane not linear 32bpp (fmt=%u depth=%u)", format, depth);
        return false;
    }

    uint32_t pitch = sourceRd(h, activeCrtc, GRPH_PITCH);
    uint32_t xStart = sourceRd(h, activeCrtc, GRPH_X_START);
    uint32_t yStart = sourceRd(h, activeCrtc, GRPH_Y_START);
    uint32_t xEnd   = sourceRd(h, activeCrtc, GRPH_X_END);
    uint32_t yEnd   = sourceRd(h, activeCrtc, GRPH_Y_END);
    uint32_t surfAddr = sourceRd(h, activeCrtc, GRPH_PRIMARY_SURFACE_ADDRESS);

    uint32_t srcW = xEnd - xStart;
    uint32_t srcH = yEnd - yStart;

    if (!srcW || !srcH || srcW > 8192 || srcH > 8192) {
        FB_LOG("amd: invalid source size %ux%u", srcW, srcH);
        return false;
    }

    // Calculate pixel clock from timing (approximate)
    uint64_t totalPixels = (uint64_t)(hActive + hBlank) * (vActive + vBlank);
    uint32_t pclkKHz = totalPixels ? (uint32_t)((60ULL * 1000000ULL * totalPixels) / 1000ULL) : 0;
    // Refine: actual pclk = totalPixels * vRefreshHz / 1000; assume 60Hz for now

    FBMode m = {};
    m.srcW = srcW;
    m.srcH = srcH;
    m.hActive = hActive;
    m.hBlank = hBlank;
    m.hSyncOff = hSyncOff;
    m.hSyncW = hSyncW;
    m.vActive = vActive;
    m.vBlank = vBlank;
    m.vSyncOff = vSyncOff;
    m.vSyncW = vSyncW;
    m.hSyncPos = hSyncPos;
    m.vSyncPos = vSyncPos;
    m.pclkKHz = pclkKHz ? pclkKHz : (uint32_t)((uint64_t)(hActive + hBlank) * (vActive + vBlank) * 60 / 1000);
    m.preferred = 1;
    m.scaled = (srcW != hActive || srcH != vActive) ? 1 : 0;

    h->native = m;
    h->stride = pitch;
    h->surfOffset = surfAddr;
    h->surfMax = h->apertureLen - h->surfOffset;

    FB_LOG("amd: CRTC%d timing %ux%u (active %ux%u) stride %u surfOff 0x%llx surfMax %llu pclk %u kHz",
           activeCrtc, hActive, vActive, srcW, srcH, h->stride,
           (unsigned long long)h->surfOffset, h->surfMax, m.pclkKHz);

    return true;
}

bool amdStart(FBHW *h)
{
    // Determine which DDC engine corresponds to the active CRTC
    // On Cezanne, DDC0 -> CRTC0, DDC1 -> CRTC1 typically
    int ddcEngine = h->pipe;

    // Try to read EDID via DDC/I2C
    h->edidLen = 0;
    if (ddcReadEDID(h, ddcEngine, h->edid, sizeof(h->edid))) {
        h->edidLen = edidValid(h->edid) ? (h->edid[126] ? 256 : 128) : 0;
    }

    // Build mode list
    FBMode pref = {};
    h->modeCount = 0;

    // Native (boot) mode first
    h->modes[h->modeCount++] = h->native;

    // EDID modes
    if (h->edidLen) {
        FBMode em[8];
        uint32_t n = edidModes(h->edid, h->edidLen, em, 8, &pref);
        for (uint32_t i = 0; i < n && h->modeCount < FB_MAX_MODES; i++) {
            // Skip duplicate of native
            if (em[i].srcW == h->native.srcW && em[i].srcH == h->native.srcH) continue;
            // Skip modes that won't fit in VRAM
            if ((uint64_t)em[i].srcW * 4 * em[i].srcH > h->surfMax) continue;
            em[i].preferred = 0;
            h->modes[h->modeCount++] = em[i];
        }
    }

    // Add standard VESA/CVT modes if scaled modes enabled
    if (h->flags & kANFBScaled) {
        addStdModes(h, h->native, false, 4096, 2160, h->surfMax);
    }

    h->curMode = 0;
    h->hwCursor = false; // No hardware cursor in v1 (Vega cursor plane needs TLB binding)

    FB_LOG("amd: EDID %u bytes, %u modes (scaled=%s)", h->edidLen, h->modeCount,
           (h->flags & kANFBScaled) ? "yes" : "no");

    return true;
}

bool amdSetMode(FBHW *h, uint32_t idx)
{
    if (idx >= h->modeCount) return false;

    const FBMode &m = h->modes[idx];

    // On AMD DCE, we update the source (plane) size and position, and the scaler.
    // We do NOT reprogram the CRTC timing (PLL/link) - it stays at native timing.
    // This matches the Intel backend's approach.

    int c = h->pipe;

    // Disable plane while updating
    uint32_t grphCtrl = sourceRd(h, c, GRPH_CONTROL);
    sourceWr(h, c, GRPH_CONTROL, grphCtrl & ~0x1);

    // Update source size (GRPH_X_END = X_START + srcW, etc.)
    sourceWr(h, c, GRPH_X_START, 0);
    sourceWr(h, c, GRPH_Y_START, 0);
    sourceWr(h, c, GRPH_X_END, m.srcW);
    sourceWr(h, c, GRPH_Y_END, m.srcH);
    sourceWr(h, c, GRPH_PITCH, m.srcW * 4); // 32bpp = 4 bytes/pixel

    // Re-enable plane
    sourceWr(h, c, GRPH_CONTROL, grphCtrl | 0x1);

    // If scaled mode, configure the scaler
    // DCE 6.0 scaler is part of the LB (line buffer) / scaler block
    // For simplicity, we rely on the CRTC's built-in scaling when src != active
    // The CRTC will stretch the source to the native timing automatically

    h->stride = m.srcW * 4;
    h->curMode = idx;

    FB_LOG("amd: set mode %u -> %ux%u@%u.%03uHz stride %u (native %ux%u scaled=%d)",
           idx, m.srcW, m.srcH, m.refreshMilliHz() / 1000, m.refreshMilliHz() % 1000,
           h->stride, h->native.srcW, h->native.srcH, m.scaled);

    return true;
}

void amdStop(FBHW *h)
{
    // Disable the plane
    if (h->pipe >= 0 && h->pipe < 2) {
        int c = h->pipe;
        uint32_t grphCtrl = sourceRd(h, c, GRPH_CONTROL);
        sourceWr(h, c, GRPH_CONTROL, grphCtrl & ~0x1);
    }

    // Release any mappings
    if (h->apertureMap) {
        h->apertureMap->release();
        h->apertureMap = nullptr;
    }
    if (h->mmioMap) {
        h->mmioMap->release();
        h->mmioMap = nullptr;
        h->mmio = nullptr;
    }

    FB_LOG("amd: stopped");
}

// v1: hardware cursor not supported (Vega cursor plane needs TLB binding into VM)
bool amdCursorImage(FBHW *h, const uint32_t *argb64x64)
{
    return false;
}

void amdCursorState(FBHW *h, int32_t x, int32_t y, bool visible)
{
    // no-op in v1
}