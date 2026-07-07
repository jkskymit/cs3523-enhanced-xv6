#include "kernel/types.h"
#include "user/user.h"

#define ALLOC_PAGES 1024
#define PAGE_SIZE 4096

static char *
lazy_alloc(int nbytes)
{
  return (char *)sbrklazy(nbytes);
}

static void
print_vmstats_short(void)
{
  struct vmstats s;
  getvmstats(getpid(), &s);
  printf("[stats] disk_r=%d disk_w=%d faults=%d evicted=%d swapin=%d\n", s.disk_reads, s.disk_writes, s.page_faults, s.pages_evicted, s.pages_swapped_in);
}

static int
write_verify(char *mem, int npages, int random)
{
  for (int i = 0; i < npages; i++) {
    char *page = mem + (i * PAGE_SIZE);
    for (int b = 0; b < PAGE_SIZE; b++){
      page[b] = (char)((i * 7 + b + random) & 0xFF);
    }
  }

  int mismatches = 0;
  for (int i = 0; i < npages; i++){
    char *page = mem + (i * PAGE_SIZE);
    for (int b = 0; b < PAGE_SIZE; b++){
      char expected = (char)((i * 7 + b + random) & 0xFF);
      if (page[b] != expected){
        mismatches++;
        printf("MISMATCH page=%d byte=%d got=%d exp=%d\n", i, b, (int)(unsigned char)page[b], (int)(unsigned char)expected);
      }
    }
  }

  return mismatches;
}

// TEST: RAID 0
static void
test_raid0(void)
{
  printf("\n=== RAID 0: Striping ===\n");

  if (setraid(0) < 0){
    printf("setraid failed\n");
    exit(1);
  }

  if (setdisksched(0) < 0){
    printf("setdisksched failed\n");
    exit(1);
  }

  int pid = fork();
  if (pid < 0){
    printf("fork failed\n");
    exit(1);
  }

  if (pid == 0){
    char *mem = lazy_alloc(ALLOC_PAGES * PAGE_SIZE);
    if (mem == (char *)-1){
      printf("sbrk failed\n");
      exit(1);
    }

    int mismatches = write_verify(mem, ALLOC_PAGES, 11);
    print_vmstats_short();
    if (mismatches == 0){
      printf("PASS: RAID 0 - all %d pages verified\n", ALLOC_PAGES);
    }
    else{
      printf("FAIL: RAID 0 - %d mismatches\n", mismatches);
    }

    exit(mismatches == 0 ? 0 : 1);
  }

  int status;
  wait(&status);
}

// TEST: RAID 1
static void
test_raid1_normal(void)
{
  printf("\n=== RAID 1: Mirroring (no failure) ===\n");

  if (setraid(1) < 0){
    printf("setraid failed\n");
    exit(1);
  }

  int pid = fork();
  if (pid < 0){
    printf("fork failed\n");
    exit(1);
  }

  if (pid == 0){
    char *mem = lazy_alloc(ALLOC_PAGES * PAGE_SIZE);
    if (mem == (char *)-1){
      printf("sbrk failed\n");
      exit(1);
    }

    int mismatches = write_verify(mem, ALLOC_PAGES, 22);
    print_vmstats_short();
    if (mismatches == 0){
      printf("PASS: RAID 1 (no failure) - all pages correct\n");
    }
    else{
      printf("FAIL: RAID 1 - %d mismatches\n", mismatches);
    }

    exit(mismatches == 0 ? 0 : 1);
  }

  int status;
  wait(&status);
}

static void
test_raid1_with_failure(int failed_disk)
{
  printf("\n=== RAID 1: Mirroring (disk %d failed) ===\n", failed_disk);

  if (setraid(1) < 0){
    printf("setraid failed\n");
    exit(1);
  }

  if (setdiskfault(failed_disk) < 0){
    printf("setdiskfault failed\n");
    exit(1);
  }

  int pid = fork();
  if (pid < 0){
    printf("fork failed\n");
    exit(1);
  }

  if (pid == 0){
    char *mem = lazy_alloc(ALLOC_PAGES * PAGE_SIZE);
    if (mem == (char *)-1){
      printf("sbrk failed\n");
      exit(1);
    }

    for (int i = 0; i < ALLOC_PAGES; i++){
      char *page = mem + (i * PAGE_SIZE);
      for (int b = 0; b < PAGE_SIZE; b++){
        page[b] = (char)((i * 13 + b + 33) & 0xFF);
      }
    }

    int mismatches = 0;
    for (int i = 0; i < ALLOC_PAGES; i++){
      char *page = mem + (i * PAGE_SIZE);
      for (int b = 0; b < PAGE_SIZE; b++){
        char expected = (char)((i * 13 + b + 33) & 0xFF);
        if (page[b] != expected){
          mismatches++;
        }
      }
    }

    print_vmstats_short();
    if (mismatches == 0){
      printf("PASS: RAID 1 failover - all pages reconstructed from mirror\n");
    }
    else{
      printf("FAIL: RAID 1 failover - %d mismatches\n", mismatches);
    }

    exit(mismatches == 0 ? 0 : 1);
  }

  int status;
  wait(&status);

  setdiskfault(-1);
}

