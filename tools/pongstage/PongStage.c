// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongStage: reserve the XNU window, receive the root image into it over USB (fastboot protocol on
// EFI_USBFN_IO_PROTOCOL, which pongPkg's UsbfnDwc3Dxe produces), publish PONG_RESIDENT_TABLE and
// return, so UniXNU's menu boots the xnu entry and DarwinBoot uses the window as it is. Nothing is
// written to storage.
// Load options: "window=HEX" (XNU window bytes, default 7 GiB) "resident=HEX" (emulator: the image is in memory) and "window-test" (no USB: reserve,
// publish an empty table, return; the first on-phone test). "image=NAME" takes the root image from
// \\EFI\\UniXNU\\NAME on the boot volume instead of USB (tools/ram-image/pack_restore.py writes it).
#include <Uefi.h>
#include <IndustryStandard/Usb.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UsbFunctionIo.h>
#include "PongStageCore.h"

#define DEFAULT_XNU_BYTES  0x1C0000000ULL
#define USB_EP_OUT         PONG_EP_OUT
#define USB_EP_IN          PONG_EP_IN
#define USB_XFER           SIZE_1MB

STATIC EFI_GUID mResidentGuid = PONG_RESIDENT_TABLE_GUID;

STATIC EFI_USBFN_IO_PROTOCOL *mUsb;
STATIC UINT8 *mRx, *mTx, *mEp0;
STATIC BOOLEAN mConnected;
STATIC PONG_STAGE mStage;

STATIC
EFI_STATUS
UsbStart (VOID)
{
  // The driver reads only these: the interface's NumEndpoints and each endpoint's address and type.
  STATIC EFI_USB_ENDPOINT_DESCRIPTOR *Endpoints[2];
  STATIC EFI_USB_INTERFACE_INFO Interface;
  STATIC EFI_USB_INTERFACE_INFO *Interfaces[1] = { &Interface };
  STATIC EFI_USB_CONFIG_INFO Config;
  STATIC EFI_USB_CONFIG_INFO *Configs[1] = { &Config };
  STATIC EFI_USB_DEVICE_INFO Device;
  EFI_STATUS Status;

  Status = gBS->LocateProtocol (&gEfiUsbFunctionIoProtocolGuid, NULL, (VOID **)&mUsb);
  if (EFI_ERROR (Status)) { return Status; }
  Endpoints[0] = (EFI_USB_ENDPOINT_DESCRIPTOR *)(VOID *)(UINTN)(mPongCfgDesc + 18);
  Endpoints[1] = (EFI_USB_ENDPOINT_DESCRIPTOR *)(VOID *)(UINTN)(mPongCfgDesc + 25);
  Interface.InterfaceDescriptor = (EFI_USB_INTERFACE_DESCRIPTOR *)(VOID *)(UINTN)(mPongCfgDesc + 9);
  Interface.EndpointDescriptorTable = Endpoints;
  Config.ConfigDescriptor = (EFI_USB_CONFIG_DESCRIPTOR *)(VOID *)(UINTN)mPongCfgDesc;
  Config.InterfaceInfoTable = Interfaces;
  Device.DeviceDescriptor = (EFI_USB_DEVICE_DESCRIPTOR *)(VOID *)(UINTN)mPongDevDesc;
  Device.ConfigInfoTable = Configs;
  if (EFI_ERROR (mUsb->AllocateTransferBuffer (mUsb, USB_XFER, (VOID **)&mRx)) ||
      EFI_ERROR (mUsb->AllocateTransferBuffer (mUsb, USB_XFER, (VOID **)&mTx)) ||
      EFI_ERROR (mUsb->AllocateTransferBuffer (mUsb, EFI_PAGE_SIZE, (VOID **)&mEp0))) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = mUsb->StartController (mUsb);
  if (EFI_ERROR (Status)) { return Status; }
  Status = mUsb->ConfigureEnableEndpoints (mUsb, &Device);  // also connects the pull-up
  if (EFI_ERROR (Status)) { mUsb->StopController (mUsb); }
  return Status;
}

STATIC
VOID
UsbSetup (CONST UINT8 *Req)
{
  CONST UINT8 *Data;
  int Configured = mConnected;
  int N = PongSetup (Req, &Data, &Configured);
  UINTN Size;
  BOOLEAN Stall = TRUE;

  mConnected = (BOOLEAN)Configured;
  if (N < 0) {
    // Either direction stalls EP0 and re-arms it for the next setup packet.
    mUsb->SetEndpointStallState (mUsb, 0, EfiUsbEndpointDirectionDeviceTx, &Stall);
  } else if (N > 0) {
    CopyMem (mEp0, Data, (UINTN)N);
    Size = (UINTN)N;
    mUsb->Transfer (mUsb, 0, EfiUsbEndpointDirectionDeviceTx, &Size, mEp0);
  }
  // N == 0: no data stage; the driver runs the status stage itself.
}

