; Entry points the game's code jumps to (through 14-byte jumps placed next to the game, see kit.cpp PatchLight).
; They save what the game may still use, call the C++ side and go back to the game.
; Built with ml64 (MASM) together with kit.cpp.

EXTERN KitItemSpy:PROC          ; void (object, item): the draw-item routine's entry (kit_light.cpp)
EXTERN KitSpawnerFrame:PROC     ; void (site): the spawner sheet and code mods' frame (kit_spawner.cpp)
EXTERN KitHudLate:PROC          ; void (site): the same when the debug overlay call was skipped (kit_spawner.cpp)
EXTERN g_modMouse:BYTE          ; a code mod's window has the mouse (ml_api.cpp)
EXTERN g_spawnerOpen:BYTE       ; the spawner sheet is out (kit_spawner.cpp)

PUBLIC KitItemSpyThunk, g_kitItemOrig, g_kitHudNext, g_kitLateNext, g_kitMouseNext
PUBLIC KitHudThunkR15, KitHudLateThunkR15, KitMouseThunkBl, KitLightSprings, g_kitLightSprings
PUBLIC KitHudThunkRdi, KitHudLateThunkRdi, KitHudThunkR12, KitHudLateThunkR12
PUBLIC KitHudThunkRbx, KitHudLateThunkRbx, KitHudThunkRsi, KitHudLateThunkRsi
PUBLIC KitHudThunkR13, KitHudLateThunkR13, KitHudThunkR14, KitHudLateThunkR14

.data
g_kitHudNext    dq 0            ; what the main loop's HUD call called before
g_kitLateNext   dq 0            ; the main loop's call after the HUD, made with the debug overlay on or off
g_kitMouseNext  dq 0            ; the replaced mouse compare, run again on the stub page
g_kitLightSprings dq 0          ; the game's springs
g_kitItemOrig   dq 0            ; the draw-item routine's body, moved to the stub page

.code
; the draw-item routine's entry: the mods' draw_item, then the routine's own body from the stub page
KitItemSpyThunk PROC
    push    rax
    push    rcx
    push    rdx
    push    r8
    push    r9
    push    r10
    push    r11
    sub     rsp, 80h
    movdqu  xmmword ptr [rsp+20h], xmm0
    movdqu  xmmword ptr [rsp+30h], xmm1
    movdqu  xmmword ptr [rsp+40h], xmm2
    movdqu  xmmword ptr [rsp+50h], xmm3
    movdqu  xmmword ptr [rsp+60h], xmm4
    movdqu  xmmword ptr [rsp+70h], xmm5
    call    KitItemSpy
    movdqu  xmm0, xmmword ptr [rsp+20h]
    movdqu  xmm1, xmmword ptr [rsp+30h]
    movdqu  xmm2, xmmword ptr [rsp+40h]
    movdqu  xmm3, xmmword ptr [rsp+50h]
    movdqu  xmm4, xmmword ptr [rsp+60h]
    movdqu  xmm5, xmmword ptr [rsp+70h]
    add     rsp, 80h
    pop     r11
    pop     r10
    pop     r9
    pop     r8
    pop     rdx
    pop     rcx
    pop     rax
    jmp     qword ptr [g_kitItemOrig]
KitItemSpyThunk ENDP


; ---- the light hooks (game d688fe6ae923 and later, kit.cpp PatchLight): the main loop keeps the site in r15 (d688),
; rdi (6567, 48a7) or r12 (5c25 on), and the mouse flag in bl.
EXTERN KitLightTick:PROC        ; void (site): code mods' tick (kit.cpp)
KitHudThunkR15 PROC
    sub     rsp, 48h
    mov     rax, qword ptr [rsp+48h+28h]
    mov     qword ptr [rsp+20h], rax
    call    qword ptr [g_kitHudNext]
    mov     qword ptr [rsp+38h], rax
    mov     rcx, r15
    call    KitSpawnerFrame
    mov     rax, qword ptr [rsp+38h]
    add     rsp, 48h
    ret
KitHudThunkR15 ENDP

KitHudLateThunkR15 PROC
    sub     rsp, 38h
    call    qword ptr [g_kitLateNext]
    mov     qword ptr [rsp+28h], rax
    mov     rcx, r15
    call    KitHudLate
    mov     rax, qword ptr [rsp+28h]
    add     rsp, 38h
    ret
KitHudLateThunkR15 ENDP

; game 6567e33bb70c: the main loop keeps the site in rdi
KitHudThunkRdi PROC
    sub     rsp, 48h
    mov     rax, qword ptr [rsp+48h+28h]
    mov     qword ptr [rsp+20h], rax
    call    qword ptr [g_kitHudNext]
    mov     qword ptr [rsp+38h], rax
    mov     rcx, rdi
    call    KitSpawnerFrame
    mov     rax, qword ptr [rsp+38h]
    add     rsp, 48h
    ret
KitHudThunkRdi ENDP

KitHudLateThunkRdi PROC
    sub     rsp, 38h
    call    qword ptr [g_kitLateNext]
    mov     qword ptr [rsp+28h], rax
    mov     rcx, rdi
    call    KitHudLate
    mov     rax, qword ptr [rsp+28h]
    add     rsp, 38h
    ret
