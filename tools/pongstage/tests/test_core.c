// Host test of PongStageCore.h: CRC, window math, hex/command parsing, the chunk protocol.
// cc -std=c11 -Wall -Wextra -Werror -I.. test_core.c -o test_core && ./test_core
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "PongStageCore.h"

#define GiB (1ULL << 30)
#define MiB (1ULL << 20)

static PONG_STAGE S;
static char R[PONG_CMD_MAX];
static unsigned long long Arg;

static int cmd (const char *c) { return PongCommand (&S, c, R, &Arg); }

static void test_crc (void) {
  assert (PongCrc32 (0, "123456789", 9) == 0xCBF43926u);
  assert (PongCrc32 (PongCrc32 (0, "1234", 4), "56789", 5) == 0xCBF43926u);
  assert (PongCrc32 (0, "", 0) == 0);
}

static void test_window (void) {
  // pong's low bank pieces and the 9 GiB run at 0x840000000 (iomem.txt); start 4 KiB past alignment
  PONG_RUN Runs[] = { { 0x80000000ULL, 600 * MiB }, { 0x800000000ULL, 900 * MiB },
                      { 0x840001000ULL, 9 * GiB - 0x1000 }, { ~0ULL - 0xfff, 0x2000 } };
  unsigned long long Need = 0x1C0000000ULL + PONG_WINDOW_SLACK;
  assert (PongPickWindow (Runs, 4, Need) == 0x840200000ULL);          // aligned up to 2 MiB
  assert (PongPickWindow (Runs, 4, 9 * GiB) == 0);                    // alignment ate the slack
  assert (PongPickWindow (Runs, 2, 512 * MiB) == 0x800000000ULL);     // largest that fits
  assert (PongPickWindow (Runs, 0, 1) == 0);
  assert (PongXnuBytesValid (0x1C0000000ULL) && PongXnuBytesValid (8 * GiB) && !PongXnuBytesValid (8 * GiB + 2 * MiB));
  assert (!PongXnuBytesValid (255 * MiB) && !PongXnuBytesValid (GiB + 4096));
  assert (PongImageRoom (4 * GiB) == 4 * GiB - PONG_IMAGE_OFFSET - PONG_IMAGE_TAIL);
  assert (PongImageRoom (0x1C0000000ULL) == PONG_IMAGE_MAX);
  assert (PongImageRoom (8 * GiB) == PONG_IMAGE_MAX);                 // memdev's 32-bit page count
  assert (PongImageRoom (PONG_IMAGE_OFFSET + PONG_IMAGE_TAIL) == 0);
}

static void test_table (void) {
  PONG_RESIDENT_TABLE T = { PONG_RESIDENT_MAGIC, PONG_RESIDENT_VERSION, 0, 0x840200000ULL,
                            0x1C0000000ULL + PONG_WINDOW_SLACK, 0x1C0000000ULL, PONG_IMAGE_OFFSET, 3584 * MiB };
  assert (PongResidentValid (&T));
  T.ImageBytes = PongImageRoom (T.XnuBytes) + 1; assert (!PongResidentValid (&T));
  T.ImageBytes = PONG_IMAGE_MAX + 1; T.XnuBytes = 8 * GiB; T.WindowBytes = 8 * GiB + PONG_WINDOW_SLACK;
  assert (!PongResidentValid (&T));
  T.ImageBytes = 0; T.ImageOffset = 0; assert (PongResidentValid (&T));       // window test
  T.ImageOffset = PONG_IMAGE_OFFSET; assert (!PongResidentValid (&T));
  T.ImageOffset = 0; T.WindowBase += 4096; assert (!PongResidentValid (&T));
  T.WindowBase -= 4096; T.WindowBytes -= 1; assert (!PongResidentValid (&T));
  T.WindowBytes += 1; T.Magic ^= 1; assert (!PongResidentValid (&T));
}

static void test_hex (void) {
  unsigned long long V;
  const char *P;
  P = "0x1C0000000 rest"; assert (PongHex (&P, &V) && V == 0x1C0000000ULL && strcmp (P, "rest") == 0);
  P = "ffffffffffffffff"; assert (PongHex (&P, &V) && V == ~0ULL && *P == 0);
  P = "10000000000000000"; assert (!PongHex (&P, &V));               // 17 digits
  P = "0x"; assert (!PongHex (&P, &V));
  P = ""; assert (!PongHex (&P, &V));
  P = "12g"; assert (!PongHex (&P, &V));
  P = "-1"; assert (!PongHex (&P, &V));
}

