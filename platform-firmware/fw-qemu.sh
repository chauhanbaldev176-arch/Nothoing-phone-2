#!/bin/bash
# Boot a pong boot v4 image from BootShim's first instruction on QEMU virt (same RAM addresses, other devices) and print
# the retained log. ABL's part is played by a 3-instruction stub: x0 = an FDT whose /chosen has the ramdisk range.
# usage: fw-qemu.sh image workdir [seconds]. Use images built from out-qemu/ (build-fw.sh QEMU=1); a phone image stops at the GIC.
set -euo pipefail
I=$1 W=$2 N=${3:-20}; mkdir -p "$W"
python3 -I - "$I" "$W" <<'P'
import sys,zlib,struct
d=open(sys.argv[1],'rb').read(); w=sys.argv[2]
ks,rs=struct.unpack_from('<2I',d,8); pg=lambda n:(n+4095)&~4095
z=zlib.decompressobj(31); k=z.decompress(d[4096:4096+ks]); dtb=z.unused_data
open(w+'/kernel','wb').write(k); rd=d[4096+pg(ks):4096+pg(ks)+rs]; open(w+'/ramdisk','wb').write(rd)
if rs:
    # minimal overlay of /chosen: append the two properties by rebuilding the struct block's end
    s=b'linux,initrd-start\0linux,initrd-end\0'; st=0xA9000000; be=lambda *a:struct.pack('>%dI'%len(a),*a)
    body=be(1,0)+be(1)+b'chosen\0\0'+be(3,8,0)+struct.pack('>Q',st)+be(3,8,19)+struct.pack('>Q',st+rs)+be(2,2,9)
    off=56; t=off+len(body); fdt=be(0xd00dfeed,t+len(s),off,t,40,17,16,0,len(s),len(body))+struct.pack('>2Q',0,0)+body+s
    open(w+'/fdt','wb').write(fdt)
else: open(w+'/fdt','wb').write(b'\0'*8)
# ldr x0,[pc,#16]; ldr x1,[pc,#20]; br x1; nop; .quad fdt; .quad kernel
open(w+'/stub','wb').write(struct.pack('<4I2Q',0x58000080,0x580000a1,0xd61f0020,0xd503201f,0xA8F00000,0xA8000000))
P
rm -f "$W/log"
{ old= same=0   # stop when the log has not grown for QUIET*3 s (default 9), or after N s
  while [ $SECONDS -lt "$N" ] && [ $same -lt ${QUIET:-3} ]; do
    sleep 3; echo "pmemsave 0x85400000 0x100000 \"$W/log\""; sleep 0.3
    new=$(od -An -tu4 -j8 -N4 "$W/log" 2>/dev/null || true); [ "$new" = "$old" ] && [ "${new:-0}" -gt 20000 ] && same=$((same+1)) || same=0; old=$new
  done
  [ -z "${DUMP:-}" ] || { echo "pmemsave $DUMP \"$W/dump\""; sleep 1; }   # DUMP="physical-address bytes"
  rm -f "$W"/stack.*; echo stop; echo "info registers -a"; sleep 1   # each CPU's registers, then the memory its frame pointer names
  c=0; for fp in $(grep -aoE "X29=[0-9a-f]+" "$W/mon.txt" | cut -d= -f2); do   # 4 KiB pages: the stack may end at a guard page
    [ "$fp" = 0000000000000000 ] || for k in 0 1 2 3; do echo "memsave $(printf 0x%x $(((0x$fp&~0xfff)+k*4096))) 4096 \"$W/stack.$c.$k\""; done; c=$((c+1)); done
  [ -z "${INSPECT:-}" ] || { $INSPECT > "$W/inspect.txt" 2>&1 || true; }   # INSPECT: a command run while the CPUs are stopped (GDB=port)
  echo "info registers"; echo "pmemsave 0xb8000000 0x9f0000 \"$W/fb\""; sleep 1; echo quit; } |
 timeout $((N+25)) qemu-system-aarch64 -M virt,gic-version=3 -cpu cortex-a710 -smp 8 -m 40G -object memory-backend-ram,id=m,size=40G,reserve=off -machine memory-backend=m \
  ${GDB:+-gdb tcp:127.0.0.1:$GDB} -display none -serial null -monitor stdio -d guest_errors,int -D "$W/int.log" -device loader,file="$W/kernel",addr=0xa8000000,force-raw=on \
  -device loader,file="$W/ramdisk",addr=0xa9000000,force-raw=on -device loader,file="$W/fdt",addr=0xa8f00000,force-raw=on \
  -device loader,file="$W/stub",addr=0xa8e00000,force-raw=on -device loader,addr=0xa8e00000,cpu-num=0 > "$W/mon.txt" 2>&1 || true
grep -aE " PC=|rror" "$W/mon.txt" || true
python3 -I - "$W/log" <<'P'
import sys,struct
d=open(sys.argv[1],'rb').read();s,a,n=struct.unpack_from('<3I',d);print(f'sig {s:#x} start {a} size {n}');print(d[12:12+min(n,len(d)-12)].decode('latin1'))
P
