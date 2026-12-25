#define _GNU_SOURCE
/*
 * vmm64.c — Minimal 64-Bit Long Mode Type-2 Hypervisor using Linux /dev/kvm
 * Author: Avinaba Maity (github.com/devil-monarch/tiny-kvm-vmm)
 *
 * Demonstrates:
 *  - Full 4-level x86-64 guest paging (PML4 -> PDPT -> PD -> PT)
 *  - Non-identity VA->GPA remapping (VA 0x20080 -> GPA 0x1080 via PT[32])
 *  - Configuring CR0, CR3, CR4 (PAE), EFER (LME|LMA), and 64-bit CS/DS/SS
 *  - Running native x86-64 guest code with COM1 KVM_EXIT_IO & KVM_EXIT_HLT
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define GUEST_MEM_SIZE   0x10000U   /* 64 KB guest physical RAM (16 x 4 KB pages) */
#define GUEST_CODE_ADDR  0x1000U    /* Guest entry RIP */
#define GUEST_STR_GPA    0x1080U    /* Physical location of guest banner */
#define GUEST_STR_VA     0x20080U   /* Non-identity VA mapped via PT[32] -> 0x1000 */
#define GUEST_STACK_TOP  0xF000U

/* 4-Level Page Table Guest Physical Addresses */
#define PML4_ADDR        0x2000U
#define PDPT_ADDR        0x3000U
#define PD_ADDR          0x4000U
#define PT_ADDR          0x5000U

/* Page Table Entry Flags */
#define PTE_PRESENT      (1ULL << 0)
#define PTE_RW           (1ULL << 1)

/* x86-64 Control Register & EFER Bits */
#define CR0_PE           (1ULL << 0)
#define CR0_MP           (1ULL << 1)
#define CR0_ET           (1ULL << 4)
#define CR0_NE           (1ULL << 5)
#define CR0_WP           (1ULL << 16)
#define CR0_AM           (1ULL << 18)
#define CR0_PG           (1ULL << 31)
#define CR4_PAE          (1ULL << 5)
#define EFER_LME         (1ULL << 8)
#define EFER_LMA         (1ULL << 10)

#define SERIAL_COM1      0x03F8U

static void die(const char *msg) {
    perror(msg);
    exit(EXIT_FAILURE);
}

/*
 * 64-Bit Long Mode x86-64 Guest Machine Code (loaded at VA/GPA 0x1000):
 *   0x1000: BA F8 03 00 00                mov edx, 0x03F8         ; COM1 UART port
 *   0x1005: BE 80 00 02 00                mov esi, 0x00020080     ; RSI = VA 0x20080 (PT[32] -> GPA 0x1080)
 * .loop (0x100A):
 *   0x100A: AC                            lodsb                   ; al = [rsi++]
 *   0x100B: 84 C0                         test al, al             ; null terminator?
 *   0x100D: 74 03                         jz .done (0x1012)
 *   0x100F: EE                            out dx, al              ; triggers KVM_EXIT_IO
 *   0x1010: EB F8                         jmp .loop (0x100A)
 * .done (0x1012):
 *   0x1012: 48 B8 37 13 00 00 BE BA FE CA mov rax, 0xCAFEBABE00001337
 *   0x101C: F4                            hlt                     ; triggers KVM_EXIT_HLT
 */
static const uint8_t GUEST64_CODE[] = {
    0xBA, 0xF8, 0x03, 0x00, 0x00,
    0xBE, 0x80, 0x00, 0x02, 0x00,
    0xAC,
    0x84, 0xC0,
    0x74, 0x03,
    0xEE,
    0xEB, 0xF8,
    0x48, 0xB8, 0x37, 0x13, 0x00, 0x00, 0xBE, 0xBA, 0xFE, 0xCA,
    0xF4
};

static const char GUEST64_MSG[] =
    "Hello from 64-Bit Long Mode Ring 0! [VA 0x20080 -> GPA 0x1080 via 4-Level Paging]\n";

static void setup_long_mode_paging(uint8_t *guest_mem) {
    uint64_t *pml4 = (uint64_t *)(void *)(guest_mem + PML4_ADDR);
    uint64_t *pdpt = (uint64_t *)(void *)(guest_mem + PDPT_ADDR);
    uint64_t *pd   = (uint64_t *)(void *)(guest_mem + PD_ADDR);
    uint64_t *pt   = (uint64_t *)(void *)(guest_mem + PT_ADDR);

    pml4[0] = PDPT_ADDR | PTE_PRESENT | PTE_RW;
    pdpt[0] = PD_ADDR   | PTE_PRESENT | PTE_RW;
    pd[0]   = PT_ADDR   | PTE_PRESENT | PTE_RW;

    /* Identity-map all 16 pages of our 64 KB guest physical RAM (0x0000..0xFFFF) */
    for (uint64_t i = 0; i < (GUEST_MEM_SIZE / 0x1000U); i++) {
        pt[i] = (i * 0x1000ULL) | PTE_PRESENT | PTE_RW;
    }

    /* Non-identity alias: map VA 0x20000..0x20FFF (PT[32]) -> GPA 0x1000..0x1FFF */
    pt[GUEST_STR_VA >> 12] = (GUEST_STR_GPA & ~0xFFFULL) | PTE_PRESENT | PTE_RW;
}

static void configure_long_mode_sregs(int vcpu_fd) {
    struct kvm_sregs sregs;
    if (ioctl(vcpu_fd, KVM_GET_SREGS, &sregs) < 0) die("KVM_GET_SREGS");

    sregs.cr3  = PML4_ADDR;
    sregs.cr4  = CR4_PAE;
    sregs.cr0  = CR0_PE | CR0_MP | CR0_ET | CR0_NE | CR0_WP | CR0_AM | CR0_PG;
    sregs.efer = EFER_LME | EFER_LMA;

    struct kvm_segment seg = {
        .base     = 0,
        .limit    = 0xFFFFFFFFU,
        .selector = 0x08,
        .present  = 1,
        .type     = 11, /* Code: execute, read, accessed */
        .dpl      = 0,
        .db       = 0,  /* Must be 0 in 64-bit Long Mode (L=1) */
        .s        = 1,
        .l        = 1,  /* 64-bit Long Mode active */
        .g        = 1,
    };
    sregs.cs = seg;

    seg.type     = 3;   /* Data: read/write, accessed */
    seg.selector = 0x10;
    seg.l        = 0;
    sregs.ds = sregs.es = sregs.fs = sregs.gs = sregs.ss = seg;

    if (ioctl(vcpu_fd, KVM_SET_SREGS, &sregs) < 0) die("KVM_SET_SREGS");
}