static void test_session (void) {
  static unsigned char Image[3 * 4096 + 100];
  unsigned int Crc0, Crc1, Whole;
  PONG_RESIDENT_TABLE T;
  for (unsigned I = 0; I < sizeof (Image); I++) { Image[I] = (unsigned char)(I * 7 + 3); }
  Whole = PongCrc32 (0, Image, sizeof (Image));
  Crc0 = PongCrc32 (0, Image, 8192);
  Crc1 = PongCrc32 (0, Image + 8192, sizeof (Image) - 8192);
  memset (&S, 0, sizeof (S));

  assert (cmd ("getvar:product") == PONG_ACT_OKAY && strcmp (R, "pongstage") == 0);
  assert (cmd ("getvar:max-download-size") == PONG_ACT_OKAY && strcmp (R, "0x30000000") == 0);
  assert (cmd ("getvar:unknown") == PONG_ACT_OKAY && R[0] == 0);
  assert (cmd ("oem ramdisk 0x100 0x0") == PONG_ACT_FAIL);              // no window yet
  assert (cmd ("oem boot") == PONG_ACT_FAIL);
  assert (cmd ("oem window 0x1000") == PONG_ACT_FAIL);
  assert (cmd ("oem window 0x1C0000000") == PONG_ACT_WINDOW && Arg == 0x1C0000000ULL);
  S.WindowBase = 0x840200000ULL; S.XnuBytes = Arg;                       // what ReserveWindow does
  assert (cmd ("getvar:window") == PONG_ACT_OKAY && strcmp (R, "0x840200000 0x1c0000000") == 0);
  assert (cmd ("oem memmap") == PONG_ACT_MEMMAP);
  assert (cmd ("flash:boot") == PONG_ACT_FAIL && strcmp (R, "unknown command") == 0);
  assert (cmd ("erase:userdata") == PONG_ACT_FAIL);
  assert (cmd ("download:00001000") == PONG_ACT_FAIL);                   // no oem chunk
  assert (cmd ("oem chunk 0 0") == PONG_ACT_FAIL);                       // no oem ramdisk
  assert (cmd ("oem ramdisk 0x1b0000000 0x0") == PONG_ACT_FAIL);         // larger than the window allows
  assert (cmd ("oem ramdisk 0x100 0x100000000") == PONG_ACT_FAIL);       // crc wider than 32 bits

  snprintf (R, sizeof (R), "oem ramdisk 0x%zx 0x%x", sizeof (Image), Whole);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_OKAY); }
  assert (cmd ("oem chunk 0x1000 0x0") == PONG_ACT_FAIL);                // not the next offset
  snprintf (R, sizeof (R), "oem chunk 0x0 0x%x", Crc0);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_OKAY); }
  assert (cmd ("getvar:max-download-size") == PONG_ACT_OKAY);           // fastboot asks before download
  assert (cmd ("download:00002000") == PONG_ACT_DATA && Arg == 8192);
  assert (!PongDownloadDone (&S, 8192, Crc0 ^ 1, R) && S.Received == 0); // bad crc: not advanced
  assert (cmd ("download:00002000") == PONG_ACT_FAIL);                   // chunk is spent: re-arm
  snprintf (R, sizeof (R), "oem chunk 0 0x%x", Crc0);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_OKAY); }
  assert (cmd ("download:00002000") == PONG_ACT_DATA);
  assert (!PongDownloadDone (&S, 4096, Crc0, R) && S.Received == 0);    // short
  snprintf (R, sizeof (R), "oem chunk 0 0x%x", Crc0);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_OKAY); }
  assert (cmd ("download:00002000") == PONG_ACT_DATA);
  assert (PongDownloadDone (&S, 8192, Crc0, R) && S.Received == 8192);
  assert (cmd ("oem boot") == PONG_ACT_FAIL && strcmp (R, "image incomplete") == 0);
  snprintf (R, sizeof (R), "oem chunk 0x2000 0x%x", Crc1);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_OKAY); }
  assert (cmd ("download:00002000") == PONG_ACT_FAIL);                   // past the image end
  snprintf (R, sizeof (R), "oem chunk 0x2000 0x%x", Crc1);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_OKAY); }
  assert (cmd ("download:31000001") == PONG_ACT_FAIL);                   // over 768 MiB
  snprintf (R, sizeof (R), "oem chunk 0x2000 0x%x", Crc1);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_OKAY); }
  snprintf (R, sizeof (R), "download:%08zx", sizeof (Image) - 8192);
  { char C[PONG_CMD_MAX]; strcpy (C, R); assert (cmd (C) == PONG_ACT_DATA); }
  assert (PongDownloadDone (&S, sizeof (Image) - 8192, Crc1, R) && S.Received == sizeof (Image));
  assert (cmd ("oem boot") == PONG_ACT_BOOT);
  assert (!PongBootTable (&S, Whole ^ 1, &T, R));                        // RAM changed after receive
  assert (PongBootTable (&S, PongCrc32 (0, Image, sizeof (Image)), &T, R));
  assert (PongResidentValid (&T) && T.ImageBytes == sizeof (Image) && T.ImageOffset == PONG_IMAGE_OFFSET &&
          T.WindowBase == 0x840200000ULL && T.WindowBytes == 0x1C0000000ULL + PONG_WINDOW_SLACK && T.ImageCrc32 == Whole);

  // A new window drops the image; then boot is the window test.
  assert (cmd ("oem window 0x100000000") == PONG_ACT_WINDOW && !S.Started && S.Total == 0);
  S.XnuBytes = Arg;
  assert (cmd ("oem boot") == PONG_ACT_BOOT);
  assert (PongBootTable (&S, 0, &T, R) && T.ImageBytes == 0 && T.ImageOffset == 0 && T.XnuBytes == 0x100000000ULL);
}

