/* Host check: the GMU power handshake stops on each fatal interrupt source and ignores the harmless ones.
 * python3 tests/test_adreno_gmu_faults.py builds and runs it. */
#include <assert.h>
#include <stdio.h>
#include "DitingAdrenoGmu.c"

/* Hfi.c has AArch64 barriers; healthy() never reaches the transport. */
DitingAdrenoHfiStatus DitingAdrenoHfiInitializeStopped(DitingAdrenoHfi *h,volatile uint32_t *p,size_t n,uint64_t i,void *c,int (*f)(void *))
{(void)h;(void)p;(void)n;(void)i;(void)c;(void)f;return DitingAdrenoHfiInvalid;}
DitingAdrenoHfiStatus DitingAdrenoHfiSend(DitingAdrenoHfi *h,unsigned i,const uint32_t *p,size_t n,uint32_t *w)
{(void)h;(void)i;(void)p;(void)n;(void)w;return DitingAdrenoHfiInvalid;}
DitingAdrenoHfiStatus DitingAdrenoHfiPoll(DitingAdrenoHfi *h,uint32_t *p,size_t c,size_t *n,uint32_t *e)
{(void)h;(void)p;(void)c;(void)n;(void)e;return DitingAdrenoHfiInvalid;}
static uint32_t hfi_irq,ao_irq;
static int ready(void *c){(void)c;return 0;}
static int read32(void *c,unsigned w,size_t at,uint32_t *v)
{
    (void)c;assert(w==DitingGpuGmu);*v=0;
    if(at==offset(GEN7_GMU_CM3_FW_INIT_RESULT))*v=0x100;
    if(at==offset(GEN7_GMU_HFI_CTRL_STATUS))*v=1;
    if(at==offset(GEN7_GMU_GMU2HOST_INTR_INFO))*v=hfi_irq;
    if(at==offset(GEN7_GMU_AO_HOST_INTERRUPT_STATUS))*v=ao_irq;
    return 0;
}
static DitingGpuStatus with(uint32_t hfi,uint32_t ao)
{
    DitingGpuGmuDevice d={0};DitingGpuPowerResult r={0};
    d.io.platform_ready=ready;d.io.read32=read32;hfi_irq=hfi;ao_irq=ao;
    return healthy(&d,&r);
}
int main(void)
{
    assert(with(0,0)==DitingGpuSuccess);
    assert(with(0x80000007,0x12)==DitingGpuSuccess); /* MSGQ, sideband, debug, OOB ack; RSCC_COMP, DBD_WAKEUP */
    assert(with(0x8000,0)==DitingGpuIo);
    assert(with(0,1)==DitingGpuIo && with(0,8)==DitingGpuIo && with(0,32)==DitingGpuIo);
    puts("PASS");return 0;
}
