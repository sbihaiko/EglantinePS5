#!/usr/bin/env python3
"""Exercise actual native topology discovery/pinning with mocked kernel APIs."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[1]
s=(root/'headless/performance.cpp').read_text();a=s.index('std::array<unsigned, 5> worker_cpus{};');body=s[a:s.index('\n#endif',a)]
code=r'''
#include <array>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <string>
#include <string_view>
#include <stdexcept>
#include <cassert>
#include <cstdint>
using cpuset_t=uint64_t;
#undef CPU_ISSET
#undef CPU_SET
#define CPU_ISSET(c,p) ((*(p)>>(c))&1)
#define CPU_SET(c,p) (*(p)|=uint64_t(1)<<(c))
#define CPU_LEVEL_WHICH 1
#define CPU_WHICH_TID 1
static uint64_t current=0x1fff, fail_mask=0;
static unsigned max_leaf=0xb, level_type=1, apics[64];
static bool fail_restore=false, timing_share=false;
static bool AdjacentCpusShareCore(){return timing_share;}
static constexpr std::array names{"CPUCore_0","CPUCore_1","CPUCore_2","CPUCore_3","GPU","HostTiming","VSyncThread"};
static unsigned __get_cpuid_max(unsigned,void*) {return max_leaf;}
#define __cpuid_count(l,s,a,b,c,d) do {a=1;b=2;c=level_type<<8;d=apics[__builtin_ctzll(current)];} while(0)
static int cpuset_getaffinity(int,int,int,size_t n,cpuset_t* out){assert(n==8);*out=current;return 0;}
static int cpuset_setaffinity(int,int,int,size_t n,const cpuset_t* in){
 assert(n==8 && *in && !(*in&~0x1fffULL));
 if(*in==fail_mask || (fail_restore && *in==0x1fff)) {errno=22;return -1;}
 current=*in;return 0;
}
'''+body+r'''
int main(){
 for(unsigned i=0;i<64;++i) apics[i]=i;
 worker_topology_ready=false;CheckWorkerTopology();assert(worker_topology_ready && current==0x1fff);
 assert((worker_cpus==std::array<unsigned,5>{0,2,4,6,8}));
 cpuset_t allowed=current;PinWorker(4,allowed);assert(current==256 && allowed==256);
 // The probe's process-wide CPU set decides, not a narrower mask the thread inherited.
 current=0x1fff;allowed=3;PinWorker(4,allowed);assert(current==256 && allowed==256);
 current=0x1fff;
 PinWorker(5,allowed);assert(current==0x1fff);
 // HostTiming and VSyncThread move only when EDEN_PS5_PLACE names them, to every CPU listed.
 allowed=current;PinWorker(6,allowed);assert(current==0x1fff && allowed==0x1fff);
 setenv("EDEN_PS5_PLACE","GPUBack=10/VSyncThread=9,11",1);
 PinWorker(5,allowed);assert(current==0x1fff && allowed==0x1fff);
 PinWorker(6,allowed);assert(current==0xa00 && allowed==0xa00);
 current=0x1fff;setenv("EDEN_PS5_PLACE","HostTiming=12;VSyncThread=9,11",1);
 allowed=current;PinWorker(5,allowed);assert(current==0x1000 && allowed==0x1000);
 // A set the kernel refuses leaves the thread and its record where they were.
 current=0x1fff;allowed=current;fail_mask=0x1000;PinWorker(5,allowed);assert(current==0x1fff && allowed==0x1fff);
 fail_mask=0;
 // The four guest cores and the GPU thread keep their rule: one CPU, the lowest one listed.
 setenv("EDEN_PS5_PLACE","HostTiming=12/GPU=10,12",1);
 allowed=current;PinWorker(4,allowed);assert(current==0x400 && allowed==0x400);
 unsetenv("EDEN_PS5_PLACE");
 // A thread the driver starts (RADV's kick thread) goes to the one CPU it is given, or stays.
 current=0x1fff;PlaceDriverThread("RadvKick",11);assert(current==0x800);
 current=0x1fff;PlaceDriverThread("RadvKick",64);assert(current==0x1fff);
 PlaceDriverThread("RadvKick",-1);assert(current==0x1fff);
 fail_mask=0x800;PlaceDriverThread("RadvKick",11);assert(current==0x1fff);
 fail_mask=0;assert(CpuMask(current)==0x1fff);
 for(unsigned i=0;i<7;++i) apics[i]=i*2;
 for(unsigned i=7;i<13;++i) apics[i]=(i-7)*2+1;
 worker_topology_ready=false;CheckWorkerTopology();assert((worker_cpus==std::array<unsigned,5>{0,1,2,3,4}) && current==0x1fff);
 current=3;worker_topology_ready=false;CheckWorkerTopology();assert(!worker_topology_ready && current==3);
 current=0x1fff;fail_mask=4;worker_topology_ready=false;CheckWorkerTopology();assert(!worker_topology_ready && current==0x1fff);
 fail_mask=0;level_type=0;worker_topology_ready=false;CheckWorkerTopology();assert(!worker_topology_ready && current==0x1fff);
 // CPUID that tells nothing: the timing decides, and gives the adjacent layout or none.
 timing_share=true;worker_topology_ready=false;CheckWorkerTopology();assert(worker_topology_ready && current==0x1fff);
 assert((worker_cpus==std::array<unsigned,5>{0,2,4,6,8}));
 level_type=1;for(unsigned i=0;i<64;++i) apics[i]=5;
 worker_topology_ready=false;CheckWorkerTopology();assert(worker_topology_ready && (worker_cpus==std::array<unsigned,5>{0,2,4,6,8}));
 timing_share=false;worker_topology_ready=false;CheckWorkerTopology();assert(!worker_topology_ready && current==0x1fff);
 // Too few CPUs for it, or a CPU the thread may not move to: no layout is assumed.
 timing_share=true;current=0xff;worker_topology_ready=false;CheckWorkerTopology();assert(!worker_topology_ready && current==0xff);
 current=0x1fff;fail_mask=4;worker_topology_ready=false;CheckWorkerTopology();assert(!worker_topology_ready);
 fail_mask=0;timing_share=false;
 for(unsigned i=0;i<7;++i) apics[i]=i*2;
 for(unsigned i=7;i<13;++i) apics[i]=(i-7)*2+1;
 level_type=1;worker_topology_ready=false;CheckWorkerTopology();assert(worker_topology_ready);
 fail_mask=16;allowed=current;PinWorker(4,allowed);assert(allowed==0x1fff && current==0x1fff);
 fail_mask=0;fail_restore=true;bool threw=false;
 try{worker_topology_ready=false;CheckWorkerTopology();}catch(const std::runtime_error&){threw=true;}
 assert(threw);
 // Probed once per process: a later game keeps the layout found by the first.
 fail_restore=false;current=0x1fff;worker_topology_ready=false;CheckWorkerTopology();assert(worker_topology_ready);
 current=3;CheckWorkerTopology();assert(worker_topology_ready && current==3);
 // (#116) One-cluster layout: the audio threads alone on CPU 12, the movie decoder on 1, 3, 5, 7,
 // 9 and 11, every other secondary thread on 9, 11 and 12. EDEN_PS5_AV_SPLIT=0 shares them again.
 secondary_cpus=0x1caa;placement_secondary=true;setenv("EDEN_PS5_ONE_CLUSTER","1",1);
 for(const char* audio:{"DSP_AudioRenderer_Main","AudioRenderSystemManager","AudioManager","audio"}){
  current=0x1fff;PlaceSecondary(audio);assert(current==0x1000);
 }
 current=0x1fff;PlaceSecondary("nx2:vdec");assert(current==0xaaa);
 current=0x1fff;PlaceSecondary("VkShaderCpu");assert(current==0x1a00);
 current=0x1fff;PlaceSecondary("CPUCore_4");assert(current==0xaa);
 setenv("EDEN_PS5_PLACE","audio=9",1);current=0x1fff;PlaceSecondary("audio");assert(current==0x200);
 unsetenv("EDEN_PS5_PLACE");
 setenv("EDEN_PS5_AV_SPLIT","0",1);
 current=0x1fff;PlaceSecondary("audio");assert(current==0x1a00);
 current=0x1fff;PlaceSecondary("nx2:vdec");assert(current==0x1a00);
 unsetenv("EDEN_PS5_AV_SPLIT");unsetenv("EDEN_PS5_ONE_CLUSTER");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe=Path(tmp)/'affinity'
    subprocess.run(['c++','-std=c++20','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-x','c++','-','-o',str(exe)],input=code,text=True,check=True)
    subprocess.run([str(exe)],check=True)
print('Worker topology: PASS physical sibling exclusion, OS/APIC permutations, allowed masks, the layout by timing, fallback and restoration failures, one probe per process, HostTiming and VSyncThread by name, a driver thread on one CPU, the audio and movie decoder split')
