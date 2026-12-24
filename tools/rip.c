// tools/gx_hot.py: LD_PRELOAD for gx_replay: samples the main thread's PC every RIP_N user instructions; at exit writes offsets from the program's base to $RIP_OUT
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <ucontext.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <linux/perf_event.h>
#include <stdint.h>
static int fd=-1; static uint64_t* b; static volatile size_t n; static uint64_t base;
static void h(int s, siginfo_t* i, void* u){ (void)s;(void)i; if(n<(1u<<23)) b[n++]=(uint64_t)((ucontext_t*)u)->uc_mcontext.gregs[REG_RIP]-base; ioctl(fd,PERF_EVENT_IOC_REFRESH,1); }
static void m(int x){(void)x;n=0;}
__attribute__((constructor)) static void st(void){
  FILE* f=fopen("/proc/self/maps","r"); if(f){ unsigned long a; if(fscanf(f,"%lx",&a)==1) base=a; fclose(f);} 
  b=malloc(sizeof *b<<23); struct sigaction sa; memset(&sa,0,sizeof sa); sa.sa_sigaction=h; sa.sa_flags=SA_SIGINFO|SA_RESTART; sigaction(SIGPROF,&sa,0); signal(SIGIO,SIG_IGN); signal(SIGUSR2,m);
  struct perf_event_attr a; memset(&a,0,sizeof a); a.type=PERF_TYPE_HARDWARE;a.size=sizeof a;a.config=PERF_COUNT_HW_INSTRUCTIONS;a.sample_period=211;a.disabled=1;a.exclude_kernel=1;a.exclude_hv=1;
  fd=(int)syscall(__NR_perf_event_open,&a,0,-1,-1,0); if(fd<0) return; struct f_owner_ex o={F_OWNER_TID,(pid_t)syscall(SYS_gettid)};
  fcntl(fd,F_SETFL,O_ASYNC);fcntl(fd,F_SETSIG,SIGPROF);fcntl(fd,F_SETOWN_EX,&o);ioctl(fd,PERF_EVENT_IOC_REFRESH,1);}
__attribute__((destructor)) static void en(void){ if(fd>=0) ioctl(fd,PERF_EVENT_IOC_DISABLE,0); const char* p=getenv("RIP_OUT"); FILE* f=p?fopen(p,"wb"):0; if(f){fwrite(b,8,n,f);fclose(f);} }
