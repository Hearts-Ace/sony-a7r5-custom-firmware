.syntax unified
.arch armv7-a
.thumb
/* Compose owner C snapshots with the unchanged optional aspect routines.
 * Dispatch-by-original-LR cannot be used by a C wrapper: that LR would skip
 * its owner postprocessing. Use the very same validated target table entries
 * and fallback functions, with the real wrapper return LR preserved. */
.section .text.od_aspect_owner,"ax",%progbits
.global od_aspect_freeze
.thumb_func
od_aspect_freeze:
 push {r4-r6,lr}
 push {r0-r3}
 ldr r4,=od_optional_aspect_freeze
 ldr r6,=0x5f51bc
 b.n od_aspect_common

.global od_aspect_capture
.thumb_func
od_aspect_capture:
 push {r4-r6,lr}
 push {r0-r3}
 ldr r4,=od_optional_aspect_capture
 ldr r6,=0x4596f5
.thumb_func
od_aspect_common:
 mrs r5,APSR
 bl r5ss_cp_sound_page_error
 cmp r0,#0
 beq 1f
 ldr r0,=0x1a39498
 movw r1,#512
 ldr r2,=0x5f58b0
 blx r2
 mov r4,r6
1:
 pop {r0-r3}
 msr APSR_nzcvqg,r5
 blx r4
 pop {r4-r6,pc}
 .ltorg
