// SPDX-License-Identifier: BSD-2-Clause-Patent
// Serial output into the zone Android's ramoops driver exposes as /sys/fs/pstore/console-ramoops-0 after a reset.
// Zone: ramoops@85200000 of pong's FDT (2 MiB of dmesg records, then console-size 0x100000). BootShim starts the record.
// XNU's ramoops writer (diting-ramoops-console.patch) appends to the same record.
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/SerialPortLib.h>

#define ZONE_BASE      0x85400000ULL
#define ZONE_CAPACITY  (0x100000U - 12U)
#define ZONE_SIG       0x43474244U    // PERSISTENT_RAM_SIG

UINTN
EFIAPI
SerialPortWrite (
  IN UINT8 *Buffer,
  IN UINTN  NumberOfBytes)
{
  volatile UINT32 *Header = (volatile UINT32 *)ZONE_BASE;
  volatile UINT8  *Data   = (volatile UINT8 *)(ZONE_BASE + 12);

  if (Buffer == NULL) {
    return 0;
  }
  if (Header[0] != ZONE_SIG || Header[2] > ZONE_CAPACITY) {
    Header[1] = 0;
    Header[2] = 0;
    Header[0] = ZONE_SIG;
  }
  UINT32 Size  = Header[2];
  UINTN  Count = MIN (NumberOfBytes, ZONE_CAPACITY - Size);  // full: the first messages are the useful ones
  for (UINTN i = 0; i < Count; i++) {
    Data[Size + i] = Buffer[i];
  }
  Header[2] = Size + (UINT32)Count;
  WriteBackDataCacheRange ((VOID *)(ZONE_BASE + 12 + Size), Count);
  WriteBackDataCacheRange ((VOID *)ZONE_BASE, 12);
  return NumberOfBytes;
}

UINTN
EFIAPI
SerialPortRead (
  OUT UINT8 *Buffer,
  IN  UINTN  NumberOfBytes)
{
  return 0;
}

BOOLEAN
EFIAPI
SerialPortPoll (VOID)
{
  return FALSE;
}

EFI_STATUS
EFIAPI
SerialPortSetControl (IN UINT32 Control)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortGetControl (OUT UINT32 *Control)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortSetAttributes (
  IN OUT UINT64             *BaudRate,
  IN OUT UINT32             *ReceiveFifoDepth,
  IN OUT UINT32             *Timeout,
  IN OUT EFI_PARITY_TYPE    *Parity,
  IN OUT UINT8              *DataBits,
  IN OUT EFI_STOP_BITS_TYPE *StopBits)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortInitialize (VOID)
{
  return EFI_SUCCESS;
}
