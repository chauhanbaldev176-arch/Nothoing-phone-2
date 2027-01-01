// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongStage logic with no UEFI dependency: CRC-32, window choice, the chunk protocol and the
// fastboot command parser. PongStage.c supplies the USB and memory; tests/test_core.c runs this
// file on the host. Protocol (host side in send.py):
//   getvar:product|version|max-download-size|window
//   oem memmap                 INFO lines: free runs of the firmware memory map (read only)
//   oem window SIZE            (hex) re-reserve the XNU window; drops a received image
//   oem ramdisk TOTAL CRC      (hex) start an image of TOTAL bytes whose CRC-32 is CRC
//   oem chunk OFFSET CRC       (hex) the next download is image[OFFSET..] with this CRC-32
//   download:SIZE              <= 768 MiB; OKAY only when the CRC matched (else FAIL, resend)
//   oem boot                   image complete (or none: window test): publish, hand to DarwinBoot
#ifndef PONG_STAGE_CORE_H
#define PONG_STAGE_CORE_H
#include "PongResident.h"

#define PONG_CHUNK_MAX   0x30000000ULL  // 768 MiB: the phone's ABL max-download-size, kept for one host tool
#define PONG_CMD_MAX     64

typedef struct { unsigned long long Base, Bytes; } PONG_RUN;

enum { PONG_ACT_OKAY, PONG_ACT_FAIL, PONG_ACT_DATA, PONG_ACT_BOOT, PONG_ACT_MEMMAP, PONG_ACT_WINDOW };

typedef struct {
  unsigned long long WindowBase, XnuBytes;  // 0 when no window is held
  unsigned long long Total, Received;       // image bytes announced / verified so far
  unsigned long long ChunkOffset, ChunkBytes;
  unsigned int       ImageCrc, ChunkCrc;
  int                Started, ChunkArmed;
} PONG_STAGE;

static unsigned int mPongCrcTable[256];

static inline unsigned int PongCrc32 (unsigned int Crc, const void *Data, unsigned long long Bytes) {
  const unsigned char *P = (const unsigned char *)Data;
  if (mPongCrcTable[1] == 0) {
    for (unsigned int I = 0; I < 256; I++) {
      unsigned int C = I;
      for (int K = 0; K < 8; K++) { C = (C >> 1) ^ (0xedb88320u & (0u - (C & 1))); }
      mPongCrcTable[I] = C;
    }
  }
  Crc = ~Crc;
  while (Bytes--) { Crc = mPongCrcTable[(Crc ^ *P++) & 0xff] ^ (Crc >> 8); }
  return ~Crc;
}

// Lowest 2 MiB aligned base inside the largest run that holds Need bytes. 0 if none does.
static inline unsigned long long PongPickWindow (const PONG_RUN *Runs, unsigned long Count, unsigned long long Need) {
  unsigned long long Best = 0, BestBytes = 0;
  for (unsigned long I = 0; I < Count; I++) {
    unsigned long long Base = Runs[I].Base, End;
    if (Runs[I].Bytes == 0 || Base > ~0ULL - Runs[I].Bytes || Base > ~0ULL - 0x1fffffULL) { continue; }
    End = Base + Runs[I].Bytes;
    Base = (Base + 0x1fffffULL) & ~0x1fffffULL;
    if (Base >= End || End - Base < Need || Base == 0) { continue; }
    if (End - Base > BestBytes) { Best = Base; BestBytes = End - Base; }
  }
  return Best;
}

// Hex number at *S, then spaces. 1 on success; at most 16 digits, so no overflow.
static inline int PongHex (const char **S, unsigned long long *Value) {
  const char *P = *S;
  int Digits = 0;
  if (P[0] == '0' && (P[1] == 'x' || P[1] == 'X')) { P += 2; }
  *Value = 0;
  for (;; P++, Digits++) {
    unsigned D;
    if (*P >= '0' && *P <= '9') { D = (unsigned)(*P - '0'); }
    else if (*P >= 'a' && *P <= 'f') { D = (unsigned)(*P - 'a' + 10); }
    else if (*P >= 'A' && *P <= 'F') { D = (unsigned)(*P - 'A' + 10); }
    else { break; }
    if (Digits == 16) { return 0; }
    *Value = (*Value << 4) | D;
  }
  if (Digits == 0 || (*P != 0 && *P != ' ')) { return 0; }
  while (*P == ' ') { P++; }
  *S = P;
  return 1;
}

