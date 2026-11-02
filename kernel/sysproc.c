#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"
#include "vm.h"
#include "schedinfo.h"

extern unsigned int booted_harts_mask;

uint64
sys_exit(void)
{
  int n;
  argint(0, &n);
  kexit(n);
  return 0; // not reached
}

uint64
sys_getpid(void)
{
  return myproc()->pid;
}

uint64
sys_fork(void)
{
  return kfork();
}

uint64
sys_wait(void)
{
  uint64 p;
  argaddr(0, &p);
  return kwait(p);
}

uint64
sys_sbrk(void)
{
  uint64 addr;
  int t;
  int n;

  argint(0, &n);
  argint(1, &t);
  addr = myproc()->sz;

  if (t == SBRK_EAGER || n < 0) {
    if (growproc(n) < 0) {
      return -1;
    }
  } else {
    // Lazily allocate memory for this process: increase its memory
    // size but don't allocate memory. If the processes uses the
    // memory, vmfault() will allocate it.
    if (addr + n < addr)
      return -1;
    if (addr + n > TRAPFRAME)
      return -1;
    myproc()->sz += n;
  }
  return addr;
}

uint64
sys_pause(void)
{
  int n;
  uint ticks0;

  argint(0, &n);
  if (n < 0)
    n = 0;
  acquire(&tickslock);
  ticks0 = ticks;
  while (ticks - ticks0 < n) {
    if (killed(myproc())) {
      release(&tickslock);
      return -1;
    }
    sleep_prepare(&ticks);
    release(&tickslock);
    sleep();
    acquire(&tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64
sys_kill(void)
{
  int pid;

  argint(0, &pid);
  return kkill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}
uint64
sys_setslice(void)
{
  int pid, n;
  argint(0, &pid);
  argint(1, &n);

  if(n < 1 || n > 100)
    return -1;

  if(pid == 0) {
    struct proc *p = myproc();
    acquire(&p->lock);
    p->slice = n;
    release(&p->lock);
    return 0;
  }

  // Find process with matching pid
  extern struct proc proc[];
  for(int i = 0; i < NPROC; i++) {
    struct proc *p = &proc[i];
    acquire(&p->lock);
    if(p->pid == pid && p->state != UNUSED) {
      p->slice = n;
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }

  return -1; // pid not found
}
extern int current_policy;

uint64
sys_schedinfo(void)
{
  int pid;
  uint64 addr;
  argint(0, &pid);
  argaddr(1, &addr);

  if(pid == 0)
    pid = myproc()->pid;

  struct schedinfo si;
  memset(&si, 0, sizeof(si));

  extern struct proc proc[];
  for(int i = 0; i < NPROC; i++) {
    struct proc *p = &proc[i];
    acquire(&p->lock);
    if(p->pid == pid && p->state != UNUSED) {
      si.pid = p->pid;
      si.state = p->state;
      si.slice = p->slice;
      si.prio = p->prio;
      si.affinity = p->affinity & __atomic_load_n(&booted_harts_mask, __ATOMIC_ACQUIRE);
      si.nsched = p->nsched;
      si.rticks = __atomic_load_n(&p->rticks, __ATOMIC_RELAXED);
      si.lastcpu = p->lastcpu;
      si.ctime = p->ctime;
      si.ftime = p->ftime;
      si.firstcpu = p->firstcpu;
      safestrcpy(si.name, p->name, sizeof(si.name));
      release(&p->lock);

      struct proc *cur = myproc();
      if(copyout(cur->pagetable, cur->sz, addr, (char *)&si, sizeof(si)) < 0)
        return -1;
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

uint64
sys_schedpolicy(void)
{
  int policy;
  argint(0, &policy);

  if(policy == -1)
    return current_policy;

  if(policy != POLICY_RR && policy != POLICY_PRIO)
    return -1;

  int old = current_policy;
  current_policy = policy;
  return old;
}

uint64
sys_setprio(void)
{
  int pid, prio;
  argint(0, &pid);
  argint(1, &prio);

  if(prio < PRIO_HIGH || prio > PRIO_LOW)
    return -1;

  struct proc *cur = myproc();
  struct proc *target = 0;
  extern struct proc proc[];

  if(pid == 0 || pid == cur->pid) {
    target = cur;
    acquire(&target->lock);
  } else {
    for(int i = 0; i < NPROC; i++) {
      acquire(&proc[i].lock);
      if(proc[i].pid == pid && proc[i].state != UNUSED) {
        target = &proc[i];
        break;
      }
      release(&proc[i].lock);
    }
  }

  if(target == 0)
    return -1;

  int old_prio = target->prio;
  target->prio = prio;
  release(&target->lock);

  if(target == cur && prio > old_prio && current_policy == POLICY_PRIO) {
    int should_yield = 0;
    for(int i = 0; i < NPROC; i++) {
      acquire(&proc[i].lock);
      if(proc[i].state == RUNNABLE && proc[i].prio < prio && (proc[i].affinity & (1 << cpuid()))) {
        should_yield = 1;
        release(&proc[i].lock);
        break;
      }
      release(&proc[i].lock);
    }
    if(should_yield)
      yield();
  }

  return 0;
}

uint64
sys_sched_setaffinity(void)
{
  int pid, mask;
  argint(0, &pid);
  argint(1, &mask);

  unsigned int booted = __atomic_load_n(&booted_harts_mask, __ATOMIC_ACQUIRE);

  if(mask <= 0 || ((unsigned int)mask & booted) == 0)
    return -1;

  struct proc *cur = myproc();
  struct proc *target = 0;
  extern struct proc proc[];

  if(pid == 0 || pid == cur->pid) {
    target = cur;
    acquire(&target->lock);
  } else {
    for(int i = 0; i < NPROC; i++) {
      acquire(&proc[i].lock);
      if(proc[i].pid == pid && proc[i].state != UNUSED) {
        target = &proc[i];
        break;
      }
      release(&proc[i].lock);
    }
  }

  if(target == 0)
    return -1;

  target->affinity = mask;
  int should_yield = (target == cur && (mask & (1 << cpuid())) == 0);
  release(&target->lock);

  if(should_yield)
    yield();

  return 0;
}

uint64
sys_sched_getaffinity(void)
{
  int pid;
  argint(0, &pid);

  struct proc *cur = myproc();
  if(pid == 0 || pid == cur->pid) {
    acquire(&cur->lock);
    unsigned int booted = __atomic_load_n(&booted_harts_mask, __ATOMIC_ACQUIRE);
    int mask = cur->affinity & booted;
    release(&cur->lock);
    return mask;
  }

  extern struct proc proc[];
  for(int i = 0; i < NPROC; i++) {
    acquire(&proc[i].lock);
    if(proc[i].pid == pid && proc[i].state != UNUSED) {
      unsigned int booted = __atomic_load_n(&booted_harts_mask, __ATOMIC_ACQUIRE);
      int mask = proc[i].affinity & booted;
      release(&proc[i].lock);
      return mask;
    }
    release(&proc[i].lock);
  }

  return -1;
}

uint64
sys_getpids(void)
{
  uint64 u_pids;
  int max;
  argaddr(0, &u_pids);
  argint(1, &max);

  if(max <= 0 || u_pids == 0)
    return -1;

  int k_pids[NPROC];
  int count = 0;
  extern struct proc proc[];

  for(int i = 0; i < NPROC && count < max; i++) {
    acquire(&proc[i].lock);
    if(proc[i].state != UNUSED) {
      k_pids[count++] = proc[i].pid;
    }
    release(&proc[i].lock);
  }

  struct proc *cur = myproc();
  if(count > 0 && u_pids != 0) {
    if(copyout(cur->pagetable, cur->sz, u_pids, (char *)k_pids, count * sizeof(int)) < 0)
      return -1;
  }

  return count;
}
uint64
sys_getcpu(void)
{
  push_off();
  int id = cpuid();
  pop_off();
  return id;
}

int forkwatch_enabled = 0;

uint64
sys_forkwatch(void)
{
  int on;
  argint(0, &on);

  int old = __atomic_exchange_n(
      &forkwatch_enabled,
      on != 0,
      __ATOMIC_SEQ_CST
  );

  return old;
}
