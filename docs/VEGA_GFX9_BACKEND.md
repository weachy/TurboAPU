# Vega / GFX9 Backend (`Backends/VegaGfx9/`)

## 1. Hooked Apple Kexts
`VegaGfx9Backend` registers load handlers via `Lilu` (`onKextLoadForce`) for:
- `com.apple.kext.AMDRadeonX5000`
- `com.apple.kext.AMDRadeonX5000HWServices`
- `com.apple.kext.AMDRadeonX5000HWLibs`
- `com.apple.kext.AMDRadeonX6000Framebuffer`
- `com.apple.driver.AppleGraphicsDevicePolicy`
- `com.apple.iokit.IOAcceleratorFamily2`
- `com.apple.kext.AMDRadeonX6000`
- `com.apple.driver.AppleGFXHDA`
- `com.apple.filesystems.apfs`
- `com.apple.driver.AppleBacklight`
- `com.apple.driver.AppleMCCSControl`

## 2. Module Responsibilities
- **`DriverMatch`**: Injects IORegistry properties (`device_type`, `built-in`, `model`, `ATY,FamilyName`) without assuming single-GPU or `FB0`.
- **`AgdpPolicy`**: Prevents black screen under non-Mac SMBIOS configurations.
- **`FirmwareStore`**: Maps `ApuFamily` / `DcnVersion` to build-time embedded `linux-firmware` blobs (`raven_*`, `picasso_*`, `renoir_*`, `green_sardine_*`).
- **`AtomVramPsp`**: Parses/synthesizes ATOMBIOS `VRAM_INFO` & PSP directory structures for GFX9 APUs.
- **`AccelX5000`**: Bridges `AMDRadeonX5000`, `HWServices`, and `HWLibs` (family `0x8E`, GFXOFF capability suppression at `0x206A0` on macOS 13 / `0x206B8` on macOS 14–26, SMU12 GFXCLK floor via `-taperf`, and multi-pool `allocateLargeBlocks` VRAM fallback with strict `onlyNonVisible` enforcement).
- **`X5000Memory`**: Optional `-tauma` pageable-backing implementation. It verifies Apple ABI structures at runtime, tracks mapping/residency, and enables native-small placement, the hot backing cache, PTE map/release coalescing, pooled hand-back, and versioned Metal/OpenGL budget sites through `UserPatchEngine`. It is disabled unless `-tauma` is present, only activates on `supportsUnifiedMemory` profiles, and only exposes user-space budget sites once both ABI routes are installed. See [X5000_UNIFIED_MEMORY.md](X5000_UNIFIED_MEMORY.md).
- **`DisplayX6000` / `DisplayTopology` / `DisplayPipeVrr`**: Branches `AMDRadeonX6000Framebuffer` for `DCN 1.0` vs `DCN 2.1`, adds power-on DP receiver settling delay for hotplug/wake recovery, and synchronizes `IOAccelDisplayPipe2` VRR state.
- **`Backlight`**: Restricts eDP PWM / OLED AUX nits polling to the internal display channel, injects computed 17-point gamma PWM curves, and aligns `AppleIntelPanel::setDisplay` (`+0x108`).
- **`AudioDcn`**: Configures DCN HDMI/DP audio endpoints and `AppleGFXHDA` codec routing.
