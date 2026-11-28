/* Standalone STM32F413 reset entry. Copy the verified SRAM-linked assistant
   from the two unused Flash ranges, then hand over to its normal reset vector. */
.syntax unified
.cpu cortex-m4
.thumb
.text
.global demo_boot
.thumb_func
demo_boot:
    ldr r1, =0x20000000
    ldr r0, =PART1
    ldr r2, =PART1_END
    bl copy_words
    ldr r0, =PART2
    ldr r2, =PART2_END
    bl copy_words
    ldr r0, =0x20000000
    ldr r1, =0xe000ed08
    str r0, [r1]
    dsb
    isb
    ldm r0, {r1,r2}
    msr msp, r1
    bx r2
copy_words:
    cmp r0, r2
    bhs copied
    ldr r3, [r0], #4
    str r3, [r1], #4
    b copy_words
copied:
    bx lr
.ltorg
