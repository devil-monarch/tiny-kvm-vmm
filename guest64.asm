; guest64.asm — 64-Bit Long Mode Guest Payload for tiny_kvm_vmm64
; Loaded at VA/GPA 0x1000; banner resides at GPA 0x1080, mapped to VA 0x20080 via PT[32]
BITS 64
ORG 0x1000

start:
    mov edx, 0x03F8                 ; COM1 UART serial port
    mov esi, 0x00020080             ; Zero-extends into RSI = VA 0x20080

.print_loop:
    lodsb                           ; AL = [RSI++] (translated via PML4->PDPT->PD->PT)
    test al, al
    jz .done
    out dx, al                      ; Traps to Host VMM via KVM_EXIT_IO
    jmp .print_loop

.done:
    mov rax, 0xCAFEBABE00001337     ; Full 64-bit Long Mode proof register value
    hlt                             ; Traps to Host VMM via KVM_EXIT_HLT
