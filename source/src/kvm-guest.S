/* SPDX-License-Identifier: MIT
 * Tiny AArch64 Linux Image-format EL1 guest for QEMU virt. Report only after
 * executing guest instructions, then use the PSCI SYSTEM_OFF hypercall.
 */
.section .text, "ax"
.globl _start
_start:
    b .Lboot
    .long 0
    .quad 0x80000
    .quad .Lend - _start
    .quad 2
    .quad 0, 0, 0
    .ascii "ARM\x64"
    .long 0
.Lboot:
    mov x1, #0x9000000
    adr x2, .Lmsg
.Lnext:
    ldrb w3, [x2], #1
    cbz w3, .Lexit
.Lwait:
    ldr w4, [x1, #0x18]
    tbnz w4, #5, .Lwait
    str w3, [x1]
    b .Lnext
.Lexit:
    dsb sy
    mov x0, #8
    movk x0, #0x8400, lsl #16
    hvc #0
.Lhalt:
    wfe
    b .Lhalt
.Lmsg:
    .asciz "R76S-KVM-GUEST-OK\n"
    .balign 4096
.Lend:
