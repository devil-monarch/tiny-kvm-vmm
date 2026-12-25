# tiny-kvm-vmm
[![Build tiny-kvm-vmm](https://github.com/devil-monarch/tiny-kvm-vmm/actions/workflows/build.yml/badge.svg)](https://github.com/devil-monarch/tiny-kvm-vmm/actions/workflows/build.yml)

A minimal Type-2 x86 hypervisor (Virtual Machine Monitor) written from scratch in ~140 lines of C using the Linux `/dev/kvm` API.

## Architecture
1. Opens `/dev/kvm` and verifies KVM API v12.
2. Allocates 64 KB of host RAM via `mmap()` and maps it to Guest Physical Address `0x0` (`KVM_SET_USER_MEMORY_REGION`).
3. Loads a raw 16-bit x86 guest payload at `0x1000`, configures flat real-mode segments (`KVM_SET_SREGS`), and sets `RIP = 0x1000`.
4. Enters a hardware-accelerated `KVM_RUN` dispatch loop:
   - Intercepts `OUT 0x3F8, AL` via `KVM_EXIT_IO` to emulate a COM1 UART serial console.
   - Intercepts `HLT` via `KVM_EXIT_HLT` and dumps final vCPU register state (`RIP`, `RAX`, total VM-Exits).

## Build & Run (Linux x86-64 with `/dev/kvm`)
```bash
make
./tiny_kvm_vmm
