// SPDX-License-Identifier: BSD-2-Clause-Patent
// iOS 27 (24B156) EPSS CPU policy driver unit. Upstream component:ArmCpu does
// not include DitingCpuPolicy.h, so this translation unit hosts it and exports
// diting_cpu_policy_start() and diting_cpu_snapshot_text().
#include "../ArmCpu/DitingCpuPolicy.h"

// XNU's Edge scheduler prefers the boot core's cluster for everything until a power controller says otherwise. Here that
// is the slow one (run fast-1: CPU0-3 at 100%, the fast cores idle). So be that controller, for this one question:
// background and utility work on the slow cores, all else on the fast ones, spilling over as XNU's own table allows.
extern "C" volatile uint32_t armcpu_cpu_init_completed;   // ArmCpu component: 1 once the scheduler knows every core
static void preferCores(thread_group_data_t group)
{
    const ml_topology_info_t *topology=ml_get_topology_info();
    const uint32_t slow=topology->cpus[0].cluster_id,fast=topology->cpus[topology->num_cpus-1].cluster_id;
    uint32_t classes[PERFCONTROL_CLASS_MAX];
    for(unsigned i=0;i<PERFCONTROL_CLASS_MAX;++i)
        classes[i]=i==PERFCONTROL_CLASS_BACKGROUND || i==PERFCONTROL_CLASS_UTILITY?slow:fast;
    sched_perfcontrol_thread_group_preferred_clusters_set(group->thread_group_data,fast,classes,
        SCHED_PERFCONTROL_PREFERRED_CLUSTER_MIGRATE_RUNNING|SCHED_PERFCONTROL_PREFERRED_CLUSTER_MIGRATE_RUNNABLE);
}
// Our drivers' workers that ask slow chips "anything new?" stay on the slow cores: on the fast ones they ran beside the threads that draw
// (calls-102: 97 % of their time there). A worker may start before XNU knows all cores: then the thread below moves it.
extern "C" kern_return_t thread_soft_bind_cluster_id(thread_t thread,uint32_t cluster,uint32_t options);
static thread_t slowThreads[16];
static uint32_t slowCount;
static void bindSlow(thread_t thread) {thread_soft_bind_cluster_id(thread,ml_get_topology_info()->cpus[0].cluster_id,0);}
extern "C" void pong_thread_slow(void)
{
    const uint32_t i=__atomic_fetch_add(&slowCount,1,__ATOMIC_SEQ_CST);
    if(i<sizeof slowThreads/sizeof *slowThreads) {
        thread_reference(current_thread());
        __atomic_store_n(&slowThreads[i],current_thread(),__ATOMIC_SEQ_CST);
    }
    if(__atomic_load_n(&armcpu_cpu_init_completed,__ATOMIC_SEQ_CST))bindSlow(current_thread());
}
static void preferenceThread(void *,wait_result_t)
{
    for(unsigned i=0;i<600 && !armcpu_cpu_init_completed;++i)IOSleep(100);
    if(armcpu_cpu_init_completed) {
        static struct sched_perfcontrol_callbacks callbacks={};
        callbacks.version=SCHED_PERFCONTROL_CALLBACKS_VERSION_3;   // the first with thread groups; the rest stays XNU's default
        callbacks.thread_group_init=preferCores;
        sched_perfcontrol_register_callbacks(&callbacks,0);        // also asks about every group made so far
        for(auto &slot:slowThreads)if(thread_t thread=__atomic_load_n(&slot,__ATOMIC_SEQ_CST))bindSlow(thread);
        IOLog("Diting CPU: apps prefer the fast cores, background work the slow ones\n");
    } else IOLog("Diting CPU: the scheduler was never told about all cores; no core preference\n");
    thread_terminate(current_thread());thread_block(THREAD_CONTINUE_NULL);
}

// XNU counts the X2 and the three A710 as alike. pong_prime=1 keeps the thread that draws iOS's frames on the X2: it calls this for each
// frame. Without the option only the core it was found on is counted. A real-time thread cannot be bound (assert in XNU's thread_bind).
extern "C" processor_t cpu_to_processor(int cpu);
extern "C" processor_t thread_bind(processor_t processor);
static uint32_t prime=UINT32_MAX;
extern "C" uint32_t pong_main_fast;  // pong-fast-core.patch: the apps' main threads there too
static uint32_t prime_core=7;  // console "prime 6": the drawing thread there, the X2 is left to the apps' main threads
extern "C" void pong_prime_set(int on) {if(on>=4 && on<=7)__atomic_store_n(&prime_core,uint32_t(on),__ATOMIC_RELAXED);__atomic_store_n(&prime,on?1u:2u,__ATOMIC_RELAXED);__atomic_store_n(&pong_main_fast,on?1u:0u,__ATOMIC_RELAXED);}   // console; 2: let go once, then 0
extern "C" void pong_frame_thread(void)
{
    static uint32_t frames,seen[8];
    if(prime==UINT32_MAX) {
        uint32_t wanted=1;PE_parse_boot_argn("pong_prime",&wanted,sizeof wanted);prime=wanted==1;
    }
    ++seen[cpu_number()&7];
    const bool report=++frames>=256 && !(frames&(frames-1));
    if(!prime && !report)return;
    thread_extended_info_data_t info={};mach_msg_type_number_t count=THREAD_EXTENDED_INFO_COUNT;
    const bool known=thread_info(current_thread(),THREAD_EXTENDED_INFO,reinterpret_cast<thread_info_t>(&info),&count)==KERN_SUCCESS;
    const bool bind=prime==1 && known && info.pth_curpri<97 && armcpu_cpu_init_completed && diting_cpu_idle_mach(prime_core)!=UINT64_MAX;
    if(prime)thread_bind(bind?cpu_to_processor(int(prime_core)):nullptr);
    if(prime==2)prime=0;
    if(report)IOLog("Diting CPU: frame thread priority=%d on X2=%d, frames per core %u %u %u %u %u %u %u %u\n",info.pth_curpri,bind,
        seen[0],seen[1],seen[2],seen[3],seen[4],seen[5],seen[6],seen[7]);
}

extern "C" void diting_cpu_policy_start(void)
{
    thread_t thread=THREAD_NULL;
    if(kernel_thread_start(preferenceThread,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);
    DitingCpuPolicy::start();
}
