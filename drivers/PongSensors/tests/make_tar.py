# SPDX-License-Identifier: BSD-2-Clause-Patent
# The archive test_pong_fastrpc.c expects.
import tarfile,io,sys
with tarfile.open(sys.argv[1],'w',format=tarfile.USTAR_FORMAT) as t:
    for n,d in sorted({'vendor/etc/sensors/a.json':b'{}','vendor/etc/sensors/config/x.json':b'x','vendor/etc/sensors/config/y.json':b'','vendor/etc/sensors/hals.conf':b'h','mnt/vendor/persist/sensors/registry/registry/big':bytes(i&255 for i in range(1500)),'mnt/vendor/persist/sensors/registry/registry/'+'l'*90:b'q'}.items()):
        i=tarfile.TarInfo(n); i.size=len(d); t.addfile(i,io.BytesIO(d))
