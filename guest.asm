; guest.asm — 16-bit Real Mode Guest Payload for tiny-kvm-vmm
; Loaded by vmm.c at Guest Physical Address 0x1000
BITS 16
ORG 0x1000

start:
    mov dx, 0x03F8          ; COM1 UART serial port
    mov si, 0x1020          ; Address of null-terminated banner

.print_loop:
    lodsb                   ; AL = [DS:SI], SI++
    test al, al             ; Null terminator?
    jz .done
    out dx, al              ; Traps to Host VMM via KVM_EXIT_IO
    jmp .print_loop

.done:
    mov ax, 0x0539          ; Proof register value (1337 decimal)
    hlt                     ; Traps to Host VMM via KVM_EXIT_HLT