static inline int PongPrefix (const char *S, const char *Prefix) {
  while (*Prefix) { if (*S++ != *Prefix++) { return 0; } }
  return 1;
}

static inline void PongCopy (char *Out, const char *Text) {
  int N = 0;
  while (Text[N] && N < PONG_CMD_MAX - 5) { Out[N] = Text[N]; N++; }
  Out[N] = 0;
}

static inline void PongHexOut (char *Out, unsigned long long V) {
  static const char Digits[] = "0123456789abcdef";
  char Tmp[17];
  int N = 0, I = 0;
  do { Tmp[N++] = Digits[V & 15]; V >>= 4; } while (V);
  Out[I++] = '0'; Out[I++] = 'x';
  while (N) { Out[I++] = Tmp[--N]; }
  Out[I] = 0;
}

// Bytes an image may have in a window of XnuBytes (see PongResidentValid).
static inline unsigned long long PongImageRoom (unsigned long long XnuBytes) {
  if (XnuBytes <= PONG_IMAGE_OFFSET + PONG_IMAGE_TAIL) { return 0; }
  XnuBytes -= PONG_IMAGE_OFFSET + PONG_IMAGE_TAIL;
  return XnuBytes < PONG_IMAGE_MAX ? XnuBytes : PONG_IMAGE_MAX;
}

static inline void PongDropImage (PONG_STAGE *S) {
  S->Total = S->Received = S->ChunkOffset = S->ChunkBytes = 0;
  S->ImageCrc = S->ChunkCrc = 0;
  S->Started = S->ChunkArmed = 0;
}

