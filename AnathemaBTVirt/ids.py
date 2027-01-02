#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Makes Info.plist: our device, and the real adapters' personalities out of ../AnathemaBTFirmware/ids.py with a higher score."""
import importlib.util, os, plistlib
here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('ids', os.path.join(here, '../AnathemaBTFirmware/ids.py'))
ids = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ids)
ID, VERSION = 'net.summyt.anathema.btvirt', '0.2.1'
d = ids.plist()
rows = {'Real ' + k: {**v, 'CFBundleIdentifier': ID, 'IOClass': 'AnathemaBTVReal', 'IOProbeScore': 300000} for k, v in d['IOKitPersonalities'].items()}
rows['AnathemaBTVirt'] = {'CFBundleIdentifier': ID, 'IOClass': 'AnathemaBTVirt', 'IOMatchCategory': 'AnathemaBTVirt', 'IOProviderClass': 'IOResources', 'IOResourceMatch': 'IOKit'}
d.update(CFBundleIdentifier=ID, CFBundleExecutable='AnathemaBTVirt', CFBundleName='AnathemaBTVirt', CFBundleShortVersionString=VERSION, CFBundleVersion=VERSION, IOKitPersonalities=rows)
d['OSBundleLibraries']['com.apple.kpi.private'] = '9.0'
with open(os.path.join(here, 'Info.plist'), 'wb') as f:
    plistlib.dump(d, f)
