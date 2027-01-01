/* SPDX-License-Identifier: MIT */
/* Port of parity11420f4/805659b to the supplied arm64 22H374 cache.
 * 27's backdrop-compute option and offsets do not exist on this guest. */
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#if DITING_GUEST_24B156
// pong_fb8=1: our device tree says vmm-present, so QuartzCore takes the phone for a virtual machine, and its
// IOMFBDisplay::framebuffer_pixel_format (0x18434cff4) then answers half float (RGhA) whatever the environment below says.
// CADeviceIsVirtualized keeps the answer in one byte behind a dispatch_once token: mark it as asked, answer no, in backboardd only.
static void ditingNotVirtualized()
{
    const uint8_t uuid[16]={0x1f,0xba,0xcb,0x38,0xcb,0xcd,0x39,0xcd,0x8d,0x9a,0xd0,0x64,0x39,0x26,0x54,0xf7};
    for(uint32_t i=0;i<_dyld_image_count();++i) {
        const char *path=_dyld_get_image_name(i);
        if(!path || !strstr(path,"/QuartzCore.framework/QuartzCore"))continue;
        const mach_header_64 *h=(const mach_header_64 *)_dyld_get_image_header(i);
        bool matches=false;
        const uint8_t *p=(const uint8_t *)(h+1);
        for(uint32_t n=0;n<h->ncmds;++n,p+=((const load_command *)p)->cmdsize)
            if(((const load_command *)p)->cmd==LC_UUID)matches=!memcmp(((const uuid_command *)p)->uuid,uuid,sizeof uuid);
        if(!matches)break;
        const intptr_t slide=_dyld_get_image_vmaddr_slide(i);
        const uint8_t before=*(volatile uint8_t *)(0x1edf390c1+slide);
        *(volatile uint8_t *)(0x1edf390c1+slide)=0;
        __atomic_store_n((long *)(0x1edf3a908+slide),~0l,__ATOMIC_RELEASE);
        report("QuartzCore told it is no virtual machine; answer so far",before);return;
    }
    report("pong_fb8: not the QuartzCore of 24B156",-1);
}
#endif
static void ditingQuartzCore18DisplayPolicy()
{
#if DITING_GUEST_24B156
    if(strcmp(getprogname(),"backboardd"))return;
    setenv("CA_ALLOW_EDR_MIRRORING","0",1);
    setenv("CA_FORCE_FP16_FRAMEBUFFER","0",1);
    setenv("CA_DISPLAY_EDR_HEADROOM","1",1);
    setenv("CA_FP16_MIN_HEADROOM","1e30",1);
    char args[1024]={};size_t size=sizeof args;
    if(sysctlbyname("kern.bootargs",args,&size,nullptr,0))args[0]=0;
    // The profile's text fixup makes this display's frame BGRA; the option is asked before it and still gives half float.
    if(strstr(args,"pong_fb8=0"))setenv("CA_FORCE_FP16_FRAMEBUFFER","1",1);
    report("24B156 8-bit compositor env installed",0);
    if(strstr(args,"pong_fb8=1"))ditingNotVirtualized();
    // NamiOS GPU-40/47: iOS 27 QuartzCore ignores env vars unless called via CASetDebug* SPI.
    // CA_BACKDROP_SCALE=2 cuts Today View / Liquid Glass backdrop GPU 25.7 -> 11.7 ms (-54.5%).
    // Note: CASetDebugOption(216,1) omitted — NamiOS display.md L24/L40 confirmed it is a no-op on non-VRR panels.
    if(!strstr(args,"pong_backdrop=0")) {
        auto setFloat=(void (*)(uint32_t,float))dlsym(RTLD_DEFAULT,"CASetDebugValueFloat");
        auto getFloat=(float (*)(uint32_t))dlsym(RTLD_DEFAULT,"CAGetDebugValueFloat");
        if(setFloat) {
            setFloat(3u,2.0f);
            const float rb=getFloat?getFloat(3u):-1.0f;
            char msg[96];snprintf(msg,sizeof msg,"CASetDebugValueFloat(3,2.0) readback=%.2f",rb);
            report(msg,rb>1.5f?0:-1);
        }
    }
#elif DITING_GUEST_22H374
    if(strcmp(getprogname(),"backboardd"))return;
    setenv("CA_ALLOW_EDR_MIRRORING","0",1);
    setenv("CA_FORCE_FP16_FRAMEBUFFER","0",1);
    setenv("CA_DISPLAY_EDR_HEADROOM","1",1);
    const uint8_t uuid[16]={0xfa,0xf7,0xd7,0xea,0x18,0xf0,0x3c,0x2d,
                           0x81,0x6c,0xac,0x56,0xd1,0x6c,0x40,0xa3};
    for(uint32_t i=0;i<_dyld_image_count();++i) {
        const char *path=_dyld_get_image_name(i);
        if(!path || !strstr(path,"/QuartzCore.framework/QuartzCore"))continue;
        const mach_header_64 *h=(const mach_header_64 *)_dyld_get_image_header(i);
        if(!h || h->magic!=MH_MAGIC_64 || h->sizeofcmds>1024*1024)return;
        const uint8_t *p=(const uint8_t *)(h+1),*end=p+h->sizeofcmds;
        bool matches=false;uintptr_t dataStart=0,dataEnd=0;
        const intptr_t slide=_dyld_get_image_vmaddr_slide(i);
        for(uint32_t n=0;n<h->ncmds && p+sizeof(load_command)<=end;++n) {
            const load_command *c=(const load_command *)p;
            if(c->cmdsize<sizeof(*c) || (size_t)(end-p)<c->cmdsize)return;
            if(c->cmd==LC_UUID && c->cmdsize>=sizeof(uuid_command))
                matches=!memcmp(((const uuid_command *)c)->uuid,uuid,sizeof(uuid));
            if(c->cmd==LC_SEGMENT_64 && c->cmdsize>=sizeof(segment_command_64)) {
                const segment_command_64 *s=(const segment_command_64 *)c;
                if((!strcmp(s->segname,"__DATA") || !strcmp(s->segname,"__DATA_DIRTY")) &&
                   (s->initprot&VM_PROT_WRITE) &&
                   UINT64_C(0x1f29cc5d0)>=s->vmaddr &&
                   UINT64_C(0x1f29cc6d8)+147<=s->vmaddr+s->vmsize) {
                    dataStart=s->vmaddr+slide;dataEnd=dataStart+s->vmsize;
                }
            }
            p+=c->cmdsize;
        }
        const uintptr_t flags=UINT64_C(0x1f29cc6d8)+slide;
        const uintptr_t headroom=UINT64_C(0x1f29cc5d0)+slide;
        if(!matches || headroom<dataStart || flags+147>dataEnd)return;
        // init_debug's actual option table: 121=force FP16, 146=EDR mirror.
        // Update RW option storage only; no code patch or VM permission change.
        *(volatile uint8_t *)(flags+121)=0;
        *(volatile uint8_t *)(flags+146)=0;
        *(volatile float *)headroom=1.0f;
        report("22H374 8-bit compositor options installed",0);
        return;
    }
#endif
}
