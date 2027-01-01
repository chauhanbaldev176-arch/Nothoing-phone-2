// SPDX-License-Identifier: BSD-2-Clause-Patent
// Several reads and writes at once (boot option pong_ufs, bit 1). Included inside the transport namespace after
// RootCommands.h, which keeps request slot 0 for everything that must run alone; tests/test_pong_ufs_queue.py runs
// this against a simulated controller.
// Rules: a request list line (64 bytes) holds two slots, so only even slots are used and no cache clean can undo what
// the controller wrote for a neighbour. gHost.lock guards every field below except the memory of a slot that is
// Filling or Reaping, which belongs to one thread.
enum : uint32_t {kQueueSlots = 12, kQueueSlotBytes = 4096 + kDataMax, kQueueBytes = kQueueSlots * kQueueSlotBytes};
enum : uint32_t {kQueueTries = 5, kQueuePollUs = 20, kQueueStuckUs = 1000};
struct UfsRequest {
  IOMemoryDescriptor *buffer;
  IOStorageCompletion completion;   // no action: a thread waits for `finished`
  uint64_t bytes;
  UfsRequest *next;
  uint32_t pending;                 // commands on their way, plus one while they are still being made
  IOReturn result;
  bool finished;
};
struct UfsSlot {
  enum State : uint8_t {Free, Filling, Issued, Again, Reaping} state;
  uint8_t tries;
  bool write, fua;
  uint32_t bytes;                   // 0: SYNCHRONIZE CACHE
  uint8_t *virt;                    // 4 KiB of command, response and PRDT, then the data
  uint64_t phys, lba, offset;
  uint64_t started, deadline;       // Again: when to send it again
  UfsRequest *request;
};
static struct {
  UfsSlot slot[kQueueSlots];
  UfsRequest *done;
  IOBufferMemoryDescriptor *dma;
  thread_t thread;
  uint32_t busy, writes, issued;    // slots not Free; those that write; those the controller has or gets again
  uint32_t alone, flushing;         // threads that want the controller for themselves; flushes under way
  uint32_t peak, notes;
  uint64_t commands, bytes, ticks, nextNote;
  bool on, cached, reported;
} gQueue;

static uint32_t slotTag(const UfsSlot *slot) {return 2 + 2 * uint32_t(slot - gQueue.slot);}
static uint8_t *slotUtrd(const UfsSlot *slot) {return gHost.virt + slotTag(slot) * 32;}

