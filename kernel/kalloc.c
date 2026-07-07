#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"
#include "proc.h"

#define NFRAMES ((PHYSTOP - KERNBASE) / PGSIZE)

extern pte_t *walk(pagetable_t, uint64, int);

// The frame structure
struct frame {
  int in_use;           // 1 if currently in use by a user process, 0 otherwise
  struct proc *owner;   // Pointer to the process that owns this page
  uint64 va;            // The virtual address mapped to this frame
  int ref_bit;          // Reference bit used by the Clock algorithm
};

// The global frame table and a lock to protect it
struct {
  struct spinlock lock;
  struct frame entries[NFRAMES];
  int clock_hand;       // To keep track of where the Clock algorithm is pointing
} frame_table;

void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;

// void
// kinit()
// {
//   initlock(&kmem.lock, "kmem");
//   freerange(end, (void*)PHYSTOP);
// }

void
kinit()
{
  initlock(&kmem.lock, "kmem");
  
  initlock(&frame_table.lock, "frame_table");
  frame_table.clock_hand = 0;
  for(int i = 0; i < NFRAMES; i++) {
    frame_table.entries[i].in_use = 0;
    frame_table.entries[i].owner = 0;
    frame_table.entries[i].va = 0;
    frame_table.entries[i].ref_bit = 0;
  }
  
  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  p = (char*)PGROUNDUP((uint64)pa_start);
  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE)
    kfree(p);
}

// Free the page of physical memory pointed at by pa,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  int idx = pa_to_index((uint64)pa);
  acquire(&frame_table.lock);
  frame_table.entries[idx].in_use = 0;
  frame_table.entries[idx].owner = 0;
  frame_table.entries[idx].va = 0;
  frame_table.entries[idx].ref_bit = 0;
  release(&frame_table.lock);

  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  acquire(&kmem.lock);
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r) {
    kmem.freelist = r->next;
  }
  release(&kmem.lock);

  // If memory is full, run the Clock algorithm!
  if(r == 0) {
    r = (struct run*)evict_page(); // This will swap a page out and return its physical address
  }

  if(r){
    memset((char*)r, 5, PGSIZE); 
    
    int idx = pa_to_index((uint64)r);
    acquire(&frame_table.lock);
    frame_table.entries[idx].in_use = 1;
    frame_table.entries[idx].owner = 0; 
    frame_table.entries[idx].va = 0;
    frame_table.entries[idx].ref_bit = 0;
    release(&frame_table.lock);
  }
  return (void*)r;
}

void
set_frame_user_metadata(uint64 pa, struct proc *p, uint64 va)
{
  int idx = pa_to_index(pa);
  acquire(&frame_table.lock);
  if(frame_table.entries[idx].in_use == 1) {
    frame_table.entries[idx].owner = p;
    frame_table.entries[idx].va = va;
    frame_table.entries[idx].ref_bit = 1; 
  }
  release(&frame_table.lock);
}

// Convert physical address to frame table index
int pa_to_index(uint64 pa) {
  return (pa - KERNBASE) / PGSIZE;
}

// Finds a victim frame using a scheduler-aware Clock algorithm, 
// swaps it out, and returns the physical address
void*
evict_page(void)
{
  struct frame *victim = 0;
  int victim_idx = -1;

  acquire(&frame_table.lock);

  int worst_priority = -1; 
  for(int i = 0; i < NFRAMES; i++) {
    if(frame_table.entries[i].in_use && frame_table.entries[i].owner) {
      int level = frame_table.entries[i].owner->level;
      if(level > worst_priority) worst_priority = level;
    }
  }

  if (worst_priority == -1)
    panic("evict_page: No user pages available to evict");

  // The Clock Loop using Hardware PTE_A
  while(1) {
    victim_idx = frame_table.clock_hand;
    struct frame *f = &frame_table.entries[victim_idx];
    
    frame_table.clock_hand = (frame_table.clock_hand + 1) % NFRAMES;

    // Only consider active frames belonging to the worst priority processes
    if(f->in_use && f->owner && f->owner->level == worst_priority) {
      // Find the Page Table Entry for this frame
      // Inside your Clock loop:
      if(f->owner->pid<=2) continue;
      pte_t *pte = walk(f->owner->pagetable, f->va, 0);
      
      // If the page is somehow already invalid or missing, skip it
      if(!pte || !(*pte & PTE_V)) continue; 

      // Check Hardware Access Bit (PTE_A)
      if(*pte & PTE_A) {
        // Clear the hardware bit and move on
        *pte &= ~PTE_A; 
      } else {
        // No access bit set and it's lowest priority.
        victim = f;
        
        *pte |= PTE_S;  
        *pte &= ~PTE_V; 
        
        break; 
      }
    }
  }

  // Physical Eviction & Address Calculation
  uint64 pa = KERNBASE + ((uint64)victim_idx * PGSIZE);
  uint64 va = victim->va;
  struct proc *p = victim->owner;

  if (swap_out(p, va, pa) != 0) {
    panic("evict_page: swap_out failed");
  }

  p->resident_pages--;
  p->pages_evicted++;
  
  victim->in_use = 0;
  victim->owner = 0;
  victim->va = 0;
  victim->ref_bit = 0; 

  release(&frame_table.lock);

  return (void*)pa;
}