// One command. Reply gets the text after OKAY/FAIL (or nothing). *Arg: DATA size, WINDOW size.
static inline int PongCommand (PONG_STAGE *S, const char *Cmd, char Reply[PONG_CMD_MAX], unsigned long long *Arg) {
  unsigned long long A, B;
  const char *P;
  int Armed = S->ChunkArmed;
  Reply[0] = 0;
  *Arg = 0;
  if (!PongPrefix (Cmd, "getvar:") && !PongPrefix (Cmd, "oem memmap")) { S->ChunkArmed = 0; }  // a chunk is for the very next download
  if (PongPrefix (Cmd, "getvar:")) {
    P = Cmd + 7;
    if (PongPrefix (P, "product") && P[7] == 0) { PongCopy (Reply, "pongstage"); }
    else if (PongPrefix (P, "version") && P[7] == 0) { PongCopy (Reply, "1"); }
    else if (PongPrefix (P, "max-download-size") && P[17] == 0) { PongHexOut (Reply, PONG_CHUNK_MAX); }
    else if (PongPrefix (P, "window") && P[6] == 0) {
      unsigned long N;
      PongHexOut (Reply, S->WindowBase);
      for (N = 0; Reply[N]; N++) {}
      Reply[N] = ' ';
      PongHexOut (Reply + N + 1, S->XnuBytes);
    }
    return PONG_ACT_OKAY;
  }
  if (PongPrefix (Cmd, "oem memmap") && Cmd[10] == 0) { return PONG_ACT_MEMMAP; }
  if (PongPrefix (Cmd, "oem window ")) {
    P = Cmd + 11;
    if (!PongHex (&P, &A) || *P || !PongXnuBytesValid (A)) { PongCopy (Reply, "oem window SIZE: hex, 256M..8G, 2M aligned"); return PONG_ACT_FAIL; }
    PongDropImage (S);
    *Arg = A;
    return PONG_ACT_WINDOW;
  }
  if (PongPrefix (Cmd, "oem ramdisk ")) {
    P = Cmd + 12;
    if (!PongHex (&P, &A) || !PongHex (&P, &B) || *P || B > 0xffffffffULL) { PongCopy (Reply, "oem ramdisk TOTAL CRC32 (hex)"); return PONG_ACT_FAIL; }
    PongDropImage (S);
    if (S->XnuBytes == 0) { PongCopy (Reply, "no window"); return PONG_ACT_FAIL; }
    if (A == 0 || A > PongImageRoom (S->XnuBytes)) { PongCopy (Reply, "image does not fit the window"); return PONG_ACT_FAIL; }
    S->Total = A;
    S->ImageCrc = (unsigned int)B;
    S->Started = 1;
    return PONG_ACT_OKAY;
  }
  if (PongPrefix (Cmd, "oem chunk ")) {
    P = Cmd + 10;
    if (!PongHex (&P, &A) || !PongHex (&P, &B) || *P || B > 0xffffffffULL) { PongCopy (Reply, "oem chunk OFFSET CRC32 (hex)"); return PONG_ACT_FAIL; }
    if (!S->Started) { PongCopy (Reply, "no oem ramdisk"); return PONG_ACT_FAIL; }
    // Sequential: the next chunk, or the last one again (a resend after a CRC failure).
    if (A != S->Received) { PongCopy (Reply, "chunk offset is not the next one"); return PONG_ACT_FAIL; }
    S->ChunkOffset = A;
    S->ChunkCrc = (unsigned int)B;
    S->ChunkArmed = 1;
    return PONG_ACT_OKAY;
  }
  if (PongPrefix (Cmd, "download:")) {
    P = Cmd + 9;
    if (!Armed) { PongCopy (Reply, "oem chunk first"); return PONG_ACT_FAIL; }
    if (!PongHex (&P, &A) || *P || A == 0 || A > PONG_CHUNK_MAX || A > S->Total - S->ChunkOffset) {
      PongCopy (Reply, "bad download size");
      return PONG_ACT_FAIL;
    }
    S->ChunkBytes = A;
    *Arg = A;
    return PONG_ACT_DATA;
  }
  if (PongPrefix (Cmd, "oem boot") && Cmd[8] == 0) {
    if (S->XnuBytes == 0) { PongCopy (Reply, "no window"); return PONG_ACT_FAIL; }
    if (S->Started && S->Received != S->Total) { PongCopy (Reply, "image incomplete"); return PONG_ACT_FAIL; }
    return PONG_ACT_BOOT;
  }
  PongCopy (Reply, "unknown command");
  return PONG_ACT_FAIL;
}

// After the DATA phase: Got bytes landed at image[ChunkOffset..], Crc over them. 1 = accepted.
static inline int PongDownloadDone (PONG_STAGE *S, unsigned long long Got, unsigned int Crc, char Reply[PONG_CMD_MAX]) {
  Reply[0] = 0;
  if (Got != S->ChunkBytes) { PongCopy (Reply, "short download"); return 0; }
  if (Crc != S->ChunkCrc) { PongCopy (Reply, "chunk crc mismatch, resend"); return 0; }
  S->Received = S->ChunkOffset + Got;
  return 1;
}

