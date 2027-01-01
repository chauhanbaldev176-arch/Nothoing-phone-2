// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// pong (SM8475) data for the generic UsbfnDwc3Dxe (SamsungPkg). Blob-free: no Qualcomm
// clock/PHY driver exists here, so the eUSB2 PHY, GCC clocks and the repeater stay as ABL
// left them after `fastboot boot` (ABL was serving fastboot on this port a moment before).
// The DWC3 core itself is soft-reset and reprogrammed by the driver.
// UNVERIFIED on hardware: a cold path (no prior ABL fastboot session) gets no PHY bring-up.
//
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PlatformUsbfnLib.h>

#define PONG_DWC3_BASE            0x0A600000  // dwc3@a600000, reg size 0xd93c (pong.dts)
#define PONG_DWC3_GUSB2PHYCFG     (PONG_DWC3_BASE + 0xC200)
#define PONG_GUSB2PHYCFG_PHYIF    BIT3
#define PONG_GUSB2PHYCFG_FREECLK  BIT30

EFI_STATUS
UsbfnPlatformGetData (OUT USBFN_PLATFORM_DATA *PlatformData)
{
  UINT32 PhyCfg;

  if (PlatformData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  // Keep the UTMI width and free-clock bit ABL programmed for the Qualcomm eUSB2 PHY.
  PhyCfg = MmioRead32 (PONG_DWC3_GUSB2PHYCFG);
  DEBUG ((DEBUG_ERROR, "PONGUSB: ABL GUSB2PHYCFG=0x%08x\n", PhyCfg));

  PlatformData->ControllerBase         = PONG_DWC3_BASE;
  PlatformData->MaximumSpeed           = UsbBusSpeedHigh;   // maximum-speed = "high-speed" (pong.dts)
  PlatformData->SuperSpeedPhyDisabled  = TRUE;
  PlatformData->UtmiWidth              = (PhyCfg & PONG_GUSB2PHYCFG_PHYIF) ? UsbfnUtmiWidth16Bit : UsbfnUtmiWidth8Bit;
  PlatformData->Usb2FreeClockExists    = (PhyCfg & PONG_GUSB2PHYCFG_FREECLK) != 0;
  PlatformData->FrameLengthAdjustMask  = 0;                 // leave ABL's GFLADJ
  PlatformData->FrameLengthAdjustValue = 0;
  PlatformData->NumEndpoints           = 0;                 // read from GHWPARAMS3
  PlatformData->VendorId               = 0x18D1;            // Google fastboot identity, as the host tools expect
  PlatformData->ProductId              = 0xD00D;

  return EFI_SUCCESS;
}

EFI_STATUS
UsbfnPlatformPhyInit (VOID)
{
  return EFI_SUCCESS;
}

EFI_STATUS
UsbfnPlatformPhyExit (VOID)
{
  return EFI_SUCCESS;
}

BOOLEAN
UsbfnPlatformIsVbusPresent (VOID)
{
  // No PMIC VBUS sampling without the vendor charger stack; the driver then uses the link state.
  return TRUE;
}