static int setup (unsigned char Type, unsigned char Req, unsigned Value, unsigned Length, const unsigned char **D, int *Cfg) {
  unsigned char P[8] = { Type, Req, (unsigned char)Value, (unsigned char)(Value >> 8), 0, 0, (unsigned char)Length, (unsigned char)(Length >> 8) };
  return PongSetup (P, D, Cfg);
}

static void test_usb_setup (void) {
  const unsigned char *D;
  int Cfg = 0;
  assert (setup (0x80, 6, 0x100, 64, &D, &Cfg) == 18 && D[8] == 0xd1 && D[9] == 0x18 && D[10] == 0x0d && D[11] == 0xd0);
  assert (D[2] == 0x00 && D[3] == 0x02 && D[7] == 64);                        // USB 2.00 (no BOS), EP0 64 bytes
  assert (setup (0x80, 6, 0x100, 8, &D, &Cfg) == 8);                         // first read of a new device
  assert (setup (0x80, 6, 0x200, 9, &D, &Cfg) == 9 && D[2] == sizeof (mPongCfgDesc) && D[3] == 0);
  assert (setup (0x80, 6, 0x200, 0xffff, &D, &Cfg) == 32);
  assert (D[9 + 4] == 2 && D[18 + 2] == PONG_EP_IN && D[18 + 4] == 0x00 && D[18 + 5] == 0x02);  // two 512-byte bulk EPs
  assert (D[25 + 2] == PONG_EP_OUT && D[25 + 3] == 2 && D[25 + 5] == 0x02);
  assert (setup (0x80, 6, 0x201, 255, &D, &Cfg) == -1);                      // one configuration only
  assert (setup (0x80, 6, 0x302, 255, &D, &Cfg) == 20 && D[2] == 'p' && D[18] == 'e');
  assert (setup (0x80, 6, 0x300, 255, &D, &Cfg) == 4 && D[2] == 0x09);
  assert (setup (0x80, 6, 0x305, 255, &D, &Cfg) == -1 && setup (0x80, 6, 0x3ee, 255, &D, &Cfg) == -1);
  assert (setup (0x80, 6, 0x600, 10, &D, &Cfg) == 10 && D[1] == 6);
  assert (setup (0x80, 6, 0xf00, 5, &D, &Cfg) == -1);                        // BOS: stall
  assert (setup (0x80, 0, 0, 2, &D, &Cfg) == 2 && D[0] == 0 && D[1] == 0);   // GET_STATUS
  assert (setup (0x00, 9, 1, 0, &D, &Cfg) == 0 && Cfg == 1);
  assert (setup (0x00, 9, 0, 0, &D, &Cfg) == 0 && Cfg == 0);
  assert (setup (0x01, 11, 0, 0, &D, &Cfg) == 0 && setup (0x02, 1, 0, 0, &D, &Cfg) == 0);  // SET_INTERFACE, CLEAR_FEATURE
  assert (setup (0xc0, 0x20, 0, 16, &D, &Cfg) == -1 && setup (0x41, 0, 0, 0, &D, &Cfg) == -1);  // vendor/class
  assert (setup (0x00, 7, 0x100, 18, &D, &Cfg) == -1);                       // SET_DESCRIPTOR
}

int main (void) {
  test_crc ();
  test_window ();
  test_table ();
  test_hex ();
  test_session ();
  test_usb_setup ();
  puts ("test_core: PASS");
  return 0;
}