KitHudLateThunkRdi ENDP

; 5c25db8fe242 keeps the site in r12
KitHudThunkR12 PROC
    sub     rsp, 48h
    mov     rax, qword ptr [rsp+48h+28h]
    mov     qword ptr [rsp+20h], rax
    call    qword ptr [g_kitHudNext]
    mov     qword ptr [rsp+38h], rax
    mov     rcx, r12
    call    KitSpawnerFrame
    mov     rax, qword ptr [rsp+38h]
    add     rsp, 48h
    ret
KitHudThunkR12 ENDP

KitHudLateThunkR12 PROC
    sub     rsp, 38h
    call    qword ptr [g_kitLateNext]
    mov     qword ptr [rsp+28h], rax
    mov     rcx, r12
    call    KitHudLate
    mov     rax, qword ptr [rsp+28h]
    add     rsp, 38h
    ret
KitHudLateThunkR12 ENDP

KitHudThunkRbx PROC
    sub     rsp, 48h
    mov     rax, qword ptr [rsp+48h+28h]
    mov     qword ptr [rsp+20h], rax
    call    qword ptr [g_kitHudNext]
    mov     qword ptr [rsp+38h], rax
    mov     rcx, rbx
    call    KitSpawnerFrame
    mov     rax, qword ptr [rsp+38h]
    add     rsp, 48h
    ret
KitHudThunkRbx ENDP

KitHudLateThunkRbx PROC
    sub     rsp, 38h
    call    qword ptr [g_kitLateNext]
    mov     qword ptr [rsp+28h], rax
    mov     rcx, rbx
    call    KitHudLate
    mov     rax, qword ptr [rsp+28h]
    add     rsp, 38h
    ret
KitHudLateThunkRbx ENDP

KitHudThunkRsi PROC
    sub     rsp, 48h
    mov     rax, qword ptr [rsp+48h+28h]
    mov     qword ptr [rsp+20h], rax
    call    qword ptr [g_kitHudNext]
    mov     qword ptr [rsp+38h], rax
    mov     rcx, rsi
    call    KitSpawnerFrame
    mov     rax, qword ptr [rsp+38h]
    add     rsp, 48h
    ret
KitHudThunkRsi ENDP

KitHudLateThunkRsi PROC
    sub     rsp, 38h
    call    qword ptr [g_kitLateNext]
    mov     qword ptr [rsp+28h], rax
    mov     rcx, rsi
    call    KitHudLate
    mov     rax, qword ptr [rsp+28h]
    add     rsp, 38h
    ret
KitHudLateThunkRsi ENDP

KitHudThunkR13 PROC
    sub     rsp, 48h
    mov     rax, qword ptr [rsp+48h+28h]
    mov     qword ptr [rsp+20h], rax
    call    qword ptr [g_kitHudNext]
    mov     qword ptr [rsp+38h], rax
    mov     rcx, r13
    call    KitSpawnerFrame
    mov     rax, qword ptr [rsp+38h]
    add     rsp, 48h
    ret
KitHudThunkR13 ENDP

KitHudLateThunkR13 PROC
    sub     rsp, 38h
    call    qword ptr [g_kitLateNext]
    mov     qword ptr [rsp+28h], rax
    mov     rcx, r13
    call    KitHudLate
    mov     rax, qword ptr [rsp+28h]
    add     rsp, 38h
    ret
KitHudLateThunkR13 ENDP

KitHudThunkR14 PROC
    sub     rsp, 48h
    mov     rax, qword ptr [rsp+48h+28h]
    mov     qword ptr [rsp+20h], rax
    call    qword ptr [g_kitHudNext]
    mov     qword ptr [rsp+38h], rax
    mov     rcx, r14
    call    KitSpawnerFrame
    mov     rax, qword ptr [rsp+38h]
    add     rsp, 48h
    ret
KitHudThunkR14 ENDP

KitHudLateThunkR14 PROC
    sub     rsp, 38h
    call    qword ptr [g_kitLateNext]
    mov     qword ptr [rsp+28h], rax
    mov     rcx, r14
    call    KitHudLate
    mov     rax, qword ptr [rsp+28h]
    add     rsp, 38h
    ret
KitHudLateThunkR14 ENDP

; staging (light) hook: bl = 0 frees the mouse for the UI while a code mod's window or the spawner sheet is out
KitMouseThunkBl PROC
    cmp     byte ptr [g_modMouse], 0
    jne     freebl
    cmp     byte ptr [g_spawnerOpen], 0
    je      @F
freebl:
    mov     bl, 0
@@:
    jmp     qword ptr [g_kitMouseNext]
KitMouseThunkBl ENDP

; the springs' calls (rcx = site): the game's springs, then the code mods' tick
KitLightSprings PROC
    push    rcx
    sub     rsp, 20h
    call    qword ptr [g_kitLightSprings]
    mov     rcx, qword ptr [rsp+20h]
    call    KitLightTick
    add     rsp, 28h
    ret
KitLightSprings ENDP

END
