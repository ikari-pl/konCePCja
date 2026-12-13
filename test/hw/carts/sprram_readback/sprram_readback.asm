; Sprite RAM read-back check (zakcpc PERF-OPT Q1, TILE-MOVE, PERF-CLIP,
; 2026-12-08, HW-58) - verdict bands on screen.  Does the ASIC's sprite
; RAM (0x4000-0x4FFF, the ASIC page in) give back what was written?  The
; cart's TILE-MOVE (sprite -> sprite copy) and PERF-CLIP (read, zero,
; write back) rely on each pixel's low 4 bits; PERF-OPT Q1 would too.
; Every byte is written with junk in its upper nibble (the pixel is the
; low 4 bits).  Mode 1, pens: 0 black, 1 white, 2 green, 3 red.  Rows:
;  0-2   A  write + read back      green = all 4 KB's low nibbles read back
;                                   (sprites hidden: magnification 0)
;  3-5   B  the upper nibble        green = every read's upper nibble is 0;
;                                   red = something else (see E1 / E2)
;  6-8   C  reads while displayed   green = 32 passes over the 4 KB with
;                                   the 16 sprites on screen, no error
;  9-11  D  sprite -> sprite copy   green = ldir sprite 0 -> sprite 1 (as
;                                   TILE-MOVE), sprite 1 reads back sprite
;                                   0's pixels
;  13    E1 raw: the first 8 bytes read back (sprite 0, y 0, x 0-7)
;  15    E2 raw: the 8 bytes written there
;  17    E3 raw: errors A (lo, hi), C (lo, hi), D (max 255), the first
;        error's address (hi, lo) and the byte read there
;  bits: white = 1, black = 0, MSB first, red separators.  The border is
;  blue while the tests run (~5 s), black when done.  Below the rows: the
;  16 sprites (x2 / y2) - the test pattern, sprite 1 a copy of sprite 0.
LOG     equ 0x9000              ; +0 E1 (8), +8 E2 (8), +16 E3 (8)
ERRA    equ LOG+16              ; word
ERRC    equ LOG+18              ; word
ERRD    equ LOG+20
BADH    equ LOG+21
BADL    equ LOG+22
BADV    equ LOG+23
UPPER   equ LOG+24              ; non-zero: an upper nibble read non-zero
FIRST   equ LOG+25              ; non-zero: the first error recorded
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
        ld a,0x55               ; border blue: running
        out (c),a
        ld hl,0xC000            ; paper: pen 0
        ld bc,0x4000
clr:    ld (hl),0
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,clr
        ld hl,LOG               ; the log (power-on RAM is not zero)
        ld b,32
clog:   ld (hl),0
        inc hl
        djnz clog
        ld bc,0xBC00            ; unlock, page the ASIC in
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
        ld (0x6800),a           ; no raster interrupt
        ld hl,0x6004            ; A: every sprite hidden (magnification 0)
        ld b,16
hid:    ld (hl),a
        ld de,8
        add hl,de
        djnz hid
        ld hl,0x4000            ; write the pattern, junk in the upper nibble
wl:     call patv
        ld (hl),a
        inc hl
        ld a,h
        cp 0x50
        jr nz,wl
        ld hl,0x4000            ; E1 / E2
        ld de,LOG
e12:    ld a,(hl)
        ld (de),a
        call patv
        push de
        ex de,hl
        ld bc,8
        add hl,bc
        ld (hl),a
        ex de,hl
        pop de
        inc hl
        inc de
        ld a,l
        cp 8
        jr nz,e12
        ld ix,ERRA              ; A: read back, sprites hidden
        call chk_all
        ld hl,spal              ; C: the 16 sprites on screen
        ld de,0x6422
        ld bc,30
        ldir
        ld de,0x6000
        ld hl,0                 ; X
        ld b,16
at:     ld a,l
        ld (de),a
        inc de
        ld a,h
        ld (de),a
        inc de
        ld a,160
        ld (de),a
        inc de
        xor a
        ld (de),a
        inc de
        ld a,0x0A               ; x2 / y2
        ld (de),a
        ld a,e
        add a,4
        ld e,a
        push bc
        ld bc,40
        add hl,bc
        pop bc
        djnz at
        ld b,32                 ; 32 passes while displayed
cpass:  push bc
        ld ix,ERRC
        call chk_all
        pop bc
        djnz cpass
        ld hl,0x4000            ; D: sprite 0 -> sprite 1, as TILE-MOVE
        ld de,0x4100
        ld bc,256
        ldir
        ld hl,0x4100
