; Split-line photo cart (2026-11-24).
; Mode 1.  Main screen (0xC000): the first scanline (ra 0) of every char row
; white, the other seven blue.  One Plus split at line 96 - exactly the
; white first line of char row 12 - to an all-red block (0x4000).
;   split lands ON line 96   -> red starts directly under blue: NO white
;                               line on top of the red area
;   split lands one line late -> a thin WHITE line on top of the red area
        org 0x0000
        di
        ld sp,0xC000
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
        ld a,0x89               ; mode 1, lower ROM on, upper off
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
        ld a,0x54               ; border black
        out (c),a
        ld hl,0xC000            ; ra 0 lines: white (pen 1 = 0xF0)
        ld bc,0x0800
        ld d,0xF0
        call fill
        ld hl,0xC800            ; ra 1-7: blue (pen 3 = 0xFF), not the stack
        ld bc,0x37C0
        ld d,0xFF
        call fill
        ld hl,0x4000            ; the split block: red (pen 2 = 0x0F)
        ld bc,0x4000
        ld d,0x0F
        call fill
        ld bc,0xBC00            ; unlock the ASIC, page its registers in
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
        ld a,96
        ld (0x6801),a           ; split line 96
        ld a,0x10
        ld (0x6802),a           ; -> MA 0x1000 (0x4000)
        xor a
        ld (0x6803),a
        ld (0x6800),a           ; no raster interrupt
stop:   jr stop
fill:   ld (hl),d
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,fill
        ret
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x4C,0x55
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
