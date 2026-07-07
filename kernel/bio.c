// Buffer cache.
//
// The buffer cache is a linked list of buf structures holding
// cached copies of disk block contents.  Caching disk blocks
// in memory reduces the number of disk reads and also provides
// a synchronization point for disk blocks used by multiple processes.
//
// Interface:
// * To get a buffer for a particular disk block, call bread.
// * After changing buffer data, call bwrite to write it to disk.
// * When done with the buffer, call brelse.
// * Do not use the buffer after calling brelse.
// * Only one process at a time can use a buffer,
//     so do not keep them longer than necessary.


#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"
#include "buf.h"

#define NUM_SIMULATED_DISKS 4
#define SIMULATED_DISK_SIZE 2000

int raid_policy = 0;
int failed_disk= -1;

static uint
get_physical_block(uint disk, uint block)
{
  return (disk * SIMULATED_DISK_SIZE) + block;
}



struct {
  struct spinlock lock;
  struct buf buf[NBUF];
  
  // Linked list of all buffers, through prev/next.
  // Sorted by how recently the buffer was used.
  // head.next is most recent, head.prev is least.
  struct buf head;
} bcache;

void
binit(void)
{
  struct buf *b;
  
  initlock(&bcache.lock, "bcache");
  
  // Create linked list of buffers
  bcache.head.prev = &bcache.head;
  bcache.head.next = &bcache.head;
  for(b = bcache.buf; b < bcache.buf+NBUF; b++){
    b->next = bcache.head.next;
    b->prev = &bcache.head;
    initsleeplock(&b->lock, "buffer");
    bcache.head.next->prev = b;
    bcache.head.next = b;
  }
}

// Look through buffer cache for block on device dev.
// If not found, allocate a buffer.
// In either case, return locked buffer.
static struct buf*
bget(uint dev, uint blockno)
{
  struct buf *b;
  
  acquire(&bcache.lock);
  
  // Is the block already cached?
  for(b = bcache.head.next; b != &bcache.head; b = b->next){
    if(b->dev == dev && b->blockno == blockno){
      b->refcnt++;
      release(&bcache.lock);
      acquiresleep(&b->lock);
      return b;
    }
  }
  
  // Not cached.
  // Recycle the least recently used (LRU) unused buffer.
  for(b = bcache.head.prev; b != &bcache.head; b = b->prev){
    if(b->refcnt == 0) {
      b->dev = dev;
      b->blockno = blockno;
      b->valid = 0;
      b->refcnt = 1;
      release(&bcache.lock);
      acquiresleep(&b->lock);
      return b;
    }
  }
  panic("bget: no buffers");
}

// Return a locked buf with the contents of the indicated block.
struct buf*
bread(uint dev, uint blockno)
{
  struct buf *b;
  
  b = bget(dev, blockno);
  if(!b->valid) {
    virtio_disk_rw(b, 0);
    b->valid = 1;
  }
  return b;
}

// Write b's contents to disk.  Must be locked.
void
bwrite(struct buf *b)
{
  if(!holdingsleep(&b->lock))
  panic("bwrite");
  virtio_disk_rw(b, 1);
}

// Release a locked buffer.
// Move to the head of the most-recently-used list.
void
brelse(struct buf *b)
{
  if(!holdingsleep(&b->lock))
  panic("brelse");
  
  releasesleep(&b->lock);
  
  acquire(&bcache.lock);
  b->refcnt--;
  if (b->refcnt == 0) {
    // no one is waiting for it.
    b->next->prev = b->prev;
    b->prev->next = b->next;
    b->next = bcache.head.next;
    b->prev = &bcache.head;
    bcache.head.next->prev = b;
    bcache.head.next = b;
  }
  
  release(&bcache.lock);
}

void
bpin(struct buf *b) {
  acquire(&bcache.lock);
  b->refcnt++;
  release(&bcache.lock);
}

void
bunpin(struct buf *b) {
  acquire(&bcache.lock);
  b->refcnt--;
  release(&bcache.lock);
}

static void
map_raid0(uint logical_block, uint *target_disk, uint *target_block)
{
  *target_disk = logical_block % NUM_SIMULATED_DISKS;
  *target_block = logical_block / NUM_SIMULATED_DISKS;
}

static void
map_raid1(uint logical_block, uint *primary_disk, uint *secondary_disk, uint *target_block)
{
  uint mirror_pair = logical_block % 2; 
  if (mirror_pair == 0) {
    *primary_disk = 0;
    *secondary_disk = 1;
  } else {
    *primary_disk = 2;
    *secondary_disk = 3;
  }
  *target_block = logical_block / 2;
}

