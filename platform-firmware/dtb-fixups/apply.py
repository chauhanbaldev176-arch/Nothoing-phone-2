#!/usr/bin/env python3
"""Bake the PCIe/Wi-Fi GPIO fixups (same TLMM pins on pong and diting) into a live device tree dump."""
import argparse
from pathlib import Path

PINS = (
    ('wlan-enable-gpios', 0x50),   # wlan-en-gpio, TLMM 80
    ('reset-gpios', 0x5e),         # perst-gpio, TLMM 94
    ('clkreq-gpios', 0x5f),        # pcie0_clkreqn mux, TLMM 95
    ('wake-gpios', 0x60),          # wake-gpio, TLMM 96
    ('xo-clk-gpios', 0xcc),        # CNSS qcom,xo-clk-gpio, TLMM 204
)


def tlmm_phandle(lines):
    # The live trees differ: diting's TLMM is phandle 0x3c, pong's (work/phone-facts/fdt.dts) is 0xa3.
    inside = False
    for line in lines:
        if line.strip() == 'pinctrl@f000000 {':
            inside = True
        elif inside and line.strip().startswith('phandle = <'):
            return line.strip()[len('phandle = <'):-2]
    raise SystemExit('no pinctrl@f000000 phandle in the input tree')
MEMORY = "\tmemory@80000000 {\n\t\tdevice_type = \"memory\";\n\t\treg = <0x00 0x80000000 0x03 0x00>;\n\t};\n\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    lines = args.input.read_text().split('\n')
    tlmm = tlmm_phandle(lines)
    PROPS = tuple(f'{name} = <{tlmm} {pin:#x} 0x00>;' for name, pin in PINS)
    out, patched = [], 0
    for line in lines:
        if any(line.strip() == prop for prop in PROPS):
            continue
        out.append(line)
        if line.strip() == 'compatible = "qcom,pci-msm";':
            out.extend('\t\t\t' + prop for prop in PROPS)
            patched += 1
    text = '\n'.join(out)
    if 'memory@80000000' not in text:
        text = text.replace('\tchosen {', MEMORY + '\tchosen {', 1)
    assert patched > 0, 'no qcom,pci-msm node in the input tree'
    args.output.write_text(text)
    print('pci-msm nodes patched:', patched)


if __name__ == '__main__':
    main()
