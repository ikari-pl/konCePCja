; konCePCja watchpoint test (2026-11-25) - six store forms
; write W once each (after a marker store to M = the case number); a write
; watchpoint on W must stop with the write in memory and PC past the store.
; watchpoint test: each case writes W (0x9000) once, after a marker write
; to M (0x9100) = case number.  Then a long gap of writes elsewhere.
W equ 0x9000
M equ 0x9100
        org 0
        di
        ld sp,0xC000
loop:   ld a,1
        ld (M),a
c1:     ld (W),a            ; 8-bit store
        call gap
        ld a,2
        ld (M),a
        ld hl,0x2222
c2:     ld (W),hl           ; 16-bit store, W = low byte
        call gap
        ld a,3
        ld (M),a
        ld hl,0x3333
c3:     ld (W-1),hl         ; 16-bit store, W = high byte
        call gap
        ld a,4
        ld (M),a
        ld sp,W+2
        ld hl,0x4444
c4:     push hl             ; PUSH writes W+1 then W
        ld sp,0xC000
        call gap
        ld a,5
        ld (M),a
        ld hl,src
        ld de,W-4
        ld bc,8
c5:     ldir                ; block copy across W
        call gap
        ld a,6
        ld (M),a
        ld ix,W-5
        ld a,0x66
c6:     ld (ix+5),a         ; indexed store
        call gap
        jp loop
gap:    ld hl,0x9400        ; 256 writes elsewhere
        ld b,0
g1:     ld (hl),b
        inc hl
        djnz g1
        ret
src:    defb 1,2,3,4,5,6,7,8
