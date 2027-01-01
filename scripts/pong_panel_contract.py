"""Validate the pong DSI0 panel selected by the live DT and describe it to the kernel.

pong (Nothing Phone (2)) ships a Visionox NT37705 panel (msm_drm.panel_id=110000); some units
carry the Visionox RM692E5 instead. Both are 1080x2412 DSC command-mode panels with 120/90/60 Hz
timings. The ADT selection keeps the diting 24-byte ABI (DitingPanelPlans.h Selection). For the
NT37705 words the kernel has the vendor's own mode bytes, sent only with the boot option pong_hz;
the RM692E5 words resolve to Panel::Unknown and nothing is sent.
"""
import importlib.util
import os
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT = 1080, 2412
MODELS = {
    # node name: (panel IC, Nothing panel id or 0 when not recorded)
    'qcom,mdss_dsi_nt37705_visionox_amoled_120hz_cmd': (0x00037705, 110000),
    'qcom,mdss_dsi_rm692e5_visionox_amoled_120hz_cmd': (0x000692E5, 0),
}


def selection(nodes):
    chosen = nodes.get('/chosen', {}).get('bootargs', b'').rstrip(b'\0').decode('ascii')
    selectors = [arg.split('=', 1)[1].split(':', 1)[0] for arg in chosen.split()
                 if arg.startswith('msm_drm.dsi_display0=')]
    if len(selectors) != 1 or selectors[0] not in MODELS:
        raise ValueError('Require one pong DSI0 panel selection (nt37705 or rm692e5) in /chosen/bootargs')
    name = selectors[0]
    candidates = [props for path, props in nodes.items() if path.rsplit('/', 1)[-1] == name]
    if len(candidates) != 1:
        raise ValueError('Selected pong panel node is missing or ambiguous')
    panel = candidates[0]
    for key, value in {
        'qcom,mdss-dsi-panel-type': b'dsi_cmd_mode\0',
        'qcom,mdss-dsi-color-order': b'rgb_swap_rgb\0',
        'qcom,mdss-dsi-bpp': struct.pack('>I', 30),
        'qcom,dsi-ctrl-num': bytes(4),
        'qcom,dsi-phy-num': bytes(4),
        'qcom,mdss-dsi-stream': bytes(4),
        'qcom,mdss-dsi-virtual-channel-id': bytes(4),
    }.items():
        if panel.get(key) != value:
            raise ValueError('Selected pong panel violates the DSI0/RGB contract: ' + key)
    panel_path = next(path for path, props in nodes.items() if props is panel)
    prefix = panel_path + '/qcom,mdss-dsi-display-timings/timing@'
    timings = [props for path, props in nodes.items() if path.startswith(prefix)
               and '/' not in path[len(prefix):]]
    rates = []
    for timing in timings:
        if (timing.get('qcom,mdss-dsi-panel-width') != struct.pack('>I', WIDTH) or
                timing.get('qcom,mdss-dsi-panel-height') != struct.pack('>I', HEIGHT)):
            raise ValueError('Selected pong panel geometry differs from 1080x2412')
        rate = timing.get('qcom,mdss-dsi-panel-framerate', b'')
        if len(rate) != 4:
            raise ValueError('pong panel timing lacks its frame rate')
        rates.append(int.from_bytes(rate, 'big'))
    if sorted(rates) != [60, 90, 120]:
        raise ValueError('Require the three pong refresh timing nodes (60/90/120 Hz)')
    return dict(name=name, model=list(MODELS[name]), width=WIDTH, height=HEIGHT, rgb=1, version=1)


def adt_panel_properties(source=None):
    source = source or os.environ.get('PONG_LIVE_DTB') or os.environ.get('DITING_LIVE_DTB')
    if not source:
        return []
    spec = importlib.util.spec_from_file_location('pong_panel_fdt', ROOT / 'scripts/prepare-pong-wifi.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    selected = selection(module.fdt_nodes(Path(source).read_bytes()))
    return [('diting-dsi-panel', struct.pack('<6I', selected['version'], *selected['model'],
                                           selected['width'], selected['height'], selected['rgb']))]


if __name__ == '__main__':
    import sys
    print(adt_panel_properties(sys.argv[1] if len(sys.argv) > 1 else str(ROOT.parent / 'work/phone-facts/fdt.dtb')))