static void
map_raid5(uint logical_block, uint *target_disk, uint *parity_disk, uint *target_block)
{
  uint num_data_disks = NUM_SIMULATED_DISKS - 1; 
  
  uint stripe = logical_block / num_data_disks;
  *parity_disk = stripe % NUM_SIMULATED_DISKS;
  
  uint data_index = logical_block % num_data_disks;
  
  *target_disk = data_index;
  if (*target_disk >= *parity_disk) {
    (*target_disk)++;
  }
  
  *target_block = stripe;
}


void
raid_bwrite(uint logical_block, uchar *data)
{
  uint disk, block, physical_block;
  struct buf *b;

  if (raid_policy == 0) {
    map_raid0(logical_block, &disk, &block);
    
    if (disk != failed_disk) {
      physical_block = get_physical_block(disk, block);
      b = bread(1, physical_block);
      memmove(b->data, data, BSIZE);
      bwrite(b);
      brelse(b);
    }
  } 
  else if (raid_policy == 1) {
    uint primary_disk, secondary_disk;
    map_raid1(logical_block, &primary_disk, &secondary_disk, &block);
    
    if (primary_disk != failed_disk) {
      physical_block = get_physical_block(primary_disk, block);
      b = bread(1, physical_block);
      memmove(b->data, data, BSIZE);
      bwrite(b);
      brelse(b);
    }
    

    if (secondary_disk != failed_disk) {
      physical_block = get_physical_block(secondary_disk, block);
      b = bread(1, physical_block);
      memmove(b->data, data, BSIZE);
      bwrite(b);
      brelse(b);
    }
  }
  else if (raid_policy == 5) {
    uint target_disk, parity_disk;
    map_raid5(logical_block, &target_disk, &parity_disk, &block);
    
    if (target_disk != failed_disk) {
      physical_block = get_physical_block(target_disk, block);
      b = bread(1, physical_block);
      memmove(b->data, data, BSIZE);
      bwrite(b);
      brelse(b);
    }
    
    uchar new_parity[BSIZE];
    memset(new_parity, 0, BSIZE);
    
    for (int i = 0; i < NUM_SIMULATED_DISKS; i++) {
      if (i == parity_disk) continue; 
      if (i == failed_disk) {
        if (i == target_disk) {
          // If the broken disk is the one we are updating, we already 
          // know its new data XOR it directly from the function argument.
          for (int j = 0; j < BSIZE; j++) {
            new_parity[j] ^= data[j];
          }
        }
        continue; 
      }
      
      // Healthy disk
      struct buf *temp_b = bread(1, get_physical_block(i, block));
      for (int j = 0; j < BSIZE; j++) {
        new_parity[j] ^= temp_b->data[j]; 
      }
      brelse(temp_b);
    }
    
    if (parity_disk != failed_disk) {
      physical_block = get_physical_block(parity_disk, block);
      b = bread(1, physical_block);
      memmove(b->data, new_parity, BSIZE);
      bwrite(b);
      brelse(b);
    }
  }
}

void
raid_bread(uint logical_block, uchar *data)
{
  uint disk, block, physical_block;
  struct buf *b;

  if (raid_policy == 0) {
    map_raid0(logical_block, &disk, &block);
    physical_block = get_physical_block(disk, block);
    
    b = bread(1, physical_block);
    memmove(data, b->data, BSIZE);
    brelse(b);
  } 
  else if (raid_policy == 1) {
    uint primary_disk, secondary_disk;
    map_raid1(logical_block, &primary_disk, &secondary_disk, &block);
    
    uint read_disk = primary_disk;
    if (failed_disk != -1 && failed_disk == primary_disk) {
      read_disk = secondary_disk; 
    }
    
    physical_block = get_physical_block(read_disk, block);
    b = bread(1, physical_block);
    memmove(data, b->data, BSIZE);
    brelse(b);
  }

  else if (raid_policy == 5) {
    uint target_disk, parity_disk;
    map_raid5(logical_block, &target_disk, &parity_disk, &block);
    
    if (failed_disk != -1 && failed_disk == target_disk) {
      
      memset(data, 0, BSIZE); 
      for (int d = 0; d < NUM_SIMULATED_DISKS; d++) {
        if (d == target_disk) {
          continue; 
        }
        
        physical_block = get_physical_block(d, block);
        struct buf *temp_b = bread(1, physical_block);
        
        for (int i = 0; i < BSIZE; i++) {
          data[i] ^= temp_b->data[i];
        }
        
        brelse(temp_b);
      }
    } 
    else {
      physical_block = get_physical_block(target_disk, block);
      b = bread(1, physical_block);
      memmove(data, b->data, BSIZE);
      brelse(b);
    }
  }
}