static void requestDrop(UfsRequest *request, IOReturn result) {
  if (result != kIOReturnSuccess && request->result == kIOReturnSuccess) request->result = result;
  if (--request->pending) return;
  if (request->completion.action) {
    request->next = gQueue.done;
    gQueue.done = request;
    IOLockWakeup(gHost.lock, &gQueue.issued, false);
  } else {
    request->finished = true;
    IOLockWakeup(gHost.lock, &gQueue, false);
  }
}
static void slotRelease(UfsSlot *slot, IOReturn result) {
  UfsRequest *request = slot->request;
  if (slot->state == UfsSlot::Issued || slot->state == UfsSlot::Again) --gQueue.issued;
  slot->state = UfsSlot::Free;
  slot->request = nullptr;
  --gQueue.busy;
  gQueue.writes -= slot->write;
  requestDrop(request, result);
  IOLockWakeup(gHost.lock, &gQueue, false);
}
// The controller can no longer be trusted: as in RootCommands.h there is no reset or retry, and its memory is never
// used again (a poisoned host hands out no slot).
static void queueBroken(void) {
  gHost.poisoned = true;
  gHost.ready = false;
  recordTransport(kIOReturnIOError, 15);
  for (auto &slot : gQueue.slot)
    if (slot.state == UfsSlot::Issued || slot.state == UfsSlot::Again) slotRelease(&slot, kIOReturnIOError);
  IOLockWakeup(gHost.lock, &gQueue, false);
  IOLockWakeup(gHost.lock, &gQueue.issued, false);
}
static UfsSlot *queueTake(UfsRequest *request, uint64_t lba, uint32_t bytes, bool write) {
  if (gHost.poisoned || gQueue.alone || (write && gQueue.flushing)) return nullptr;
  for (auto &slot : gQueue.slot) {
    if (slot.state != UfsSlot::Free) continue;
    slot.state = UfsSlot::Filling;
    slot.tries = 0;
    slot.write = write; slot.fua = false;
    slot.bytes = bytes; slot.lba = lba; slot.offset = 0;
    slot.request = request;
    ++request->pending;
    gQueue.writes += write;
    if (++gQueue.busy > gQueue.peak) gQueue.peak = gQueue.busy;
    return &slot;
  }
  return nullptr;
}
static void slotCommand(UfsSlot *slot) {
  uint8_t *ucd = slot->virt;
  bzero(ucd, kPrdtOffset + 16);
  const uint32_t lba = uint32_t(slot->lba), blocks = slot->bytes / 4096;
  ucd[0] = 0x01;
  ucd[1] = !slot->bytes ? 0 : slot->write ? 0x20 : 0x40;
  ucd[3] = uint8_t(slotTag(slot));
  putBe32(ucd + 12, slot->bytes);
  ucd[16] = !slot->bytes ? 0x35 : slot->write ? 0x2a : 0x28;
  if (slot->bytes) {
    if (slot->write && slot->fua) ucd[17] = 0x08;
    putBe32(ucd + 18, lba);
    ucd[23] = uint8_t(blocks >> 8); ucd[24] = uint8_t(blocks);
    uint32_t *prd = reinterpret_cast<uint32_t *>(ucd + kPrdtOffset);
    prd[0] = uint32_t(slot->phys + 4096); prd[1] = uint32_t((slot->phys + 4096) >> 32);
    prd[3] = slot->bytes - 1;
    cacheCivac(slot->virt + 4096, slot->bytes);
  }
  cacheCivac(ucd, kPrdtOffset + 16);
  uint32_t *utrd = reinterpret_cast<uint32_t *>(slotUtrd(slot));
  utrd[0] = 0x10000000U | ((!slot->bytes ? 0U : slot->write ? 1U : 2U) << 25);
  utrd[1] = 0; utrd[2] = 0x0f; utrd[3] = 0;
  utrd[4] = uint32_t(slot->phys); utrd[5] = uint32_t(slot->phys >> 32);
  utrd[6] = (512U >> 2) | ((kRspOffset >> 2) << 16);
  utrd[7] = (slot->bytes ? 1U : 0U) | ((kPrdtOffset >> 2) << 16);
  cacheCivac(utrd, 64);
}
static void slotSend(UfsSlot *slot) {
  const uint32_t bit = 1U << slotTag(slot);
  slot->state = UfsSlot::Issued;
  if (!gQueue.issued++) IOLockWakeup(gHost.lock, &gQueue.issued, false);
  if (gHost.poisoned) {slotRelease(slot, kIOReturnNotReady); return;}
  if ((read32(gHost.hc, 0x58) & bit) || (read32(gHost.hc, 0x20) & kUfsFatalStatus)) {queueBroken(); return;}
  slot->started = mach_absolute_time();
  // A flash device may stop for seconds to clean up; giving up ends storage until the next start.
  clock_interval_to_deadline(10, kSecondScale, &slot->deadline);
  hostWrite(0x58, bit);
}
enum class UfsSlotEnd {Done, Again, Failed, Broken};
// The controller is done with this slot. Called without the lock.
static UfsSlotEnd slotFinish(UfsSlot *slot, uint32_t ocs) {
  const uint8_t *rsp = slot->virt + kRspOffset;
  cacheInvalidate(rsp, 512);
  const uint32_t length = (uint32_t(rsp[10]) << 8) | rsp[11];
  if (ocs || rsp[0] != 0x21 || rsp[2] || rsp[3] != slotTag(slot) || rsp[8] || length > 512 - 32) return UfsSlotEnd::Broken;
  if (rsp[6] || rsp[7]) {
    if (gQueue.notes < 32) {
      ++gQueue.notes;
      IOLog("DITING_UFS: command %02x lba=%llx bytes=%u status=%02x%02x sense=%02x/%02x/%02x try=%u\n", slot->virt[16], slot->lba,
            slot->bytes, rsp[6], rsp[7], rsp[34 + 2] & 15, rsp[34 + 12], rsp[34 + 13], slot->tries);
    }
    return ++slot->tries < kQueueTries ? UfsSlotEnd::Again : UfsSlotEnd::Failed;
  }
  if ((rsp[1] & 0x60) || loadBe32(rsp + 12)) return UfsSlotEnd::Broken;
  if (slot->bytes && !slot->write) {
    cacheInvalidate(slot->virt + 4096, slot->bytes);
    if (slot->request->buffer &&
        slot->request->buffer->writeBytes(slot->offset, slot->virt + 4096, slot->bytes) != slot->bytes) return UfsSlotEnd::Failed;
  }
  return UfsSlotEnd::Done;
}
// Takes what the controller has finished. Any thread may call it: a slot has one owner while the lock is dropped.
static void queueReap(void) {
  if (gHost.poisoned || !gQueue.issued) return;
  uint32_t doorbell = read32(gHost.hc, 0x58);
  const uint32_t status = read32(gHost.hc, 0x20);
  const uint64_t now = mach_absolute_time();
  if (status & kUfsFatalStatus) {queueBroken(); return;}
  for (auto &slot : gQueue.slot) {
    if (gHost.poisoned) return;
    if (slot.state == UfsSlot::Again && now >= slot.deadline) {
      slot.state = UfsSlot::Filling;
      --gQueue.issued;
      slotCommand(&slot);
      slotSend(&slot);
      continue;
    }
    if (slot.state != UfsSlot::Issued) continue;
    uint32_t ocs = 15;
    if (!(doorbell & (1U << slotTag(&slot)))) {
      cacheInvalidate(slotUtrd(&slot), 64);
      ocs = *reinterpret_cast<volatile uint32_t *>(slotUtrd(&slot) + 8) & 0xff;   // 15: not taken yet
    }
    if (ocs == 15) {
      if (now >= slot.deadline) {queueBroken(); return;}
      continue;
    }
    slot.state = UfsSlot::Reaping;
    --gQueue.issued;
    IOLockUnlock(gHost.lock);
    const UfsSlotEnd end = slotFinish(&slot, ocs);
    IOLockLock(gHost.lock);
    doorbell = read32(gHost.hc, 0x58);   // slots were given out again meanwhile
    if (end == UfsSlotEnd::Again && !gHost.poisoned) {
      slot.state = UfsSlot::Again;
      ++gQueue.issued;
      clock_interval_to_deadline(2U << slot.tries, kMillisecondScale, &slot.deadline);
      continue;
    }
    ++gQueue.commands;
    gQueue.bytes += slot.bytes;
    gQueue.ticks += mach_absolute_time() - slot.started;
    slotRelease(&slot, end == UfsSlotEnd::Done ? kIOReturnSuccess : kIOReturnIOError);
    if (end == UfsSlotEnd::Broken) {queueBroken(); return;}
  }
}
// The lock is held; the caller checks its condition again afterwards. A completion may itself start I/O or need a lock
// whose owner waits here, so a waiter that sees nothing happen collects finished commands itself.
static void queueWait(void) {
  uint64_t until;
  clock_interval_to_deadline(IOThreadSelf() == gQueue.thread ? kQueuePollUs : kQueueStuckUs, kMicrosecondScale, &until);
  if (IOLockSleepDeadline(gHost.lock, &gQueue, until, THREAD_UNINT) == THREAD_TIMED_OUT) queueReap();
}
static void queueThread(void *, wait_result_t) {
  IOLockLock(gHost.lock);
  for (;;) {
    if (UfsRequest *request = gQueue.done) {
      gQueue.done = nullptr;
      IOLockUnlock(gHost.lock);
      while (request) {
        UfsRequest *next = request->next;
        const IOStorageCompletion completion = request->completion;
        const IOReturn result = request->result;
        const uint64_t bytes = result == kIOReturnSuccess ? request->bytes : 0;
        IOFreeType(request, UfsRequest);
        completion.action(completion.target, completion.parameter, result, bytes);
        request = next;
      }
      IOLockLock(gHost.lock);
      continue;
    }
    if (gHost.poisoned && !gQueue.reported) {
      gQueue.reported = true;
      IOLockUnlock(gHost.lock);
      transportFailure("queued command failed");
      IOLockLock(gHost.lock);
      continue;
    }
    if (gQueue.commands >= gQueue.nextNote) {   // 1024, 2048, 4096...: few lines for a whole day
      gQueue.nextNote = gQueue.nextNote ? gQueue.nextNote * 2 : 1024;
      uint64_t ns = 0;
      absolutetime_to_nanoseconds(gQueue.ticks, &ns);
      const uint64_t commands = gQueue.commands, bytes = gQueue.bytes;
      const uint32_t peak = gQueue.peak;
      IOLockUnlock(gHost.lock);
      if (commands) IOLog("DITING_UFS: queue commands=%llu MiB=%llu mean-us=%llu peak=%u\n", commands, bytes >> 20, ns / 1000 / commands, peak);
      IOLockLock(gHost.lock);
      continue;
    }
    if (!gQueue.issued) {IOLockSleep(gHost.lock, &gQueue.issued, THREAD_UNINT); continue;}
    queueReap();
    if (gQueue.done || !gQueue.issued) continue;
    uint64_t until;
    clock_interval_to_deadline(kQueuePollUs, kMicrosecondScale, &until);
    IOLockSleepDeadline(gHost.lock, &gQueue.done, until, THREAD_UNINT);
  }
}

