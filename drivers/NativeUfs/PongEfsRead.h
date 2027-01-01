// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads the modem's four data partitions into RAM, for a modem the owner has asked to start (boot-arg pong_modem=5 and up).
// READ ONLY, FOR GOOD: these hold the IMEI and the radio calibration, and a write to them cannot be undone. The one command built here is
// READ(10) on their LUN with data flowing to the host; the shared command path refuses every other LUN than 0, writes included, and must
// stay that way (tests/test_pong_efs_read.py). Nothing from them may be logged, hashed, sent or stored.
enum : uint32_t { kEfsLun = 5, kEfsLunBlocks = 8192, kEfsCount = 4 };  // sdf, 8192 blocks of 4 KiB: work/runs/storage-1/dmesg.txt
struct EfsPart { const char *name; uint32_t blocks; };
// Their sizes on this phone, in 4 KiB blocks (Android's blockdev --getsize64, 2026-12-25). 0 would refuse the read.
static const EfsPart kEfsParts[kEfsCount] = {{"modemst1", 768}, {"modemst2", 768}, {"fsg", 768}, {"fsc", 32}};

static bool efsRead (uint32_t lba, uint32_t blocks, uint8_t *to)
{
  if (!blocks || blocks > kEfsLunBlocks || lba > kEfsLunBlocks - blocks) return false;
  while (blocks) {
    const uint32_t n = blocks < kDataMax / 4096 ? blocks : kDataMax / 4096, bytes = n * 4096;
    bool done = false;
    // A LUN's first command may only report that it was reset.
    for (unsigned attempt = 0; attempt < 4 && !done; ++attempt) {
      hostLock ();
      if (!gHost.ready || !hostClearUcd ()) { hostUnlock (); return false; }
      uint8_t *ucd = gHost.virt + kUcdOffset;
      ucd[0] = 0x01; ucd[1] = 0x40; ucd[2] = kEfsLun;  // COMMAND UPIU, data to the host
      putBe32 (ucd + 12, bytes);
      ucd[16] = 0x28;                                  // READ(10)
      putBe32 (ucd + 18, lba);
      ucd[24] = static_cast<uint8_t> (n);
      uint32_t ocs = 15;
      if (hostSubmit (2, bytes, 1000000, &ocs) == kIOReturnSuccess && hostResponseHeader (0x21, kEfsLun, 0) == kIOReturnSuccess) {
        const uint8_t *rsp = ucd + kRspOffset;
        done = !rsp[6] && !rsp[7] && !(rsp[1] & 0x60) && !loadBe32 (rsp + 12);
        if (done) memcpy (to, gHost.virt + kDataOffset, bytes);
      }
      if (!gHost.poisoned) {                           // no copy stays in the shared buffer
        bzero (gHost.virt + kDataOffset, bytes);
        cacheCivac (gHost.virt + kDataOffset, bytes);
      }
      hostUnlock ();
    }
    if (!done) return false;
    lba += n; blocks -= n; to += bytes;
  }
  return true;
}

// The first block of each part, found by name. `gpt`: 6 blocks of room. nullptr, or why not.
static const char *efsFind (const EfsPart parts[kEfsCount], uint8_t *gpt, uint32_t first[kEfsCount])
{
  uint8_t *entries = gpt + 4096;
  if (!efsRead (1, 1, gpt)) return "partition table not read";
  const uint32_t header = le32 (gpt + 12), count = le32 (gpt + 80);
  const uint64_t at = le64 (gpt + 72), low = le64 (gpt + 40), high = le64 (gpt + 48);
  if (memcmp (gpt, "EFI PART", 8) || header < 92 || header > 4096 || le64 (gpt + 24) != 1 || rootCrc32 (gpt, header, true) != le32 (gpt + 16) ||
      le32 (gpt + 84) != 128 || !count || count > 128 || at < 2 || at > 64 || low < at + (count * 128 + 4095) / 4096 || high < low || high >= kEfsLunBlocks)
    return "partition table not as expected";
  if (!efsRead (uint32_t (at), (count * 128 + 4095) / 4096, entries)) return "partition entries not read";
  if (rootCrc32 (entries, count * 128) != le32 (gpt + 88)) return "partition entries CRC";
  for (unsigned p = 0; p < kEfsCount; ++p) {
    unsigned found = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t *e = entries + i * 128;
      const size_t name = strlen (parts[p].name) + 1;
      bool same = rootEntryUsed (e);
      for (size_t c = 0; same && c < name; ++c) same = e[56 + 2 * c] == uint8_t (parts[p].name[c]) && !e[57 + 2 * c];
      if (!same) continue;
      const uint64_t begin = le64 (e + 32), end = le64 (e + 40);
      if (begin < low || end < begin || end > high) return "partition bounds";
      if (!parts[p].blocks) return "partition size not recorded (PongEfsRead.h)";
      if (end - begin + 1 != parts[p].blocks) return "partition size differs from the recorded one";
      first[p] = uint32_t (begin);
      ++found;
    }
    if (found != 1) return "partition missing or twice";
  }
  return nullptr;
}

static const char *efsCopy (const EfsPart parts[kEfsCount], uint8_t *copy[kEfsCount], uint32_t bytes[kEfsCount])
{
  uint32_t first[kEfsCount] = {};
  uint8_t *gpt = static_cast<uint8_t *> (IOMallocData (6 * 4096));
  const char *why = gpt ? efsFind (parts, gpt, first) : "no memory";
  if (gpt) IOFreeData (gpt, 6 * 4096);
  for (unsigned p = 0; p < kEfsCount && !why; ++p) {
    bytes[p] = parts[p].blocks * 4096;
    copy[p] = static_cast<uint8_t *> (IOMallocData (bytes[p]));
    if (!copy[p]) why = "no memory";
    else if (!efsRead (first[p], parts[p].blocks, copy[p])) why = "partition not read";
  }
  for (unsigned p = 0; p < kEfsCount && why; ++p)
    if (copy[p]) { bzero (copy[p], bytes[p]); IOFreeData (copy[p], bytes[p]); copy[p] = nullptr; }
  return why;
}
