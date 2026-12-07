.syntax unified
.arm
.text

// Suppress only effect 4 (the yellow direction guide) for the local Bow.
// The separate arc-shot marker has a different call site.
.global type5_bow_guide_hook
.hidden type5_bow_guide_hook
.type type5_bow_guide_hook, %function
type5_bow_guide_hook:
    push {r12, lr}
    ldr r12, 1f
0:  ldr r12, [pc, r12]
    cmp r12, r6
    moveq r0, #0
    cmp r0, #1
    mov r4, #0
    ldr r12, 3f
2:  ldr r12, [pc, r12]
    str r12, [sp, #4]
    pop {r12, pc}
1:  .word type5_bow_guide_hunter - (0b + 8)
3:  .word type5_bow_guide_resume - (2b + 8)
    .size type5_bow_guide_hook, . - type5_bow_guide_hook

// Save sHitcheck's shape count after enemy parts and before its next actors.
.global type5_bow_hurt_shapes_hook
.hidden type5_bow_hurt_shapes_hook
.type type5_bow_hurt_shapes_hook, %function
type5_bow_hurt_shapes_hook:
    push {r12, lr}
    ldr r12, 1f
0:  add r12, pc, r12
    ldr lr, [r9]
    str lr, [r12]
    ldr r12, 3f
2:  ldr r12, [pc, r12]
    ldr r0, [r12, #0x234]
    ldr r7, [sp, #0x14]
    str r12, [sp, #4]
    pop {r12, pc}
1:  .word type5_bow_hurt_shapes_end - (0b + 8)
3:  .word type5_bow_hurt_shapes_resume - (2b + 8)
    .size type5_bow_hurt_shapes_hook, . - type5_bow_hurt_shapes_hook
