/*
 * tiny-kvm-vmm — Minimal Type-2 x86 Hypervisor using the Linux /dev/kvm API
 * Author: Avinaba Maity (github.com/devil-monarch/tiny-kvm-vmm)
 *
 * Demonstrates:
 *  - Allocating guest physical RAM via mmap() & KVM_SET_USER_MEMORY_REGION
 *  - Configuring real-mode segment & general-purpose vCPU registers
 *  - Running raw x86 guest instructions natively on Intel VT-x / AMD-V
 *  - Intercepting VM-Exits (KVM_EXIT_IO on serial port 0x3F8 & KVM_EXIT_HLT)
 */
#define _GNU_SOURCE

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

#define GUEST_MEM_SIZE  0x10000U  /* 64 KB guest physical address space */
#define GUEST_CODE_ADDR 0x1000U   /* Guest entry RIP */
#define GUEST_STR_ADDR  0x1020U   /* Null-terminated message offset */
#define SERIAL_COM1     0x03F8U   /* Emulated UART I/O port */

static void die(const char *msg) {
    perror(msg);
    exit(EXIT_FAILURE);
}

/*
 * 16-bit Real-Mode x86 Guest Machine Code (loaded at GPA 0x1000):
 *   0x1000: BA F8 03     mov  dx, 0x03F8     ; COM1 serial port
 *   0x1003: BE 20 10     mov  si, 0x1020     ; pointer to guest string
 * loop (0x1006):
 *   0x1006: AC           lodsb               ; al = [ds:si], si++
 *   0x1007: 84 C0        test al, al         ; reached '\0'?
 *   0x1009: 74 03        jz   done (0x100E)  ; if zero, jump to done
 *   0x100B: EE           out  dx, al         ; triggers KVM_EXIT_IO!
 *   0x100C: EB F8        jmp  loop (0x1006)  ; next character
 * done (0x100E):
 *   0x100E: B8 39 05     mov  ax, 0x0539     ; return proof value (1337)
 *   0x1011: F4           hlt                 ; triggers KVM_EXIT_HLT!
 */
static const uint8_t GUEST_CODE[] = {
    0xBA, 0xF8, 0x03,
    0xBE, 0x20, 0x10,
    0xAC,
    0x84, 0xC0,
    0x74, 0x03,
    0xEE,
    0xEB, 0xF8,
    0xB8, 0x39, 0x05,
    0xF4
};

static const char GUEST_MESSAGE[] = "Hello from Guest Ring 0 via /dev/kvm! [MONARCH VT-x]\n";

int main(void) {
    printf("[vmm] Opening /dev/kvm...\n");
    int kvm_fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm_fd < 0) die("open(/dev/kvm)");

    int api_ver = ioctl(kvm_fd, KVM_GET_API_VERSION, NULL);
    if (api_ver != 12) {
        fprintf(stderr, "[vmm] Unexpected KVM API version: %d (expected 12)\n", api_ver);
        return EXIT_FAILURE;
    }

    int vm_fd = ioctl(kvm_fd, KVM_CREATE_VM, (unsigned long)0);
    if (vm_fd < 0) die("KVM_CREATE_VM");

    /* Allocate 64 KB of host RAM and map it at Guest Physical Address 0x0 */
    uint8_t *guest_mem = mmap(NULL, GUEST_MEM_SIZE, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (guest_mem == MAP_FAILED) die("mmap(guest_mem)");

    memcpy(guest_mem + GUEST_CODE_ADDR, GUEST_CODE, sizeof(GUEST_CODE));
    memcpy(guest_mem + GUEST_STR_ADDR, GUEST_MESSAGE, sizeof(GUEST_MESSAGE));

    struct kvm_userspace_memory_region region = {
        .slot = 0,
        .flags = 0,
        .guest_phys_addr = 0x0,
        .memory_size = GUEST_MEM_SIZE,
        .userspace_addr = (uint64_t)(uintptr_t)guest_mem
    };
    if (ioctl(vm_fd, KVM_SET_USER_MEMORY_REGION, &region) < 0) {
        die("KVM_SET_USER_MEMORY_REGION");
    }

    /* Create vCPU 0 and map the shared kvm_run VM-Exit communication page */
    int vcpu_fd = ioctl(vm_fd, KVM_CREATE_VCPU, (unsigned long)0);
    if (vcpu_fd < 0) die("KVM_CREATE_VCPU");

    int mmap_size = ioctl(kvm_fd, KVM_GET_VCPU_MMAP_SIZE, NULL);
    if (mmap_size < (int)sizeof(struct kvm_run)) die("KVM_GET_VCPU_MMAP_SIZE");

    struct kvm_run *run = mmap(NULL, (size_t)mmap_size, PROT_READ | PROT_WRITE,
                               MAP_SHARED, vcpu_fd, 0);
    if (run == MAP_FAILED) die("mmap(kvm_run)");

    /* Initialize Segment Registers (Flat Real Mode base = 0x0) */
    struct kvm_sregs sregs;
    if (ioctl(vcpu_fd, KVM_GET_SREGS, &sregs) < 0) die("KVM_GET_SREGS");
    sregs.cs.base = 0;
    sregs.cs.selector = 0;
    sregs.ds.base = 0;
    sregs.ds.selector = 0;
    if (ioctl(vcpu_fd, KVM_SET_SREGS, &sregs) < 0) die("KVM_SET_SREGS");

    /* Initialize General-Purpose Registers */
    struct kvm_regs regs;
    memset(&regs, 0, sizeof(regs));
    regs.rip = GUEST_CODE_ADDR;
    regs.rflags = 0x2; /* Bit 1 is architectural reserved-1 on x86 */
    if (ioctl(vcpu_fd, KVM_SET_REGS, &regs) < 0) die("KVM_SET_REGS");

    printf("[vmm] Launching vCPU 0 at GPA 0x%04X (KVM_RUN loop)...\n", GUEST_CODE_ADDR);
    printf("[guest-uart] ");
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
                    fprintf(stderr, "\n[vmm] Unhandled I/O port=0x%x dir=%u\n",
                            run->io.port, run->io.direction);
                    running = 0;
                }
                break;

            case KVM_EXIT_HLT: {
                struct kvm_regs final_regs;
                if (ioctl(vcpu_fd, KVM_GET_REGS, &final_regs) < 0) die("KVM_GET_REGS");
                printf("[vmm] KVM_EXIT_HLT caught! Clean guest shutdown.\n");
                printf("[vmm] Telemetry -> IO VM-Exits: %lu | Final RIP: 0x%llX | Final RAX: 0x%llX (%llu)\n",
                       io_exits,
                       (unsigned long long)final_regs.rip,
                       (unsigned long long)final_regs.rax,
                       (unsigned long long)final_regs.rax);
                running = 0;
                break;
            }

            case KVM_EXIT_FAIL_ENTRY:
                fprintf(stderr, "\n[vmm] KVM_EXIT_FAIL_ENTRY: hardware_entry_failure_reason=0x%llx\n",
                        (unsigned long long)run->fail_entry.hardware_entry_failure_reason);
                running = 0;
                break;

            case KVM_EXIT_INTERNAL_ERROR:
                fprintf(stderr, "\n[vmm] KVM_EXIT_INTERNAL_ERROR: suberror=0x%x\n",
                        run->internal.suberror);
                running = 0;
                break;

            default:
                fprintf(stderr, "\n[vmm] Unexpected VM-Exit reason: %u\n", run->exit_reason);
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