// Fill the hand-off table. Crc: the whole image re-read just now. 1 = valid table.
static inline int PongBootTable (const PONG_STAGE *S, unsigned int Crc, PONG_RESIDENT_TABLE *T, char Reply[PONG_CMD_MAX]) {
  Reply[0] = 0;
  if (S->Started && Crc != S->ImageCrc) { PongCopy (Reply, "image crc mismatch, resend all"); return 0; }
  T->Magic = PONG_RESIDENT_MAGIC;
  T->Version = PONG_RESIDENT_VERSION;
  T->ImageCrc32 = S->Started ? S->ImageCrc : 0;
  T->WindowBase = S->WindowBase;
  T->XnuBytes = S->XnuBytes;
  T->WindowBytes = S->XnuBytes + PONG_WINDOW_SLACK;
  T->ImageOffset = S->Started ? PONG_IMAGE_OFFSET : 0;
  T->ImageBytes = S->Started ? S->Total : 0;
  if (!PongResidentValid (T)) { PongCopy (Reply, "hand-off table invalid"); return 0; }
  return 1;
}
// USB identity and EP0 standard requests. The UsbFn driver (UsbfnDwc3Dxe) only handles SET_ADDRESS
// itself and passes every other setup packet up, so the descriptors are served from here.
// High speed only (pong.dts maximum-speed), so bcdUSB 2.00, no BOS, no SuperSpeed descriptors.
// 18d1:d00d, the id the Windows fastboot driver already binds. Layout follows HakiOS arch/arm64/boot (MIT).
#define PONG_EP_OUT  0x01
#define PONG_EP_IN   0x81
static const unsigned char mPongDevDesc[18] = { 18, 1, 0x00, 0x02, 0, 0, 0, 64, 0xd1, 0x18, 0x0d, 0xd0, 0x00, 0x01, 1, 2, 3, 1 };
static const unsigned char mPongCfgDesc[32] = {
  9, 2, 32, 0, 1, 1, 0, 0x80, 0x50,
  9, 4, 0, 0, 2, 0xff, 0x42, 0x03, 4,
  7, 5, PONG_EP_IN, 2, 0x00, 0x02, 0,
  7, 5, PONG_EP_OUT, 2, 0x00, 0x02, 0,
};
static const unsigned char mPongQualifier[10] = { 10, 6, 0x00, 0x02, 0xff, 0xff, 0xff, 64, 1, 0 };
static const unsigned char mPongStr0[4] = { 4, 3, 0x09, 0x04 };
static const unsigned char mPongStrMfr[10] = { 10, 3, 'P', 0, 'o', 0, 'n', 0, 'g', 0 };
static const unsigned char mPongStrProd[20] = { 20, 3, 'p', 0, 'o', 0, 'n', 0, 'g', 0, 's', 0, 't', 0, 'a', 0, 'g', 0, 'e', 0 };
static const unsigned char mPongStrIface[18] = { 18, 3, 'f', 0, 'a', 0, 's', 0, 't', 0, 'b', 0, 'o', 0, 'o', 0, 't', 0 };

static const unsigned char mPongStatus[2] = { 0, 0 };

// Answer the 8-byte setup packet Req. Returns the IN data-stage length (already cut to wLength) with
// *Data set, 0 for a request with no data stage that is accepted, or -1 to stall EP0.
// SET_CONFIGURATION sets *Configured to (config value != 0).
static inline int PongSetup (const unsigned char Req[8], const unsigned char **Data, int *Configured) {
  static const unsigned char *const Strings[5] = { mPongStr0, mPongStrMfr, mPongStrProd, mPongStrProd, mPongStrIface };
  unsigned int Value = Req[2] | (Req[3] << 8), Length = Req[6] | (Req[7] << 8), Bytes = 0;
  *Data = 0;
  if ((Req[0] & 0x60) != 0) { return -1; }                           // class/vendor (e.g. MS OS descriptors)
  if (Req[1] == 9 && Req[0] == 0x00) { *Configured = (Value & 0xff) != 0; return 0; }   // SET_CONFIGURATION
  if ((Req[1] == 1 || Req[1] == 3 || Req[1] == 11) && !(Req[0] & 0x80)) { return 0; }  // CLEAR/SET_FEATURE, SET_INTERFACE
  if (!(Req[0] & 0x80)) { return -1; }
  if (Req[1] == 0) { *Data = mPongStatus; Bytes = 2; }                // GET_STATUS
  else if (Req[1] == 6 && (Value >> 8) == 1) { *Data = mPongDevDesc; Bytes = sizeof (mPongDevDesc); }
  else if (Req[1] == 6 && Value == 0x200) { *Data = mPongCfgDesc; Bytes = sizeof (mPongCfgDesc); }
  else if (Req[1] == 6 && (Value >> 8) == 3 && (Value & 0xff) < 5) { *Data = Strings[Value & 0xff]; Bytes = (*Data)[0]; }
  else if (Req[1] == 6 && (Value >> 8) == 6) { *Data = mPongQualifier; Bytes = sizeof (mPongQualifier); }
  else { return -1; }
  // No reply here is a multiple of 64 bytes, so a short reply never needs a zero-length packet.
  return (int)(Bytes < Length ? Bytes : Length);
}
#endif
