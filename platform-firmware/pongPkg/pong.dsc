##
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = pong
  PLATFORM_GUID                  = B1604F78-DF37-4803-8BC0-BEF397B882B9
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/pongPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = pongPkg/pong.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 1

  #
  # 0 = SM8475
  # 1 = SM8475    (Overclocked)
  # 2 = SM7475-AB
  #
  SOC_TYPE                       = 0

!include PalimaPkg/PalimaPkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # UEFI Stack
  #
  # 与当前开发用 MemoryMapLib 的 UEFI Stack 区域保持一致，尚未实机验证。
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA760D000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Nothing"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Phone (2)"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"pong"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"Phone_2_pong"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"Phone (2)"

  #
  # Simple Frame Buffer
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1080
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2412
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"

[LibraryClasses]
  # UniXNU boot manager core; DarwinBoot provides the XNU loader protocol.
  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf

  # Advanced Logger chain (official log-capture integration)
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.inf
  AdvancedLoggerAccessLib|AdvLoggerPkg/Library/AdvancedLoggerAccessLib/AdvancedLoggerAccessLib.inf
  QrEncoderLib|MsGraphicsPkg/Library/QrEncoderLib/QrEncoderLib.inf
  AdvancedLoggerHdwPortLib|AdvLoggerPkg/Library/AdvancedLoggerHdwPortLib/AdvancedLoggerHdwPortLib.inf

  #
  # Memory Libraries
  #
  MemoryMapLib|pongPkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # USB device (blob-free): generic DWC3 driver from SamsungPkg with pong's platform data.
  #
  PlatformUsbfnLib|pongPkg/Library/PlatformUsbfnLib/PlatformUsbfnLib.inf

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|pongPkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf

  #
  # K60 keypad sampling (official KeypadDevice protocol producer)
  #
  SerialPortLib|pongPkg/Library/RamLogSerialPortLib/RamLogSerialPortLib.inf
  KeypadDeviceLib|QcomPkg/Library/K60KeypadDeviceLib/K60KeypadDeviceLib.inf

  #
  # Route DXE-phase debug output into the Advanced Logger buffer (official
  # log-capture.md step 2). PEI/SEC/DxeCore keep the serial (framebuffer)
  # DebugLib, so early debug output stays visible on screen unchanged.
  # Entries are echoed back to the framebuffer by the real HdwPort lib.
  #
# The boot log also goes to the memory Android shows as pstore console-ramoops-0 (RamLogSerialPortLib), from SEC on.
[LibraryClasses.common.SEC, LibraryClasses.common.DXE_CORE]
  DebugLib|MdePkg/Library/BaseDebugLibSerialPort/BaseDebugLibSerialPort.inf

[LibraryClasses.common.DXE_DRIVER]
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf


[LibraryClasses.common.UEFI_DRIVER]
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf

[LibraryClasses.common.UEFI_APPLICATION]
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf

[Components]
  UniXNUPkg/Application/UniXNU/UniXNU.inf
  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf
  DarwinBootPkg/Driver/DarwinBoot.inf
  UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf
  UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf
  pongPkg/Drivers/AdvLogDxe/AdvLogDxe.inf
  pongPkg/Drivers/MondrianBootMemoryDxe/MondrianBootMemoryDxe.inf
  SamsungPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  pongPkg/Test/MondrianPayloadProbe/MondrianPayloadProbe.inf
  pongPkg/Test/MondrianInitrdTest/MondrianInitrdTest.inf

  #
  # ACPI Tables
  #
  # Platforms/Xiaomi/mondrian is vendored in this repo: the Silicium-ACPI
  # submodule pin does not carry that platform, so a clean clone could not
  # resolve this module otherwise.
  mondrian/AcpiTables.inf

# K60 debug: ASSERT prints and continues (vendor EnvDxe ctor ASSERT, no RamPartitionDxe)
[PcdsFixedAtBuild]
  gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x03
  # ERROR, INFO, LOAD and WARN: the log is read after a reset, so one line per loaded driver costs nothing.
  gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel|0x80000046
  # K60 debug: UniXNU app logs (menu/payload) become ERROR so they
  # pass the global level and reach the Advanced Logger buffer.
  gUniXNUPkgTokenSpaceGuid.PcdUniXNUDebugLevel|0x80000000
  gUniXNUPkgTokenSpaceGuid.PcdUniXNUDeviceModel|"Nothing Phone (2)"

# RELEASE tooling defines MDEPKG_NDEBUG, and DebugLib.h then turns DEBUG()
# into if(FALSE). The Tools page only reads the Advanced Logger buffer, so
# the menu says "no log" while Print() text is still on the screen. Undefine
# it after the toolchain flag. PcdDebugPrintErrorLevel stays DEBUG_ERROR.
[BuildOptions]
  RELEASE_*_*_CC_FLAGS = -U MDEPKG_NDEBUG
