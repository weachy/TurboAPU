//
//  Backlight.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <Subsystems/Display/DisplayProtocol.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::Subsystems::Display {

/**
 * @brief Hardware transport selected to program internal panel luminance.
 */
enum class BacklightMode : uint8_t {
    None = 0,    ///< External display or disabled backlight path.
    PwmEdp,      ///< DCN eDP PWM via dc_link_set_backlight_level or DCN 1.0 panel_cntl.
    AuxOledNits, ///< OLED millinits via dc_link_set_backlight_level_nits (DPCD 0x0320, 2% floor).
    AuxSdrDpcd,  ///< VESA eDP DPCD brightness register (DPCD 0x0722/0x0723).
    AuxHdrNits,  ///< Non-OLED LCD millinits via dc_link_set_backlight_level_nits (DPCD 0x0320).
};

/**
 * @brief Selects the backlight control mode for a display connector (legacy signature).
 *
 * @param[in] isInternalEdp  True for the internal eDP/LVDS connector; false for external outputs.
 * @param[in] dpcdAuxCapable True when the panel advertises OLED AUX brightness support.
 * @param[in] forceOledFlag  True when -taoled is set.
 *
 * @return Selected BacklightMode.
 * @retval BacklightMode::None Always returned when isInternalEdp is false to avoid stalling external outputs.
 */
inline constexpr BacklightMode selectBacklightMode(bool isInternalEdp, bool dpcdAuxCapable, bool forceOledFlag) {
    if (!isInternalEdp) {
        return BacklightMode::None;
    }
    if (dpcdAuxCapable || forceOledFlag) {
        return BacklightMode::AuxOledNits;
    }
    return BacklightMode::PwmEdp;
}

/**
 * @brief Selects the internal panel backlight transport from live DPCD and dynamic-range state.
 *
 * @param[in] isInternalEdp  True for the internal eDP/LVDS connector; false for external outputs.
 * @param[in] extCaps        Live AMD DPCD 0x0317 sink extended capabilities from dc_link.
 * @param[in] forceOledFlag  True when -taoled is set.
 * @param[in] rangeKnown     True when the active display mode dynamicRange was queried.
 * @param[in] isHdr          True when the active display mode is HDR (meaningful if rangeKnown is true).
 * @param[in] vesaDpcdActive True when VESA eDP DPCD brightness control (0x0721 bits [1:0] == 2) is verified.
 *
 * @return Selected BacklightMode.
 * @retval BacklightMode::None Returned whenever isInternalEdp is false.
 */
inline constexpr BacklightMode selectPanelBacklightMode(bool isInternalEdp, DpcdSinkExtCaps extCaps, bool forceOledFlag,
                                                        bool rangeKnown, bool isHdr, bool vesaDpcdActive) {
    if (!isInternalEdp) {
        return BacklightMode::None;
    }
    if (extCaps.oled() || forceOledFlag) {
        return BacklightMode::AuxOledNits;
    }
    if (rangeKnown && isHdr && extCaps.hdrAuxBacklight()) {
        return BacklightMode::AuxHdrNits;
    }
    if (vesaDpcdActive) {
        return BacklightMode::AuxSdrDpcd;
    }
    if ((rangeKnown && !isHdr && extCaps.sdrAuxBacklight()) ||
        (!rangeKnown && (extCaps.sdrAuxBacklight() || extCaps.hdrAuxBacklight()))) {
        return BacklightMode::AuxHdrNits;
    }
    return BacklightMode::PwmEdp;
}

/**
 * @brief Clamps a brightness value to the closed interval [minLevel, maxLevel].
 *
 * @param[in] level    Input brightness value.
 * @param[in] minLevel Inclusive lower bound.
 * @param[in] maxLevel Inclusive upper bound.
 *
 * @return Clamped value in [minLevel, maxLevel], or maxLevel if minLevel > maxLevel.
 */