static void
test_raid5_normal(void)
{
  printf("\n=== RAID 5: Parity striping (no failure) ===\n");

  if (setraid(5) < 0){
    printf("setraid failed\n");
    exit(1);
  }

  int pid = fork();
  if (pid < 0){
    printf("fork failed\n");
    exit(1);
  }

  if (pid == 0){
    char *mem = lazy_alloc(ALLOC_PAGES * PAGE_SIZE);
    if (mem == (char *)-1){
      printf("sbrk failed\n");
      exit(1);
    }

    int mismatches = write_verify(mem, ALLOC_PAGES, 44);
    print_vmstats_short();
    if (mismatches == 0){
      printf("PASS: RAID 5 (no failure) - all pages correct\n");
    }
    else{
      printf("FAIL: RAID 5 - %d mismatches\n", mismatches);
    }

    exit(mismatches == 0 ? 0 : 1);
  }

  int status;
  wait(&status);
}

static void
test_raid5_reconstruction(int failed_disk)
{
  printf("\n=== RAID 5: Reconstruction with disk %d failed ===\n", failed_disk);

  if (setraid(5) < 0){
    printf("setraid failed\n");
    exit(1);
  }

  if (setdiskfault(failed_disk) < 0){
    printf("setdiskfault failed\n");
    exit(1);
  }

  int pid = fork();
  if (pid < 0){
    printf("fork failed\n");
    exit(1);
  }

  if (pid == 0){
    char *mem = lazy_alloc(ALLOC_PAGES * PAGE_SIZE);
    if (mem == (char *)-1){
      printf("sbrk failed\n");
      exit(1);
    }

    for (int i = 0; i < ALLOC_PAGES; i++){
      char *page = mem + (i * PAGE_SIZE);
      for (int b = 0; b < PAGE_SIZE; b++){
        page[b] = (char)((i * 17 + b + 55) & 0xFF);
      }
    }

    int mismatches = 0;
    for (int i = 0; i < ALLOC_PAGES; i++){
      char *page = mem + (i * PAGE_SIZE);
      for (int b = 0; b < PAGE_SIZE; b++){
        char expected = (char)((i * 17 + b + 55) & 0xFF);
        if (page[b] != expected){
          mismatches++;
          if (mismatches <= 3){
            printf("MISMATCH page=%d byte=%d got=%d exp=%d\n", i, b, (int)(unsigned char)page[b], (int)(unsigned char)expected);
          }
        }
      }
    }

    print_vmstats_short();
    if (mismatches == 0){
      printf("PASS: RAID 5 reconstruction (disk %d failed) - all data restored\n", failed_disk);
    }
    else{
      printf("FAIL: RAID 5 reconstruction - %d mismatches\n", mismatches);
    }

    exit(mismatches == 0 ? 0 : 1);
  }

  int status;
  wait(&status);

  setdiskfault(-1);
}

int
main(void)
{
  printf("==========================================\n");
  printf("  PA4 RAID Verification Test\n");
  printf("==========================================\n");

  // Run only one RAID policy at a time, else errors may ocur due to changing of RAID policy mid-run
  // RAID 0
  test_raid0();
  
  // RAID 1
  test_raid1_normal();
  test_raid1_with_failure(0);   // disk 0 is the primary of pair {0,1}
  test_raid1_with_failure(2);   // disk 2 is the primary of pair {2,3}

  // RAID 5
  test_raid5_normal();
  test_raid5_reconstruction(0);  // failed disk = 0
  test_raid5_reconstruction(1);  // failed disk = 1
  test_raid5_reconstruction(2);  // failed disk = 2
  test_raid5_reconstruction(3);  // failed disk = 3

  printf("\n==========================================\n");
  printf("  raidtest done.\n");
  printf("==========================================\n");
  exit(0);
}