; Mid-frame ink test (no soft scroll) (2026-11-24).
; Mode 1: every char row's first line white, the other lines 8-px stripes
; (blue 0xFF / green 0x0F).  &6804 = h-scroll 4, v-scroll 3.  A raster
; interrupt at line 100 writes pen 3 (blue) -> red at once (mid-line).
        org 0x0000
        di
        ld sp,0xC000
        jp start
        ds 0x38-$,0
        jp isr
start:  im 1
        ld hl,crtc
        ld e,0
crl:    ld bc,0xBC00
        out (c),e
        ld a,(hl)
        inc b
        out (c),a
        inc hl
        inc e
        ld a,e
        cp 14
        jr nz,crl
        ld bc,0x7F00
        ld a,0x89
        out (c),a
        ld hl,inks
        ld e,0
ink:    out (c),e
        ld a,(hl)
        out (c),a
        inc hl
        inc e
        ld a,e
        cp 4
        jr nz,ink
        ld a,0x10
        out (c),a
        ld a,0x54
        out (c),a
        ld hl,0xC000            ; ra 0: white
        ld bc,0x0800
wl:     ld (hl),0xF0
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,wl
        ld hl,0xC800            ; ra 1-7: stripes, not the stack
        ld bc,0x37C0
sl:     ld a,l
        and 1
        ld a,0xFF
        jr z,sw
        ld a,0x0F
sw:     ld (hl),a
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,sl
        ld bc,0xBC00
        ld hl,knock
        ld e,17
unl:    ld a,(hl)
        out (c),a
        inc hl
        dec e
        jr nz,unl
        ld bc,0x7F00
        ld a,0xB8
        out (c),a
        xor a                   ; no soft scroll (the ink half only)
        ld (0x6804),a
        xor a
        ld (0x6801),a           ; no split
        xor a
        ld (PHASE),a            ; power-on RAM is not zero everywhere
        ld a,100
        ld (0x6800),a           ; raster interrupt at line 100
        ei
stop:   jr stop
PHASE   equ 0xBFD0
isr:    push af
        push bc
        ld bc,0x7F03            ; pen 3
        out (c),c
        ld a,(PHASE)
        xor 1
        ld (PHASE),a
        jr z,isr_blue
        ld a,0x4C               ; line 100: -> red at once
        out (c),a
        ld a,180
        jr isr_x
isr_blue:
        ld a,0x55               ; line 180: back to blue
        out (c),a
        ld a,100
isr_x:  ld (0x6800),a
        pop bc
        pop af
        ei
        ret
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x52,0x55
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