int main(void) {
    printf("[vmm64] Opening /dev/kvm...\n");
    int kvm_fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm_fd < 0) die("open(/dev/kvm)");

    if (ioctl(kvm_fd, KVM_GET_API_VERSION, NULL) != 12) {
        fprintf(stderr, "[vmm64] Unsupported KVM API version\n");
        return EXIT_FAILURE;
    }

    int vm_fd = ioctl(kvm_fd, KVM_CREATE_VM, (unsigned long)0);
    if (vm_fd < 0) die("KVM_CREATE_VM");

    uint8_t *guest_mem = mmap(NULL, GUEST_MEM_SIZE, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (guest_mem == MAP_FAILED) die("mmap(guest_mem)");

    /* Populate guest code, banner string, and 4-level x86-64 page tables */
    memcpy(guest_mem + GUEST_CODE_ADDR, GUEST64_CODE, sizeof(GUEST64_CODE));
    memcpy(guest_mem + GUEST_STR_GPA, GUEST64_MSG, sizeof(GUEST64_MSG));
    setup_long_mode_paging(guest_mem);

    struct kvm_userspace_memory_region region = {
        .slot            = 0,
        .flags           = 0,
        .guest_phys_addr = 0x0,
        .memory_size     = GUEST_MEM_SIZE,
        .userspace_addr  = (uint64_t)(uintptr_t)guest_mem
    };
    if (ioctl(vm_fd, KVM_SET_USER_MEMORY_REGION, &region) < 0) {
        die("KVM_SET_USER_MEMORY_REGION");
    }

    int vcpu_fd = ioctl(vm_fd, KVM_CREATE_VCPU, (unsigned long)0);
    if (vcpu_fd < 0) die("KVM_CREATE_VCPU");

    int mmap_size = ioctl(kvm_fd, KVM_GET_VCPU_MMAP_SIZE, NULL);
    if (mmap_size < (int)sizeof(struct kvm_run)) die("KVM_GET_VCPU_MMAP_SIZE");

    struct kvm_run *run = mmap(NULL, (size_t)mmap_size, PROT_READ | PROT_WRITE,
                               MAP_SHARED, vcpu_fd, 0);
    if (run == MAP_FAILED) die("mmap(kvm_run)");

    configure_long_mode_sregs(vcpu_fd);

    struct kvm_regs regs;
    memset(&regs, 0, sizeof(regs));
    regs.rip    = GUEST_CODE_ADDR;
    regs.rsp    = GUEST_STACK_TOP;
    regs.rflags = 0x2;
    if (ioctl(vcpu_fd, KVM_SET_REGS, &regs) < 0) die("KVM_SET_REGS");

    printf("[vmm64] Launching 64-bit vCPU (CR3=0x%04X, VA 0x%05X -> GPA 0x%04X)...\n",
           PML4_ADDR, GUEST_STR_VA, GUEST_STR_GPA);
    printf("[guest64-uart] ");
    fflush(stdout);

    unsigned long io_exits = 0;
    int running = 1;

    while (running) {
        if (ioctl(vcpu_fd, KVM_RUN, NULL) < 0) {
            if (errno == EINTR) continue;
            die("KVM_RUN");
        }

        switch (run->exit_reason) {
            case KVM_EXIT_IO:
                if (run->io.direction == KVM_EXIT_IO_OUT &&
                    run->io.port == SERIAL_COM1 &&
                    run->io.size == 1) {
                    char *data = (char *)run + run->io.data_offset;
                    for (uint32_t i = 0; i < run->io.count; i++) {
                        putchar(data[i]);
                    }
                    fflush(stdout);
                    io_exits++;
                } else {
                    fprintf(stderr, "\n[vmm64] Unhandled I/O port=0x%x\n", run->io.port);
                    running = 0;
                }
                break;

            case KVM_EXIT_HLT: {
                struct kvm_regs final_regs;
                if (ioctl(vcpu_fd, KVM_GET_REGS, &final_regs) < 0) die("KVM_GET_REGS");
                printf("[vmm64] KVM_EXIT_HLT caught! Clean 64-bit Long Mode shutdown.\n");
                printf("[vmm64] Telemetry -> IO Exits: %lu | RIP: 0x%llX | RAX: 0x%016llX\n",
                       io_exits,
                       (unsigned long long)final_regs.rip,
                       (unsigned long long)final_regs.rax);
                running = 0;
                break;
            }

            case KVM_EXIT_FAIL_ENTRY:
                fprintf(stderr, "\n[vmm64] KVM_EXIT_FAIL_ENTRY: reason=0x%llx\n",
                        (unsigned long long)run->fail_entry.hardware_entry_failure_reason);
                running = 0;
                break;

            default:
                fprintf(stderr, "\n[vmm64] Unexpected VM-Exit reason: %u\n", run->exit_reason);
                running = 0;
                break;
        }
    }

    munmap(run, (size_t)mmap_size);
    munmap(guest_mem, GUEST_MEM_SIZE);
    close(vcpu_fd);
    close(vm_fd);
    close(kvm_fd);
    return EXIT_SUCCESS;
}