inline constexpr uint32_t clampBrightnessLevel(uint32_t level, uint32_t minLevel, uint32_t maxLevel) {
    if (minLevel > maxLevel) {
        return maxLevel;
    }
    if (level < minLevel) {
        return minLevel;
    }
    if (level > maxLevel) {
        return maxLevel;
    }
    return level;
}

#ifdef KERNEL
/**
 * @brief Internal eDP/LVDS backlight controller and AppleBacklight integration.
 *
 * Manages panel curve injection, VESA DPCD / HDR AUX nits / OLED AUX / PWM programming,
 * and sleep/wake brightness restoration.
 */
class Backlight {
public:
    /// Callback type used to record -tadbg display bring-up timing entries.
    using TimingRecorderFn = void (*)(const char*);

    /**
     * @brief Registers an optional -tadbg display bring-up timing sink.
     * @param[in] fn Callback receiving formatted timing lines, or nullptr to disable.
     */
    static void setTimingRecorder(TimingRecorderFn fn);

    /**
     * @brief Initializes synchronization primitives, wake callout, and AppleBacklightDisplay matching.
     * @note Activates automatically on laptops unless disabled via AMDBacklight=0.
     */
    static void init();

    /**
     * @brief Resolves and routes framebuffer backlight, link-create, and timing hooks.
     *
     * @param[in,out] patcher Active Lilu KernelPatcher instance.
     * @param[in]     id      Kext load index for AMDRadeonX6000Framebuffer.
     * @param[in]     slide   Base virtual address of the kext text segment.
     * @param[in]     size    Mapped byte size of the kext text segment.
     * @param[in]     profile Matched APU hardware profile (selects DCN 1.0 vs DCN 2.1 path).
     */
    static void processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);

    /**
     * @brief Patches panel key formatting and routes AppleIntelPanel hooks.
     *
     * @param[in,out] patcher Active Lilu KernelPatcher instance.
     * @param[in]     kext    Loaded kext descriptor for AppleBacklight.
     * @param[in]     id      Kext load index for AppleBacklight.
     * @param[in]     slide   Base virtual address of the kext image.
     * @param[in]     size    Mapped byte size of the kext image.
     */
    static void processAppleBacklight(KernelPatcher& patcher, KernelPatcher::KextInfo* kext, size_t id,
                                      mach_vm_address_t slide, size_t size);

    /**
     * @brief Disables Gibraltar and Cello AppleMCCSControl probes that conflict with AMD eDP panels.
     *
     * @param[in,out] patcher Active Lilu KernelPatcher instance.
     * @param[in]     id      Kext load index for AppleMCCSControl.
     * @param[in]     slide   Base virtual address of the kext image.
     * @param[in]     size    Mapped byte size of the kext image.
     */
    static void processAppleMccsControl(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);

    /**
     * @brief Invalidates cached DPCD backlight state and schedules post-wake brightness restoration.
     * @note Lock-free with respect to gBacklightLock; safe to call from controller powerUp.
     */
    static void onControllerPowerUp();

    /**
     * @brief Reports whether an internal eDP/LVDS link or DCN 1.0 panel controller is present.
     * @return True if an internal panel hardware handle has been captured.
     */
    static bool hasEmbeddedPanel();

    /**
     * @brief Returns the captured AMD Display Core dc_link pointer for the internal panel.
     * @return Non-null dc_link pointer if an embedded eDP/LVDS link was created, or nullptr otherwise.
     */
    static void* embeddedLink();
};
#endif

} // namespace TurboAPU::Subsystems::Display

namespace TurboAPU::VegaGfx9 {
using Subsystems::Display::BacklightMode;
using Subsystems::Display::clampBrightnessLevel;
using Subsystems::Display::selectBacklightMode;
using Subsystems::Display::selectPanelBacklightMode;
#ifdef KERNEL
using Subsystems::Display::Backlight;
#endif
} // namespace TurboAPU::VegaGfx9
