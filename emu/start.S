    .arm
    .section .text.start,"ax",%progbits
    .global _start
_start:
    ldr sp, =0x00800000
    ldr r0, =0x00900000      @ the job block
    ldr r1, =harness_main
    mov lr, pc
    bx  r1
done:
    b   done                 @ run.py stops here
    .global emu_done
    .set emu_done, done