dl:     dec h
        call patv               ; sprite 0's byte
        inc h
        ld c,a
        ld a,(hl)
        xor c
        and 0x0F
        jr z,dok
        ld a,(ERRD)
        inc a
        jr z,dok                ; at 255
        ld (ERRD),a
dok:    inc l
        jr nz,dl
        ld a,0xA0               ; the ASIC page out (RMR2, ROM 0)
        ld bc,0x7F00
        out (c),a
        ld a,0x10
        out (c),a
        ld a,0x54               ; border black: done
        out (c),a
; the verdicts
        ld hl,(ERRA)
        ld a,h
        or l
        ld a,0
        call band_v
        ld a,(UPPER)
        or a
        ld a,3
        call band_v
        ld hl,(ERRC)
        ld a,h
        or l
        ld a,6
        call band_v
        ld a,(ERRD)
        or a
        ld a,9
        call band_v
        ld a,13
        ld hl,LOG
        call bits8
        ld a,15
        ld hl,LOG+8
        call bits8
        ld a,17
        ld hl,LOG+16
        call bits8
halt_:  jr halt_

; Z in: green bands at row A, else red (flags kept through ld a,n)
band_v: ld c,0x0F               ; green (pen 2)
        jr z,bv
        ld c,0xFF               ; red (pen 3)
bv:     jp band3

; A = the byte written at HL (the pixel = its low nibble)
patv:   ld a,l
        rrca
        rrca
        rrca
        rrca
        add a,l
        add a,h
        add a,h
        add a,h
        ret

; read the 4 KB back, IX = the error counter (word)
chk_all:
        ld hl,0x4000
ck:     call patv
        ld c,a
        ld a,(hl)
        ld b,a
        and 0xF0
        jr z,ck_u
        ld a,1
        ld (UPPER),a
ck_u:   ld a,b
        xor c
        and 0x0F
        call nz,err
        inc hl
        ld a,h
        cp 0x50
        jr nz,ck
        ret
err:    inc (ix+0)
        jr nz,er1
        inc (ix+1)
er1:    ld a,(FIRST)
        or a
        ret nz
        inc a
        ld (FIRST),a
        ld a,h
        ld (BADH),a
        ld a,l
        ld (BADL),a
        ld a,b
        ld (BADV),a
        ret

; A = first char row, C = fill byte: three char rows
band3:  ld b,3
b3:     push bc
        push af
        call row_fill
        pop af
        pop bc
        inc a
        djnz b3
        ret
; A = char row, C = byte: all 8 raster lines, 80 bytes each
row_fill:
        call row_addr           ; HL = the row's ra-0 address
        ld d,8
rf1:    push hl
        ld b,80
rf2:    ld (hl),c
        inc hl
        djnz rf2
        pop hl
        ld a,h
        add a,8
        ld h,a
        dec d
        jr nz,rf1
        ret
row_addr:                       ; A = row -> HL = 0xC000 + row * 80
        ld l,a
        ld h,0
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl               ; *16
        ld d,h
        ld e,l
        add hl,hl
        add hl,hl               ; *64
        add hl,de               ; *80
        ld de,0xC000
        add hl,de
        ret
; A = char row, HL = 8 bytes: each bit one screen byte, a red separator
bits8:  push hl
        call row_addr
        ex de,hl                ; DE = the screen row
        pop hl
        ld c,8                  ; bytes
bb1:    ld a,(hl)
        inc hl
        ld b,8
bb2:    rlca
        push af
        ld a,0xF0               ; white
        jr c,bb3
        xor a                   ; black
bb3:    call put8
        pop af
        djnz bb2
        push af
        ld a,0xFF               ; red separator
        call put8
        pop af
        dec c
        jr nz,bb1
        ret
put8:   push de                 ; A -> the byte at DE on all 8 raster lines
        push bc
        ld b,8
p8:     ld (de),a
        push af
        ld a,d
        add a,8
        ld d,a
        pop af
        djnz p8
        pop bc
        pop de
        inc de
        ret


spal:   defb 0x1E,0x05, 0x2D,0x0A, 0x3C,0x0F, 0x4B,0x04, 0x5A,0x09, 0x69,0x0E, 0x78,0x03, 0x87,0x08, 0x96,0x0D, 0xA5,0x02, 0xB4,0x07, 0xC3,0x0C, 0xD2,0x01, 0xE1,0x06, 0xF0,0x0B
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x52,0x4C
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