// For commands on slot 0, which need an idle controller. Without the queue this is just the lock.
static void hostLock(void) {
  IOLockLock(gHost.lock);
  if (!gQueue.on) return;
  ++gQueue.alone;
  while (gQueue.busy && !gHost.poisoned) queueWait();
}
static void hostUnlock(void) {
  if (gQueue.on) {
    --gQueue.alone;
    IOLockWakeup(gHost.lock, &gQueue, false);
  }
  IOLockUnlock(gHost.lock);
}

// Whole 4 KiB blocks of one window. The completion always runs later, on the queue's thread.
static IOReturn queueReadWrite(const RootDiskWindow &window, IOMemoryDescriptor *buffer, uint64_t at, uint64_t bytes,
                               bool write, bool fua, const IOStorageCompletion &completion) {
  UfsRequest *request = IOMallocType(UfsRequest);
  if (!request) return kIOReturnNoMemory;
  request->buffer = buffer;
  request->completion = completion;
  request->bytes = bytes;
  request->next = nullptr;
  request->pending = 1;
  request->result = kIOReturnSuccess;
  request->finished = false;
  IOReturn result = kIOReturnSuccess;
  for (uint64_t done = 0; done < bytes && result == kIOReturnSuccess;) {
    uint64_t run = 0;
    const uint64_t absolute = window.locate(at + done, &run);
    uint64_t take = bytes - done;
    if (take > run) take = run;
    if (take > kDataMax) take = kDataMax;
    const uint64_t lba = absolute / 4096;
    // locate() ends a run where the piece of our file ends: nothing beyond it is ever written.
    if (!take || ((absolute | take) & 4095) || lba > 0xffffffffULL || lba + take / 4096 > gHost.blocks) {
      result = kIOReturnBadArgument;
      break;
    }
    UfsSlot *slot = nullptr;
    IOLockLock(gHost.lock);
    while (!gHost.poisoned && request->result == kIOReturnSuccess &&
           !(slot = queueTake(request, lba, uint32_t(take), write))) queueWait();
    result = slot ? kIOReturnSuccess : gHost.poisoned ? kIOReturnNotReady : request->result;
    IOLockUnlock(gHost.lock);
    if (!slot) break;
    slot->offset = done;
    slot->fua = fua;
    if (write && buffer->readBytes(done, slot->virt + 4096, take) != take) result = kIOReturnUnderrun;
    else slotCommand(slot);
    IOLockLock(gHost.lock);
    if (result == kIOReturnSuccess) slotSend(slot);
    else slotRelease(slot, result);
    IOLockUnlock(gHost.lock);
    done += take;
  }
  IOLockLock(gHost.lock);
  requestDrop(request, result);
  IOLockUnlock(gHost.lock);
  return kIOReturnSuccess;
}

