; Horizontal soft-scroll follow-up (2026-11-24).
; As hscroll_test, plus: bytes 46-47 of every row WHITE - for row r these are the
; bytes the CRTC fetches at HCC 63 just before the display (MA = row start
; + 63 chars = byte 126 = row r+1's byte 46).  Bands: scroll 0 / 14 / 15 /
; 8 / 4 (lines 0-39 / 40-79 / 80-119 / 120-159 / 160-199).
; Mode 1.  Every display line: byte 0 green (pen 2), bytes 1-78 blue (pen 3),
; byte 79 white (pen 1); pen 0 black; border magenta.  &6804 per band:
;   lines   0- 49  h-scroll 0
;   lines  50- 99  h-scroll 4
;   lines 100-149  h-scroll 8
;   lines 150-169  h-scroll 15
;   lines 170-199  h-scroll 8 + extend border (bit 7)
; (each change from a raster interrupt at the band's first line)
PHASE   equ 0xBFD0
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
        ld a,0x58               ; border magenta
        out (c),a
        ld hl,0xC000            ; 8 x 25 rows of 80 bytes per raster block
        ld d,8                  ; ra
fra:    push hl
        ld e,25
frow:   ld (hl),0x0F            ; byte 0: green
        inc hl
        ld b,78
fmid:   ld (hl),0xFF            ; bytes 1-78: blue
        inc hl
        djnz fmid
        ld (hl),0xF0            ; byte 79: white
        inc hl
        dec e
        jr nz,frow
        pop hl
        push de                 ; (D = the raster-block counter)
        push hl                 ; bytes 46-47 of every row (and the block's
        ld de,46                ; last two bytes, row 24's pre-fetch) white
        add hl,de
        ld b,26
fw:     ld (hl),0xF0
        inc hl
        ld (hl),0xF0
        ld de,79
        add hl,de
        djnz fw
        pop hl
        pop de
        ld a,h
        add a,8                 ; next raster block (+0x800)
        ld h,a
        dec d
        jr nz,fra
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
        xor a
        ld (PHASE),a
        ld (0x6804),a
        ld (0x6801),a
        ld a,39
        ld (0x6800),a
        ei
stop:   jr stop
; the interrupt for line N fires at (or just before) N's end on the
; hardware we know of: programme the line before each band
isr:    push af
        push hl
        ld a,(PHASE)
        ld l,a
        ld h,0
        add hl,hl
        push de
        ld de,steps
        add hl,de
        pop de
        ld a,(hl)
        ld (0x6804),a           ; this band's scroll
        inc hl
        ld a,(hl)
        ld (0x6800),a           ; the next interrupt line
        ld a,(PHASE)
        inc a
        cp 5
        jr c,isr_k
        xor a
isr_k:  ld (PHASE),a
        pop hl
        pop af
        ei
        ret
steps:  defb 0x0E,79             ; at line 39: scroll 14, next at 79
        defb 0x0F,119            ; scroll 15
        defb 0x08,159            ; scroll 8
        defb 0x04,250            ; scroll 4
        defb 0x00,39             ; at 250: scroll 0 for the next frame top
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x52,0x55
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
