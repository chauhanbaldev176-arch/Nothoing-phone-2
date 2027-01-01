#!/usr/bin/env python3
"""The in-place source edits diting's firmware CI job makes (.github/workflows/package.yml), idempotent.

1. Mu's DxeMain.inf never links AdvancedLoggerLib, so the DXE log buffer is never created.
2. AdvancedLoggerLib (Dxe) latched a failed first LocateProtocol for the driver's lifetime.
3. DarwinBoot's three status Print() lines are mirrored to DEBUG_ERROR so they reach the log buffer.
4. BootShim starts the retained log record (pongPkg RamLogSerialPortLib) with its first instructions.
5. SEC logs its steps, and ConSplitter mirrors every console string to DEBUG_ERROR, so Print() from any image is logged.
6. The XBL code scan reads 8 bytes at a time: stop before the region's end (pong has an unmapped gap after ramoops,
   so SEC faulted: the black screen of the first test) and scan only "FD Reserved", as the public pong port does.
Usage: apply-source-edits.py <uefi-mondrian checkout>
"""
import sys
from pathlib import Path


def newline(data):
    return b"\r\n" if b"\r\n" in data else b"\n"


def dxe_main(root):
    path = root / "Mu_Basecore/MdeModulePkg/Core/Dxe/DxeMain.inf"
    data = path.read_bytes()
    if b"AdvancedLoggerLib" in data:
        return "DxeMain AdvancedLoggerLib already present"
    nl = newline(data)
    marker = b"[Guids]" + nl
    assert marker in data, "DxeMain.inf has no [Guids] section"
    add = b"  AdvancedLoggerLib         ## UniXNU: create the DXE Advanced Logger buffer" + nl
    path.write_bytes(data.replace(marker, add + nl + marker, 1))
    return "DxeMain AdvancedLoggerLib inserted"


def logger_latch(root):
    path = root / "Common/Mu/AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.c"
    data = path.read_bytes()
    nl = newline(data)
    old = b"  if (!mInitialized) {" + nl + b"    mInitialized = TRUE;" + nl
    if old not in data:
        if b"} else {" + nl + b"        mInitialized = TRUE;" in data:
            return "logger latch already retried"
        raise SystemExit("AdvancedLoggerLib.c latch site not found")
    data = data.replace(old, b"  if (!mInitialized) {" + nl, 1)
    needle = b"        Status = EFI_NOT_FOUND;" + nl + b"      }" + nl + b"    }" + nl
    insert = (b"        Status = EFI_NOT_FOUND;" + nl + b"      } else {" + nl
              + b"        mInitialized = TRUE;" + nl + b"      }" + nl + b"    }" + nl)
    if needle not in data:
        raise SystemExit("AdvancedLoggerLib.c signature check not found")
    path.write_bytes(data.replace(needle, insert, 1))
    return "logger locate retries until the protocol exists"


def darwinboot_mirrors(root):
    path = root / "Platforms/Xiaomi/DarwinBootPkg/Driver/DarwinBoot.c"
    text = path.read_bytes()
    nl = newline(text)
    prints = [
        b'Print (L"DARWINBOOT: unsupported inputs or exception level; firmware retained\\n");',
        b'Print (L"DARWINBOOT: inputs validated; exiting boot services\\n");',
        b'Print (L"DARWINBOOT: boot refused: %r; firmware retained\\n", Status);',
    ]
    for line in prints:
        if line not in text:
            raise SystemExit("missing DarwinBoot line: " + line.decode())
        debug = b"DEBUG ((DEBUG_ERROR, " + line[len(b"Print (L"):-2] + b"));"
        if debug not in text:
            text = text.replace(line, debug + nl + line, 1)
    path.write_bytes(text)
    return "DarwinBoot Print lines mirrored to DEBUG_ERROR"


def boot_shim(root):
    path = root / "BootShim/BootShim.S"
    text = path.read_text()
    if "0x85400000" in text:
        return "BootShim log record already present"
    marker = "_Start:\n"
    assert text.count(marker) == 1, "BootShim.S has no single _Start"
    # MMU off: plain stores. x0 (the FDT) and x1 (the payload) stay untouched.
    path.write_text(text.replace(marker, marker + """  mov   x9, #0x85400000        /* ramoops console zone: sig, start, size, data */
  dc    civac, x9
  dsb   sy
  movz  w10, #0x4244           /* no ldr =const: its literal pool would land between _Payload and the FD */
  movk  w10, #0x4347, lsl #16
  stp   w10, wzr, [x9]
  movz  w11, #0x4853           /* "SHIM" */
  movk  w11, #0x4D49, lsl #16
  mov   w12, #5
  stp   w12, w11, [x9, #8]
  mov   w12, #10
  strb  w12, [x9, #16]
  dc    cvac, x9
  dsb   sy
""", 1))
    return "BootShim starts the retained log"


def sec_steps(root):
    path = root / "Silicon/Silicium/SiliciumPkg/Sec/Sec.c"
    text = path.read_bytes()
    if b"PONG SEC" in text:
        return "SEC steps already logged"
    nl = newline(text)
    for marker, step in ((b"  // Initialize Memory" + nl, b"entered, x0 0x%lx EL%d"), (b"  // Build CPU HOB" + nl, b"memory map and MMU on"),
                         (b"  // Decompress all FVs" + nl, b"decompressing"), (b"  // Load DXE Core" + nl, b"loading DXE core")):
        assert text.count(marker) == 1, "Sec.c: " + marker.decode()
        args = b", gSecEntryArg0, (INT32)(ArmReadCurrentEL () >> 2)" if b"%" in step else b""
        text = text.replace(marker, b'  DEBUG ((DEBUG_ERROR, "PONG SEC: ' + step + b'\\n"' + args + b"));" + nl + marker, 1)
    path.write_bytes(text)
    return "SEC steps logged"


def console_mirror(root):
    path = root / "Mu_Basecore/MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitter.c"
    text = path.read_bytes()
    if b"pong: console mirror" in text:
        return "console mirror already present"
    nl = newline(text)
    start = text.index(nl + b"ConSplitterTextOutOutputString (")
    marker = b"  This->SetAttribute (This, This->Mode->Attribute);" + nl
    at = text.index(marker, start)
    assert at - start < 700, "ConSplitterTextOutOutputString changed"
    line = b'  DEBUG ((DEBUG_ERROR, "%s", WString)); // pong: console mirror' + nl
    path.write_bytes(text[:at] + line + text[at:])
    return "console strings mirrored to DEBUG_ERROR"


def xbl_scan(root):
    path = root / "Silicon/Qualcomm/QcomPkg/Library/PlatformPeiLib/XblProtocols.c"
    text = path.read_bytes()
    nl = newline(text)
    old = b"Current < ReservedFd.Address + ReservedFd.Length;"
    if old not in text:
        assert b"Current + sizeof (UINT64) <= ReservedFd.Address" in text, "XblProtocols.c scan loop changed"
        return "XBL scan already bounded"
    lines = [l for l in text.split(nl) if not l.startswith(b'  LocateMemoryRegionByName ("ramoops", &ReservedFd);')]
    path.write_bytes(nl.join(lines).replace(old, b"Current + sizeof (UINT64) <= ReservedFd.Address + ReservedFd.Length;", 1))
    return "XBL scan bounded"


def main():
    root = Path(sys.argv[1])
    for edit in (dxe_main, logger_latch, darwinboot_mirrors, boot_shim, sec_steps, console_mirror, xbl_scan):
        print(edit(root))


if __name__ == "__main__":
    main()