// Pump events until Endpoint completes: bytes, or -1 on abort/error/cable change. 0xff: cable only.
STATIC
INT64
UsbWait (UINT8 Endpoint)
{
  for (;;) {
    EFI_USBFN_MESSAGE Msg = EfiUsbMsgNone;
    EFI_USBFN_MESSAGE_PAYLOAD Data;
    UINTN Size = sizeof (Data);
    BOOLEAN Was = mConnected;
    if (EFI_ERROR (mUsb->EventHandler (mUsb, &Msg, &Size, &Data))) { continue; }
    switch (Msg) {
      case EfiUsbMsgSetupPacket:
        UsbSetup ((CONST UINT8 *)&Data.udr);
        if (mConnected != Was) { return -1; }
        break;
      case EfiUsbMsgBusEventDetach:
      case EfiUsbMsgBusEventReset:
        mConnected = FALSE;  // the driver ended any bulk transfer; the host re-enumerates
        return -1;
      case EfiUsbMsgEndpointStatusChangedRx:
      case EfiUsbMsgEndpointStatusChangedTx:
        if ((Data.utr.EndpointIndex | (Data.utr.Direction == EfiUsbEndpointDirectionDeviceTx ? 0x80 : 0)) == Endpoint) {
          return (Data.utr.TransferStatus == UsbTransferStatusComplete) ? (INT64)Data.utr.BytesTransferred : -1;
        }
        break;
      default:
        break;
    }
  }
}

STATIC
INT64
UsbXfer (UINT8 Endpoint, UINTN Bytes, VOID *Buffer)
{
  UINTN Size = Bytes;
  EFI_USBFN_ENDPOINT_DIRECTION Dir = (Endpoint & 0x80) ? EfiUsbEndpointDirectionDeviceTx : EfiUsbEndpointDirectionDeviceRx;
  return EFI_ERROR (mUsb->Transfer (mUsb, Endpoint & 0x0f, Dir, &Size, Buffer)) ? -1 : UsbWait (Endpoint);
}

STATIC INT64 UsbRx (UINT64 Bytes) { return UsbXfer (USB_EP_OUT, (UINTN)Bytes, mRx); }

STATIC
VOID
Reply (CONST CHAR8 *Code, CONST CHAR8 *Text)
{
  UINTN N = 0;
  while (*Code) { mTx[N++] = (UINT8)*Code++; }
  while (*Text && N < PONG_CMD_MAX) { mTx[N++] = (UINT8)*Text++; }
  (VOID)UsbXfer (USB_EP_IN, N, mTx);
}

STATIC
EFI_STATUS
GetMap (EFI_MEMORY_DESCRIPTOR **Map, UINTN *Size, UINTN *Stride)
{
  UINTN Key;
  UINT32 Version;
  EFI_STATUS Status;
  *Map = NULL;
  *Size = 0;
  Status = gBS->GetMemoryMap (Size, NULL, &Key, Stride, &Version);
  if (Status != EFI_BUFFER_TOO_SMALL) { return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR; }
  *Size += 8 * *Stride;
  *Map = AllocatePool (*Size);
  if (*Map == NULL) { return EFI_OUT_OF_RESOURCES; }
  Status = gBS->GetMemoryMap (Size, *Map, &Key, Stride, &Version);
  if (EFI_ERROR (Status)) { FreePool (*Map); *Map = NULL; }
  return Status;
}

// Free write-back RAM, adjacent descriptors merged. Returns the number of runs (at most Max).
STATIC
UINTN
FreeRuns (PONG_RUN *Runs, UINTN Max)
{
  EFI_MEMORY_DESCRIPTOR *Map, *D;
  UINTN Size, Stride, Offset, Count = 0;
  if (EFI_ERROR (GetMap (&Map, &Size, &Stride))) { return 0; }
  for (Offset = 0; Offset + Stride <= Size; Offset += Stride) {
    D = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
    if ((D->Type != EfiConventionalMemory) || !(D->Attribute & EFI_MEMORY_WB) || (D->NumberOfPages == 0)) { continue; }
    if (Count && (Runs[Count - 1].Base + Runs[Count - 1].Bytes == D->PhysicalStart)) {
      Runs[Count - 1].Bytes += EFI_PAGES_TO_SIZE (D->NumberOfPages);
    } else if (Count < Max) {
      Runs[Count].Base = D->PhysicalStart;
      Runs[Count++].Bytes = EFI_PAGES_TO_SIZE (D->NumberOfPages);
    }
  }
  FreePool (Map);
  return Count;
}

