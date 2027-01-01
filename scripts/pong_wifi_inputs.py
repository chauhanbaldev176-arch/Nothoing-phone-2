#!/usr/bin/env python3
"""Write DitingWifiInputs.h from the committed pong board profile, so no build needs the phone's fdt.

tests/test_pong_wifi.py checks the profile against work/phone-facts/fdt.dtb when that file is there.
"""
import json
from pathlib import Path

from pong_wifi_power_contract import power_header

PROFILE = Path(__file__).resolve().parents[1] / 'configs/pong-wifi-sm8475.json'


def wifi_inputs_header(profile=None):
    profile = profile or json.loads(PROFILE.read_text())
    pcie = profile['pcie']
    domain = pcie['power_domain']
    gpio = pcie['gpio']
    # DitingWifiPlatform.cpp has these addresses and pins in its register code.
    if (profile['board'], profile['pci']['device'], profile['pci']['bar0']['base'], pcie['sid_map'][6],
            domain['control'], domain['collapse_vote'], domain['collapse_bit'],
            gpio['wlan-en-gpio'], gpio['qcom,xo-clk-gpio'], gpio['perst'], gpio['wake']) != (
            'pong', 0x1103, 0x60400000, 0x1c01, 0x17b004, 0x162128, 0, 80, 204, 94, 96):
        raise RuntimeError('Wi-Fi profile differs from the addresses in DitingWifiPlatform.cpp')
    header = ('struct DitingWifiPhyEntry {unsigned off,value,delay;};\n'
              'static constexpr DitingWifiPhyEntry kDitingWifiPhy[]={\n' +
              ''.join('{%d,%d,%d},\n' % tuple(e) for e in pcie['phy_sequence']) + '};\n')
    header += power_header(profile['power_sequence'])
    for name, value in (('CollapseVote', domain['collapse_vote'] - 0x100000),
                        ('CollapseMask', 1 << domain['collapse_bit']),
                        ('PhyStatus', pcie['phy_status_offset']),
                        ('PhyStatusMask', 1 << pcie['phy_status_bit']),
                        ('PhyPowerDown', pcie['phy_power_down_offset']),
                        ('AuxMhz', pcie['aux_clock_mhz']),
                        ('EpLatencyMs', pcie['endpoint_latency_ms']),
                        ('TargetSpeed', pcie['target_link_speed']),
                        ('PerstDelayUs', pcie['perst_delay_us'])):
        header += 'static constexpr unsigned kDitingPcie%s=%du;\n' % (name, value)
    return header
