#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

int nextpid = 1;
struct spinlock pid_lock;

extern void forkret(void);
static void freeproc(struct proc *p);

extern char trampoline[]; // trampoline.S

// helps ensure that wakeups of wait()ing
// parents are not lost. helps obey the
// memory model when using p->parent.
// must be acquired before any p->lock.
struct spinlock wait_lock;

// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.
void
proc_mapstacks(pagetable_t kpgtbl)
{
  struct proc *p;
  
  for(p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    if(pa == 0)
      panic("kalloc");
    uint64 va = KSTACK((int) (p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
  }
}

// initialize the proc table.
void
procinit(void)
{
  struct proc *p;
  initlock(&pid_lock, "nextpid");
  initlock(&wait_lock, "wait_lock");
  for(p = proc; p < &proc[NPROC]; p++) {
      initlock(&p->lock, "proc");
      p->state = UNUSED;
      p->kstack = KSTACK((int) (p - proc));
      //task2
      for(int i = 0; i < MAX_TOTAL_PAGES - MAX_PSYC_PAGES; i++){
        p->TLP_pages[i].offset = i*PGSIZE;
        p->TLP_pages[i].size = PGSIZE;
      }
  }
}

// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu*
mycpu(void)
{
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc*
myproc(void)
{
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid()
{
  int pid;
  
  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
static struct proc*
allocproc(void)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->state = USED;

  // Allocate a trapframe page.
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if(p->pagetable == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + PGSIZE;

  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if(p->trapframe)
    kfree((void*)p->trapframe);
  p->trapframe = 0;
  if(p->pagetable)
    proc_freepagetable(p->pagetable, p->sz);
  p->pagetable = 0;

  //task2
  for(int i = 0; i < MAX_TOTAL_PAGES - MAX_PSYC_PAGES; i++)
    p->TLP_pages[i].used_page = 0;

  //task3
  #if SWAP_ALGO ==NFUA
    for(int i=0;i<MAX_TOTAL_PAGES;i++){
      p->nfua_counter[i]=0;
    }
  #elif SWAP_ALGO == LAPA
    for(int i=0;i<MAX_TOTAL_PAGES;i++){
      //set the value to one
      p->lapa_counter[i] = 0xFFFFFFFF;
    }
  #elif SWAP_ALGO == SCFIFO
    p->start = 0;
  #endif
  
  p->sz = 0;
  p->pid = 0;
  p->parent = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->state = UNUSED;
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if(pagetable == 0)
    return 0;

  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if(mappages(pagetable, TRAMPOLINE, PGSIZE,
              (uint64)trampoline, PTE_R | PTE_X) < 0){
    uvmfree(pagetable, 0);
    return 0;
  }

  // map the trapframe page just below the trampoline page, for
  // trampoline.S.
  if(mappages(pagetable, TRAPFRAME, PGSIZE,
              (uint64)(p->trapframe), PTE_R | PTE_W) < 0){
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// a user program that calls exec("/init")
// assembled from ../user/initcode.S
// od -t xC ../user/initcode
uchar initcode[] = {
  0x17, 0x05, 0x00, 0x00, 0x13, 0x05, 0x45, 0x02,
  0x97, 0x05, 0x00, 0x00, 0x93, 0x85, 0x35, 0x02,
  0x93, 0x08, 0x70, 0x00, 0x73, 0x00, 0x00, 0x00,
  0x93, 0x08, 0x20, 0x00, 0x73, 0x00, 0x00, 0x00,
  0xef, 0xf0, 0x9f, 0xff, 0x2f, 0x69, 0x6e, 0x69,
  0x74, 0x00, 0x00, 0x24, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00
};

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  initproc = p;
  
  // allocate one user page and copy initcode's instructions
  // and data into it.
  uvmfirst(p->pagetable, initcode, sizeof(initcode));
  p->sz = PGSIZE;

  // prepare for the very first "return" from kernel to user.
  p->trapframe->epc = 0;      // user program counter
  p->trapframe->sp = PGSIZE;  // user stack pointer

  safestrcpy(p->name, "initcode", sizeof(p->name));
  p->cwd = namei("/");

  p->state = RUNNABLE;

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 sz;
  struct proc *p = myproc();

  sz = p->sz;
  //save the old size
  #if SWAP_ALGO !=NONE
  uint64 oldSZ= sz;
  #endif
  if(n > 0){
    if((sz = uvmalloc(p->pagetable, sz, sz + n, PTE_W)) == 0) {
      return -1;
    }
  } else if(n < 0){
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
  p->sz = sz;

  //task2
  //this function is to chow in how match the process git bigger 
  //and in how match we have to do swap
  //git the num of the new pages
  #if SWAP_ALGO !=NONE
  uint64 num_pages = PGROUNDUP(p->sz)/PGSIZE;
  //check if we git to the legal total pages
  if(num_pages > MAX_TOTAL_PAGES)
    exit(-1);
  
  if(p->swapFile!=0 && num_pages > MAX_PSYC_PAGES && p->sz > oldSZ){
    swap_num_pages(p,num_pages,oldSZ);
  }
  #endif
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
fork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  if((np = allocproc()) == 0){
    return -1;
  }

  // Copy user memory from parent to child.
  if(uvmcopy(p->pagetable, np->pagetable, p->sz) < 0){
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for(i = 0; i < NOFILE; i++)
    if(p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);


  //task2
  //here we can check the pid also this to checks are correct 
  //check if not the sh or the init process
  // Allocate a swap file
  if(strncmp(p->name, "init", 5) != 0 && strncmp(p->name, "sh", 3) != 0){
    if(createSwapFile(np) != 0){
      acquire(&np->lock);
      freeproc(np);
      release(&np->lock);
      return 0;
    }
  }
  //copy the pages in the swap file of parent process to
  //the new process swap file  
  if(p->swapFile!=0 && np->swapFile !=0){
    int r,w;
    for(int i=0;i<MAX_TOTAL_PAGES - MAX_PSYC_PAGES ;i++){
      if(p->TLP_pages[i].used_page == 1){
        char* buffer = (char*) kalloc();
        if(buffer == 0){
          removeSwapFile(np);
          acquire(&np->lock);
          freeproc(np);
          release(&np->lock);
          return 0;
        }
      np->TLP_pages[i].used_page = p->TLP_pages[i].used_page;
      r=readFromSwapFile(p, buffer, p->TLP_pages[i].offset, p->TLP_pages[i].size);
      w=writeToSwapFile(np, buffer, np->TLP_pages[i].offset, np->TLP_pages[i].size);
      if(r==-1 ||w ==-1)
        panic("can not copy the swap file to the new process :(");
      kfree((void *) buffer);
      }

    }
  }




  acquire(&np->lock);
  np->state = RUNNABLE;
  release(&np->lock);

  return pid;
}

// Pass p's abandoned children to init.
// Caller must hold wait_lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for(pp = proc; pp < &proc[NPROC]; pp++){
    if(pp->parent == p){
      pp->parent = initproc;
      wakeup(initproc);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
exit(int status)
{
  struct proc *p = myproc();

  if(p == initproc)
    panic("init exiting");

  // Close all open files.
  for(int fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd]){
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }
  //task2
  // remove swap file
  //the process with id 1 and 2 will not be
  //problem becouse if the the process don't
  //have a swap file it will just return -1
  removeSwapFile(p);
  p->swapFile = 0;


  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&wait_lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup(p->parent);
  
  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
wait(uint64 addr)
{
  struct proc *pp;
  int havekids, pid;
  struct proc *p = myproc();

  acquire(&wait_lock);

  for(;;){
    // Scan through table looking for exited children.
    havekids = 0;
    for(pp = proc; pp < &proc[NPROC]; pp++){
      if(pp->parent == p){
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if(pp->state == ZOMBIE){
          // Found one.
          pid = pp->pid;
          if(addr != 0 && copyout(p->pagetable, addr, (char *)&pp->xstate,
                                  sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return pid;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any children.
    if(!havekids || killed(p)){
      release(&wait_lock);
      return -1;
    }
    
    // Wait for a child to exit.
    sleep(p, &wait_lock);  //DOC: wait-sleep
  }
}

// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();
  
  c->proc = 0;
  for(;;){
    // Avoid deadlock by ensuring that devices can interrupt.
    intr_on();

    for(p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if(p->state == RUNNABLE) {
        // Switch to chosen process.  It is the process's job
        // to release its lock and then reacquire it
        // before jumping back to us.
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        // Process is done running for now.
        // It should have changed its p->state before coming back.
        c->proc = 0;
      }
      release(&p->lock);
    }
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if(!holding(&p->lock))
    panic("sched p->lock");
  if(mycpu()->noff != 1)
    panic("sched locks");
  if(p->state == RUNNING)
    panic("sched running");
  if(intr_get())
    panic("sched interruptible");

  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
  static int first = 1;

  // Still holding p->lock from scheduler.
  release(&myproc()->lock);

  if (first) {
    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    first = 0;
    fsinit(ROOTDEV);
  }

  usertrapret();
}

// Atomically release lock and sleep on chan.
// Reacquires lock when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();
  
  // Must acquire p->lock in order to
  // change p->state and then call sched.
  // Once we hold p->lock, we can be
  // guaranteed that we won't miss any wakeup
  // (wakeup locks p->lock),
  // so it's okay to release lk.

  acquire(&p->lock);  //DOC: sleeplock1
  release(lk);

  // Go to sleep.
  p->chan = chan;
  p->state = SLEEPING;

  sched();

  // Tidy up.
  p->chan = 0;

  // Reacquire original lock.
  release(&p->lock);
  acquire(lk);
}

// Wake up all processes sleeping on chan.
// Must be called without any p->lock.
void
wakeup(void *chan)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    if(p != myproc()){
      acquire(&p->lock);
      if(p->state == SLEEPING && p->chan == chan) {
        p->state = RUNNABLE;
      }
      release(&p->lock);
    }
  }
}

// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
kill(int pid)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->pid == pid){
      p->killed = 1;
      if(p->state == SLEEPING){
        // Wake process from sleep().
        p->state = RUNNABLE;
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

void
setkilled(struct proc *p)
{
  acquire(&p->lock);
  p->killed = 1;
  release(&p->lock);
}

int
killed(struct proc *p)
{
  int k;
  
  acquire(&p->lock);
  k = p->killed;
  release(&p->lock);
  return k;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if(user_dst){
    return copyout(p->pagetable, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if(user_src){
    return copyin(p->pagetable, dst, src, len);
  } else {
    memmove(dst, (char*)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused",
  [USED]      "used",
  [SLEEPING]  "sleep ",
  [RUNNABLE]  "runble",
  [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  struct proc *p;
  char *state;

  printf("\n");
  for(p = proc; p < &proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    printf("%d %s %s", p->pid, state, p->name);
    printf("\n");
  }
}

//task2

void
change_between_pages(struct proc* p,pte_t* swap_pte,pte_t* new_pte,uint64 location)
{
  char *buffer=(char *) kalloc();
  //check if there a memory are left
  if(buffer == 0)
    panic("there is no place in the memory :(");

  //git the index if the pte page
  int index = (*swap_pte >> PGSHIFT);
  //git exit this pte from the swap page
  int r= readFromSwapFile(p, buffer, p->TLP_pages[index].offset, p->TLP_pages[index].size);

  if(r == -1){
    kfree(buffer);
    panic("failed to read from swap file :(");
  }
  //don't use the page in the swap file 
  p->TLP_pages[index].used_page = 0;
  //setting flags
  *swap_pte = PA2PTE((uint64) buffer) | PTE_FLAGS(*swap_pte);
  //turn on its PTE_A and PTE_PG
  //set the falg of scfifo
  *swap_pte &= ~(PTE_PG | PTE_A);
  *swap_pte |= PTE_V;

  //task3
  #if SWAP_ALGO ==NFUA
    p->nfua_counter[location]=0;
  #elif SWAP_ALGO ==LAPA
    p->lapa_counter[location] = 0xFFFFFFFF;
  #endif

  add_page_to_tlp(p, new_pte);
  
}

//this function add the page in to the swap file
void
add_page_to_tlp(struct proc* p,pte_t* new_pte)
{
  //here we will do the last task 
  if(p->swapFile == 0)
    panic("there is no swap file for the process :(");
  
  for(int i = 0; i < MAX_TOTAL_PAGES - MAX_PSYC_PAGES; i++){
    if(p->TLP_pages[i].used_page == 0){
      p->TLP_pages[i].used_page = 1;
      //add the page to tlp/swap file
      int w=writeToSwapFile(p, (char *) PTE2PA(*new_pte), p->TLP_pages[i].offset, p->TLP_pages[i].size);
      
      if(w<0)
        panic("can't write to the swap file :(");

      kfree((void *) PTE2PA(*new_pte));
      //turn off all the flags of the page becouse we delete it 
      //return to it to reblace it with p->total_array[i].offset
      *new_pte = (i << PGSHIFT) | PTE_FLAGS(*new_pte);
      *new_pte &= ~PTE_V;
      //turn on
      *new_pte |= PTE_PG;
      return;
    }
  }
  panic("con't swap the pages in :(");
}

//this function find how match pages we need to put in the swap file after the incremant
//of the page sz of the process

#if SWAP_ALGO !=NONE
void            
swap_num_pages(struct proc* p,uint64 num_pages,uint64 old_sz)
{
   uint64 start_from;
  uint64 num_old_pages= PGROUNDUP(old_sz)/PGSIZE;

  //if we have then MAX_PSYC_PAGES
  if(num_old_pages > MAX_PSYC_PAGES){
      num_pages = num_pages - num_old_pages;
      start_from = PGROUNDUP(old_sz);
    } else {
      num_pages = num_pages - MAX_PSYC_PAGES;
      start_from = MAX_PSYC_PAGES * PGSIZE;
    }
    choice_pages_to_tlp(p, start_from, num_pages);
}
#endif
//this function choice a page from the phisck to the swap file
void            
choice_pages_to_tlp(struct proc* p ,uint64 va_start,uint64 num_pages)
{
  // uint64 index, address;

  while(num_pages > 0){

    pte_t *pte = walk(p->pagetable, va_start, 0);

    if(pte == 0)
      panic("There is no address of the pte in page table :(");

    //if the page is not present put it swapped out
    if((*pte & PTE_V) == 0 && (*pte & PTE_PG) != 0)
      panic("the pte is swapped :(");

    //if the page is legale
    if((*pte & PTE_V) == 0)
      panic("the page not mapped :(");

    if(PTE_FLAGS(*pte) == PTE_V)
      panic("the page not a leaf :(");

    //the page is not from the user pages
    if((*pte & PTE_U) == 0)
      panic("the page  non-user page :(");

    add_page_to_tlp(p, pte);

    va_start+=PGSIZE;
    num_pages-=1;
  }
}

//this function is call from the vm.c
//this function exit this page from swapfile
void
remove_page(struct proc *p, pagetable_t pagetable, uint64 location)
{
  if(p->pagetable == pagetable && p->TLP_pages[location].used_page){
    p->TLP_pages[location].used_page = 0;
  }
}

//task3
#if SWAP_ALGO == NFUA
pte_t*
nfua_pta(struct proc* p)
{
  pte_t* pte;
  int min=0,i=1;
  //think to add it in the clock tick
  nfua_tick(p);
  for(uint64 size=PGSIZE ; size < PGROUNDUP(p->sz);size+=PGSIZE){
    pte = walk(p->pagetable , size , 0);
    if(pte !=0 && (*pte & PTE_V)!=0 && (*pte & PTE_U)!=0){
      if(p->nfua_counter[min] > p->nfua_counter[i])
        min=i;
    }
    i++;
  }
  pte = walk(p->pagetable,min*PGSIZE,0);
  return pte;
}

void
nfua_tick(struct proc* p)
{
  int i=0;
  for(uint64 size = 0;size < PGROUNDUP(p->sz);size+=PGSIZE){
    pte_t* pte = walk(p->pagetable,size,0);
    if(pte!=0 && (*pte & PTE_V)!=0 && (*pte & PTE_U)!=0){
      p->nfua_counter[i] >>=1;
      if((*pte & PTE_A)!=0){
        //put in the msb the pit 1 
        p->nfua_counter[i] |=1 << (sizeof(p->nfua_counter[i])*8-1);
      }
    }
    i++;
  }
}
#endif

#if SWAP_ALGO == LAPA
pte_t* 
lapa_pta(struct proc* p)
{
  pte_t* pte;
  int min=0,i=1;
  lapa_tick(p);
  for(uint64 size=0;size<PGROUNDUP(p->sz);size+=PGSIZE){
    pte=walk(p->pagetable,size,0);
    if(pte!=0 && (*pte & PTE_V)!=0 &&(*pte & PTE_U)!=0){
      uint count1=value_count_lapa(p->lapa_counter[min]);
      uint count2=value_count_lapa(p->lapa_counter[i]);
      if(count1 >count2 ||(count1==count2 && p->lapa_counter[min]>p->lapa_counter[i]))
        min =i;
    }
    i++;
  }
  pte=walk(p->pagetable,min*PGSIZE,0);
  return pte;
}

void
lapa_tick(struct proc* p)
{
  int i=0;
  for(uint64 size = 0;size < PGROUNDUP(p->sz);size+=PGSIZE){
    pte_t* pte = walk(p->pagetable,size,0);
    if(pte!=0 && (*pte & PTE_V)!=0 && (*pte & PTE_U)!=0){
      p->lapa_counter[i] >>=1;
      if((*pte & PTE_A)!=0){
        //put in the msb the pit 1 
        p->lapa_counter[i] |=1 << (sizeof(p->lapa_counter[i])*8-1);
      }
    }
    i++;
  }
}

uint 
value_count_lapa(uint32 value)
{
  uint i=0;
  while(value!=0){
    i+= value & 1;
    //divid by 2
    value >>=1;
  }
  return i;
}
#endif 

#if SWAP_ALGO == SCFIFO

pte_t*
scfifo_pte(struct proc* p)
{
  for(;;p->start+=PGSIZE){
    if(p->start > p->sz)
      p->start = 0;
    pte_t* pte =walk(p->pagetable,p->start,0);
    if(pte!=0 &&(*pte & PTE_V)!=0 && (*pte & PTE_U)!=0){
      if((*pte & PTE_A)==0)
        return pte;
      //give the page another chance
      else if((*pte & PTE_A)!=0){
        *pte &= ~PTE_A; 
      }
    }
    
  }
}
#endif