STATIC
EFI_STATUS
ReserveWindow (UINT64 XnuBytes)
{
  PONG_RUN Runs[256];
  UINTN Count;
  EFI_PHYSICAL_ADDRESS Base, Want;
  EFI_STATUS Status;

  if (mStage.XnuBytes) {
    gBS->FreePages (mStage.WindowBase, EFI_SIZE_TO_PAGES (mStage.XnuBytes + PONG_WINDOW_SLACK));
    mStage.WindowBase = mStage.XnuBytes = 0;
  }
  Count = FreeRuns (Runs, ARRAY_SIZE (Runs));
  Want = PongPickWindow (Runs, Count, XnuBytes + PONG_WINDOW_SLACK);
  if (Want == 0) { return EFI_OUT_OF_RESOURCES; }
  Base = Want;
  Status = gBS->AllocatePages (AllocateAddress, EfiLoaderCode, EFI_SIZE_TO_PAGES (XnuBytes + PONG_WINDOW_SLACK), &Base);
  if (EFI_ERROR (Status)) { return Status; }
  if (Base != Want) {
    gBS->FreePages (Base, EFI_SIZE_TO_PAGES (XnuBytes + PONG_WINDOW_SLACK));
    return EFI_COMPROMISED_DATA;
  }
  mStage.WindowBase = Base;
  mStage.XnuBytes = XnuBytes;
  Print (L"PONGSTAGE: window 0x%lx + 0x%lx\n", Base, XnuBytes);
  return EFI_SUCCESS;
}

STATIC
VOID
MemmapInfo (VOID)
{
  PONG_RUN Runs[256];
  UINTN Count, Index;
  CHAR8 Line[PONG_CMD_MAX];
  Count = FreeRuns (Runs, ARRAY_SIZE (Runs));
  for (Index = 0; Index < Count; Index++) {
    if (Runs[Index].Bytes < SIZE_64MB) { continue; }
    AsciiSPrint (Line, sizeof (Line), "free 0x%lx + 0x%lx (%lu MiB)", Runs[Index].Base, Runs[Index].Bytes, Runs[Index].Bytes >> 20);
    Reply ("INFO", Line);
  }
  AsciiSPrint (Line, sizeof (Line), "held 0x%lx + 0x%lx", mStage.WindowBase, mStage.XnuBytes);
  Reply ("INFO", Line);
}

// Receive Bytes into the image at the armed chunk offset, CRC on the way. Returns bytes received.
STATIC
UINT64
Download (UINT64 Bytes, UINT32 *Crc)
{
  UINT8 *Dest = (UINT8 *)(UINTN)(mStage.WindowBase + PONG_IMAGE_OFFSET + mStage.ChunkOffset);
  UINT64 Got = 0;
  CHAR8 Data[16];
  *Crc = 0;
  AsciiSPrint (Data, sizeof (Data), "DATA%08lx", Bytes);
  Reply (Data, "");
  while (Got < Bytes) {
    INT64 N = UsbRx (MIN (Bytes - Got, (UINT64)USB_XFER));
    if (N <= 0 || (UINT64)N > Bytes - Got) { break; }
    CopyMem (Dest + Got, mRx, (UINTN)N);
    *Crc = PongCrc32 (*Crc, mRx, (UINT64)N);
    Got += (UINT64)N;
  }
  return Got;
}

STATIC
EFI_STATUS
Publish (UINT32 Crc, CHAR8 *Text)
{
  PONG_RESIDENT_TABLE *Table = AllocatePool (sizeof (*Table));
  if (Table == NULL) { AsciiStrCpyS (Text, PONG_CMD_MAX, "no pool"); return EFI_OUT_OF_RESOURCES; }
  if (!PongBootTable (&mStage, Crc, Table, Text)) { FreePool (Table); return EFI_COMPROMISED_DATA; }
  return gBS->InstallConfigurationTable (&mResidentGuid, Table);
}

STATIC
BOOLEAN
ReadAll (EFI_FILE_PROTOCOL *File, VOID *Buffer, UINT64 Bytes)
{
  UINTN Size;
  for (; Bytes; Bytes -= Size, Buffer = (UINT8 *)Buffer + Size) {
    Size = (UINTN)MIN (Bytes, (UINT64)SIZE_16MB);
    if (EFI_ERROR (File->Read (File, &Size, Buffer)) || (Size == 0)) { return FALSE; }
  }
  return TRUE;
}

