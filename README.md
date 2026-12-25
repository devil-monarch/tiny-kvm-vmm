# tiny-kvm-vmm
Minimal Type-2 x86 hypervisor in pure C using Linux /dev/kvm ioctls — boots a raw 16-bit guest in Ring 0 and handles COM1 KVM_EXIT_IO &amp; KVM_EXIT_HLT VM-Exits.
