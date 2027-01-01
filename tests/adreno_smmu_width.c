/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ArmSmmu4KLive.h"
#include "ArmSmmu4KStreams.h"
#include "ArmSmmu4KProgram.h"
static uint8_t *reg;
static int r32(void*c,size_t o,uint32_t*v){(void)c;memcpy(v,reg+o,4);return 0;}
static int r64(void*c,size_t o,uint64_t*v){(void)c;memcpy(v,reg+o,8);return 0;}
static int w32(void*c,size_t o,uint32_t v){(void)c;if(o==0x20000+0x10)v|=0x60;size_t p=o&4095;if(o>=0x20000&&p==0x58){uint32_t f;memcpy(&f,reg+o,4);f&=~v;memcpy(reg+o,&f,4);return 0;}memcpy(reg+o,&v,4);return 0;}
static int w64(void*c,size_t o,uint64_t v){(void)c;memcpy(reg+o,&v,8);return 0;}
static int bar(void*c){(void)c;__sync_synchronize();return 0;}
/* The IDs and the forced TBI bits are pong's own GPU SMMU's (run calls-18). */
static int run(unsigned bits,size_t pages,size_t leaves){
 const uint32_t id[3]={0x4c017e18,0x40000016,0x5511};reg=calloc(1,0x40000);memcpy(reg+0x20,id,12);
 void*m;if(posix_memalign(&m,4096,pages*4096))return 1;memset(m,0,pages*4096);
 ArmSmmu4KLiveArena a={{bits,36,0x856ce8000ull,leaves},0,1ull<<bits,0,m,pages,NULL,0};ArmSmmu4KLiveState s;memset(&s,0,sizeof s);
 if(ArmSmmu4KLivePrepare(&a,&s)||s.tables.table_pages!=pages)return 2;
 ArmSmmu4KContextConfig c={.lower=&a.config,.lower_tables=&s.tables,.id0=id[0],.id2=id[2],.asid=2,.coherent_walk=1,.continue_after_fault=1,.polled_faults=1,.ignore_top_byte=1,.shared_asid=1};
 ArmSmmu4KIo io={.register_bytes=0x40000,.read32=r32,.read64=r64,.write32=w32,.write64=w64,.barrier=bar};
 ArmSmmu4KProgramResult r;if(ArmSmmu4KProgramDisabledContext(&io,0,&c,4096,&r))return 3;
 ArmSmmu4KLiveRegion l={0};ArmSmmu4KLiveResult t;l.arena=&a;l.state=&s;return ArmSmmu4KLiveAuditContext(&c,&l,NULL,&t)?4:0;}
int main(){int a=run(32,2053,1048576),b=run(33,4105,2097152);printf("%d %d\n",a,b);return a||b;}