// Unpack a PONGSPR1 file (runs of non-zero bytes) into the window. Publish checks the CRC of the result.
STATIC
EFI_STATUS
LoadImageFile (CONST CHAR8 *Name)
{
  EFI_HANDLE *Handles;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL *Root, *File = NULL;
  UINT8 *Dest = (UINT8 *)(UINTN)(mStage.WindowBase + PONG_IMAGE_OFFSET);
  UINT64 *Runs, Total;
  UINT32 Head[6];
  UINTN Count, Index;
  CHAR16 Path[96];
  EFI_STATUS Status;

  UnicodeSPrint (Path, sizeof (Path), L"\\EFI\\UniXNU\\%a", Name);
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) { return Status; }
  for (Index = 0; (Index < Count) && (File == NULL); Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) ||
        EFI_ERROR (Fs->OpenVolume (Fs, &Root))) { continue; }
    if (EFI_ERROR (Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0))) { File = NULL; }
    Root->Close (Root);
  }
  FreePool (Handles);
  if (File == NULL) { return EFI_NOT_FOUND; }
  Status = EFI_COMPROMISED_DATA;
  if (!ReadAll (File, Head, sizeof (Head)) || (CompareMem (Head, "PONGSPR1", 8) != 0)) { goto Done; }
  Total = Head[2] | LShiftU64 (Head[3], 32);
  if ((Total == 0) || (Total > PongImageRoom (mStage.XnuBytes)) || (Head[5] > SIZE_64KB)) { goto Done; }
  Runs = AllocatePool (Head[5] * 16 + 1);
  if (Runs == NULL) { Status = EFI_OUT_OF_RESOURCES; goto Done; }
  if (ReadAll (File, Runs, Head[5] * 16)) {
    ZeroMem (Dest, (UINTN)Total);
    for (Index = 0; Index < Head[5]; Index++) {
      if ((Runs[2 * Index] > Total) || (Runs[2 * Index + 1] > Total - Runs[2 * Index]) ||
          !ReadAll (File, Dest + Runs[2 * Index], Runs[2 * Index + 1])) { break; }
    }
    if (Index == Head[5]) {
      mStage.Total = mStage.Received = Total;
      mStage.ImageCrc = Head[4];
      mStage.Started = 1;
      Status = EFI_SUCCESS;
    }
  }
  FreePool (Runs);
Done:
  File->Close (File);
  return Status;
}

STATIC
VOID
ServeUsb (VOID)
{
  CHAR8 Cmd[PONG_CMD_MAX + 1], Text[PONG_CMD_MAX];
  UINT64 Arg, Got;
  UINT32 Crc;
  INT64 N;
  int Act;

  for (;;) {
    if (!mConnected) { (VOID)UsbWait (0xff); continue; }
    N = UsbRx (511);
    if (N <= 0) { continue; }
    N = MIN (N, PONG_CMD_MAX);
    CopyMem (Cmd, mRx, (UINTN)N);
    Cmd[N] = 0;
    Act = PongCommand (&mStage, Cmd, Text, &Arg);
    switch (Act) {
      case PONG_ACT_OKAY: Reply ("OKAY", Text); break;
      case PONG_ACT_FAIL: Reply ("FAIL", Text); break;
      case PONG_ACT_MEMMAP: MemmapInfo (); Reply ("OKAY", ""); break;
      case PONG_ACT_WINDOW:
        if (EFI_ERROR (ReserveWindow (Arg))) {
          (VOID)ReserveWindow (DEFAULT_XNU_BYTES);  // keep a window so "oem boot" still has one
          Reply ("FAIL", "no free run that large (oem memmap)");
        } else {
          Reply ("OKAY", "");
        }
        break;
      case PONG_ACT_DATA:
        Got = Download (Arg, &Crc);
        if (PongDownloadDone (&mStage, Got, Crc, Text)) { Reply ("OKAY", ""); }
        else { Reply ("FAIL", Text); }
        break;
      case PONG_ACT_BOOT:
        Reply ("INFO", "checking the whole image");
        Crc = mStage.Started ? PongCrc32 (0, (VOID *)(UINTN)(mStage.WindowBase + PONG_IMAGE_OFFSET), mStage.Total) : 0;
        if (EFI_ERROR (Publish (Crc, Text))) { Reply ("FAIL", Text); break; }
        Reply ("OKAY", "");
        mUsb->StopController (mUsb);  // DarwinBoot takes USB over from here (UsbOwnership.h)
        return;
    }
  }
}