// Writes that ended before this call are on flash when it returns: the ones still running are waited for, later ones
// wait. Reads go on.
static IOReturn queueSync(void) {
  UfsRequest request = {};
  UfsSlot *slot = nullptr;
  IOLockLock(gHost.lock);
  ++gQueue.flushing;
  while (!gHost.poisoned && (gQueue.writes || !(slot = queueTake(&request, 0, 0, false)))) queueWait();
  if (slot) {
    slotCommand(slot);
    slotSend(slot);
    while (!request.finished) queueWait();
  }
  --gQueue.flushing;
  IOLockWakeup(gHost.lock, &gQueue, false);
  IOLockUnlock(gHost.lock);
  return slot ? request.result : kIOReturnNotReady;
}

// Every slot reads the same block and must return what slot 0 read; only then does the queue get real work.
static bool queueStart(uint64_t lba) {
  if ((gRootDiagnostic.cap & 31) < 2 * kQueueSlots || lba >= gHost.blocks) return false;
  uint8_t *expected = static_cast<uint8_t *>(IOMallocData(4096));
  if (!expected) return false;
  bool good = hostRead4k(0, lba, 1, expected) == kIOReturnSuccess;
  if (good) {
    gQueue.dma = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
      IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone), kQueueBytes, 4096);
    IOByteCount contiguous = 0;
    uint8_t *virt = gQueue.dma ? static_cast<uint8_t *>(gQueue.dma->getBytesNoCopy()) : nullptr;
    const uint64_t phys = virt ? gQueue.dma->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone) : 0;
    good = phys && !(phys & 4095) && contiguous >= kQueueBytes &&
        ((gRootDiagnostic.cap & 0x01000000) || phys + kQueueBytes <= 0x100000000ULL);
    if (good) {
      bzero(virt, kQueueBytes);
      cacheCivac(virt, kQueueBytes);
      for (uint32_t i = 0; i < kQueueSlots; ++i) {
        gQueue.slot[i].virt = virt + i * kQueueSlotBytes;
        gQueue.slot[i].phys = phys + i * kQueueSlotBytes;
      }
      good = kernel_thread_start(queueThread, nullptr, &gQueue.thread) == KERN_SUCCESS;
    }
  }
  if (good) {
    UfsRequest request = {};
    request.pending = 1;
    IOLockLock(gHost.lock);
    for (uint32_t i = 0; i < kQueueSlots; ++i) {
      UfsSlot *slot = queueTake(&request, lba, 4096, false);
      if (!slot) break;
      slotCommand(slot);
      slotSend(slot);
    }
    requestDrop(&request, kIOReturnSuccess);
    while (!request.finished) queueWait();
    IOLockUnlock(gHost.lock);
    good = request.result == kIOReturnSuccess && gHost.ready && gQueue.commands == kQueueSlots;
    for (auto &slot : gQueue.slot) good = good && !memcmp(slot.virt + 4096, expected, 4096);
  }
  IOFreeData(expected, 4096);
  gQueue.on = good;
  return good;
}
