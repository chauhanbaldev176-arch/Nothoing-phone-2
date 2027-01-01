#!/usr/bin/env python3
"""Link actual QCA6490 ath11k PCI/MHI and Diting Darwin24 network/platform code.

Firmware is read from the user's local recovery extraction, embedded only in
ignored build output, never committed here. No images are hashed/read back.
"""
import argparse,json,os,struct,subprocess,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'scripts'))
import pong_paths
from pong_wifi_inputs import wifi_inputs_header
def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--tree',type=Path,required=True)
 p.add_argument('--ath11k',type=Path,default=pong_paths.wifi_build()/'libDitingAth11k.a')
 p.add_argument('--firmware',type=Path,default=pong_paths.wifi_firmware())
 a=p.parse_args();out=a.tree/'build/diting-wifi';out.mkdir(parents=True,exist_ok=True)
 shared=pong_paths.sheng_root()
 profile=json.loads((ROOT/'configs/pong-wifi-sm8475.json').read_text())
 if profile['soc']!='SM8475' or profile['pci']['device']!=0x1103:raise RuntimeError('Diting QCA6490 profile required')
 (out/'DitingWifiInputs.h').write_text(wifi_inputs_header(profile))
 fw=sorted(f for f in a.firmware.iterdir() if f.is_file())
 if not all((a.firmware/n).is_file() for n in ('amss.bin','amss20.bin','m3.bin','regdb.bin')):raise RuntimeError('Actual Diting modem firmware required')
 entries=[];at=(8+len(fw)*40+4095)&~4095
 for f in fw:
  name=f.name.encode();size=f.stat().st_size
  if len(name)>31:raise RuntimeError('firmware name too long')
  entries.append((name,at,size,f));at=(at+size+4095)&~4095
 pack=out/'DitingWifiFirmware.bin'
 with pack.open('wb') as f:
  f.write(b'PWF2'+struct.pack('<I',len(entries)))
  for name,off,size,_ in entries:f.write(struct.pack('<32sII',name,off,size))
  for _,off,size,path in entries:
   f.seek(off);f.write(path.read_bytes())
 asm=out/'DitingWifiFirmware.s';asm.write_text('.section __TEXT,__const\n.p2align 12\n.globl _diting_wifi_firmware\n_diting_wifi_firmware:\n.incbin "'+str(pack)+'"\n.globl _diting_wifi_firmware_end\n_diting_wifi_firmware_end:\n')
 framework=a.tree/'.cache/fakeroot/System/Library/Frameworks/Kernel.framework/Versions/A'
 env=dict(os.environ,DEVELOPER_DIR=str(pong_paths.developer_dir()))
 sdk=subprocess.check_output(['xcrun','--sdk','iphoneos','--show-sdk-path'],env=env,text=True).strip()
 flags=['-target','arm64-apple-ios18.0','-isysroot',sdk,'-mkernel','-ffreestanding','-fno-builtin','-fno-exceptions','-fno-rtti','-fno-stack-protector','-mgeneral-regs-only','-std=gnu++17','-fblocks','-O2','-DKERNEL=1','-DKERNEL_PRIVATE=1','-DXNU_KERNEL_PRIVATE=1','-DARM64_BOARD_CONFIG_DITING=1','-I'+str(framework/'PrivateHeaders'),'-I'+str(framework/'Headers'),'-I'+str(shared/'drivers/Ath12kWifi/include'),'-I'+str(shared/'package'),'-I'+str(out),'-Wno-deprecated-declarations']
 objects=[]
 for name in ('DitingWifiPlatform','DitingWifiNet'):
  obj=out/(name+'.o');cmd=['xcrun','clang++',*flags,'-c',str(ROOT/'drivers/DitingWifi'/(name+'.cpp')),'-o',str(obj)]
  r=subprocess.run(cmd,env=env,capture_output=True,text=True);(out/(name+'.log')).write_text(r.stdout+r.stderr)
  if r.returncode:raise SystemExit(r.stderr)
  if name == 'DitingWifiNet':
   # Register this owned object's network metaclasses after the radio starts.
   # Preserve all code/relocations; LLVM18 cannot globalize Mach-O symbols.
   raw=bytearray(obj.read_bytes());offset=32;symcmd=None
   for _ in range(struct.unpack_from('<I',raw,16)[0]):
    kind,length=struct.unpack_from('<II',raw,offset)
    if kind==0x19:
     for i in range(struct.unpack_from('<I',raw,offset+64)[0]):
      section=offset+72+80*i
      if raw[section:section+16].rstrip(b'\0')==b'__mod_init_func':
       raw[section:section+16]=b'__diting_init'.ljust(16,b'\0')
       section_flags=struct.unpack_from('<I',raw,section+64)[0];struct.pack_into('<I',raw,section+64,section_flags&~255)
    elif kind==2:symcmd=offset
    offset+=length
   if symcmd is None:raise RuntimeError('owned network object missing symbols')
   symoff,count,stroff,strsize=struct.unpack_from('<4I',raw,symcmd+8)
   if stroff+strsize!=len(raw):raise RuntimeError('unexpected network string table')
   for i in range(count):
    at=symoff+16*i;n=stroff+struct.unpack_from('<I',raw,at)[0];end=raw.index(0,n)
    if raw[n:end]==b'__GLOBAL__sub_I_DitingWifiNet.cpp':
     new=b'_DitingWifiNetStaticInit\0';struct.pack_into('<I',raw,at,strsize);raw[at+4]|=1
     raw.extend(new);struct.pack_into('<I',raw,symcmd+20,strsize+len(new));break
   else:raise RuntimeError('owned network constructor not found')
   obj=out/'DitingWifiNet.late.o';obj.write_bytes(raw)
  objects.append(obj)
 obj=out/'DitingWifiFirmware.o';subprocess.run(['xcrun','clang','-target','arm64-apple-ios18.0','-c',str(asm),'-o',str(obj)],env=env,check=True);objects.append(obj)
 obj=out/'DitingQcomRpmh.o';subprocess.run(['xcrun','clang',*flags[:flags.index('-std=gnu++17')],'-O2','-I'+str(shared/'package'),'-c',str(shared/'package/QcomRpmh.c'),'-o',str(obj)],env=env,check=True);objects.append(obj)
 archive=out/'libDitingWifiNative.a';archive.unlink(missing_ok=True)
 subprocess.run(['xcrun','libtool','-static','-o',str(archive),str(a.ath11k),*map(str,objects)],env=env,check=True)
 (out/'build-report.json').write_text(json.dumps(dict(board='Diting SM8475 QCA6490',guest='22H374',backend='Linux v7.0.14 ath11k',archive=str(archive),firmware_from_REC=str(a.firmware),firmware_files=len(entries),firmware_bytes=pack.stat().st_size,image_verification='skipped by request',runtime_observed=False),indent=2)+'\n')
 print(archive)
if __name__=='__main__':main()