STATIC
VOID
ParseOptions (EFI_HANDLE Image, UINT64 *XnuBytes, BOOLEAN *WindowTest, CHAR8 ImageName[32], UINT64 *Resident)
{
  EFI_LOADED_IMAGE_PROTOCOL *Loaded;
  CHAR8 Text[128];
  CONST CHAR8 *P;
  UINTN Index, Count;
  unsigned long long Value;

  *XnuBytes = DEFAULT_XNU_BYTES;
  *WindowTest = FALSE;
  *Resident = 0;
  ImageName[0] = 0;
  if (EFI_ERROR (gBS->HandleProtocol (Image, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded)) ||
      (Loaded->LoadOptions == NULL)) { return; }
  Count = MIN (Loaded->LoadOptionsSize / sizeof (CHAR16), sizeof (Text) - 1);
  for (Index = 0; Index < Count && ((CHAR16 *)Loaded->LoadOptions)[Index]; Index++) {
    Text[Index] = (CHAR8)((CHAR16 *)Loaded->LoadOptions)[Index];
  }
  Text[Index] = 0;
  for (P = Text; *P; ) {
    if (PongPrefix (P, "window-test") && (P[11] == 0 || P[11] == ' ')) { *WindowTest = TRUE; }
    if (PongPrefix (P, "window=")) {
      CONST CHAR8 *V = P + 7;
      if (PongHex (&V, &Value) && PongXnuBytesValid (Value)) { *XnuBytes = Value; }
    }
    if (PongPrefix (P, "resident=")) {
      CONST CHAR8 *V = P + 9;
      if (PongHex (&V, &Value)) { *Resident = Value; }
    }
    if (PongPrefix (P, "image=")) {
      for (Index = 0; (Index < 31) && P[6 + Index] && (P[6 + Index] != ' '); Index++) { ImageName[Index] = P[6 + Index]; }
      ImageName[Index] = 0;
    }
    while (*P && *P != ' ') { P++; }
    while (*P == ' ') { P++; }
  }
}

EFI_STATUS
EFIAPI
PongStageEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  UINT64 XnuBytes, Resident;
  BOOLEAN WindowTest;
  CHAR8 Text[PONG_CMD_MAX], ImageName[32];

  (VOID)SystemTable;
  gBS->SetWatchdogTimer (0, 0, 0, NULL);  // the boot manager's 5 minute timer would end a slow upload
  ParseOptions (ImageHandle, &XnuBytes, &WindowTest, ImageName, &Resident);
  Status = ReserveWindow (XnuBytes);
  if (EFI_ERROR (Status)) {
    Print (L"PONGSTAGE: no 0x%lx window: %r; DarwinBoot allocates its own\n", XnuBytes, Status);
    return Status;
  }
  if (WindowTest) {
    Status = Publish (0, Text);
    Print (L"PONGSTAGE: window test, no image: %r\n", Status);
    return Status;
  }
  if (Resident) {   // the emulator: tools/fw-qemu.sh put the image where USB would have
    if (Resident > PongImageRoom (XnuBytes)) { return EFI_BUFFER_TOO_SMALL; }
    mStage.Total = mStage.Received = Resident;
    mStage.Started = 1;
    Status = Publish (mStage.ImageCrc = 0, Text);   // no transfer to check, and 4 GB of CRC are minutes there
    Print (L"PONGSTAGE: resident image at 0x%lx, 0x%lx bytes: %r\n", mStage.WindowBase + PONG_IMAGE_OFFSET, Resident, Status);
    return Status;
  }
  if (ImageName[0]) {
    Status = LoadImageFile (ImageName);
    if (!EFI_ERROR (Status)) {
      Status = Publish (PongCrc32 (0, (VOID *)(UINTN)(mStage.WindowBase + PONG_IMAGE_OFFSET), mStage.Total), Text);
    }
    Print (L"PONGSTAGE: image %a, 0x%lx bytes: %r\n", ImageName, mStage.Total, Status);
    if (EFI_ERROR (Status)) { mStage.Started = 0; (VOID)Publish (0, Text); }   // the kernel then stops at "no root"
    return Status;
  }
  Status = UsbStart ();
  if (EFI_ERROR (Status)) {
    // Nothing published: DarwinBoot then boots as if PongStage were absent.
    gBS->FreePages (mStage.WindowBase, EFI_SIZE_TO_PAGES (mStage.XnuBytes + PONG_WINDOW_SLACK));
    Print (L"PONGSTAGE: USB function protocol: %r\n", Status);
    return Status;
  }
  Print (L"PONGSTAGE: fastboot ready (send.py)\n");
  ServeUsb ();
  Print (L"PONGSTAGE: image 0x%lx bytes resident; continuing to DarwinBoot\n", mStage.Total);
  return EFI_SUCCESS;
}
