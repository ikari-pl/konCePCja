; XPR block switch on the PicoGX (measured on a GX4000, 2026-12-09; see
; README.md here).  Built by build.py: SMALL=0 -> xpr_test.xpr (96
; banks, 1.5 MB, three 512 KB blocks); SMALL=1 -> xpr_ctrl.cpr (32 banks,
; the 512 KB control - nothing may switch).  Every bank k of block b holds
; at 0x3F00 "XPRT" b k g ~g (g = 32b + k); banks 1-31 are a pseudo-random
; fill (checksums in xpr_sums.bin); bank 0 of every block is this code,
; and its last four bytes are 0x3FFC = B0+b, 0x3FFD = D0+b, 0x3FFE = C9
; (RET), 0x3FFF = F0+b.  The rule under test (PicoGX Programming.md): a
; read of cartridge bank 0 at 0x3FFC-0x3FFF, whatever RMR2 maps, selects
; the block by the address's low 2 bits - 11 first (power-on), 10 second,
; 01 third, 00 no change; "the next read will be from the 2nd bloc".
; Everything runs from RAM; both ROMs are off while drawing.  Mode 1, pens
; 0 black, 1 white, 2 green, 3 red.  One char row a test (6 lines high):
;  0 A  boot block: every bank's signature says block 0, bank k
;  1 B  checksums, block 0 (31 banks + the bank-0 signature)
;  2 C  checksums, block 1 (black on the control)
;  3 D  checksums, block 2 (black on the control)
;  4 E  read 0x3FFE (lower ROM, bank 0 at 0x0000)   -> block 1
;  5 F  read 0x3FFD                                   -> block 2
;  6 G  from block 2, read 0x3FFF                     -> block 0
;  7 H  from block 1, read 0x3FFC                     -> block 1 (no change)
;  8 I  bank 0 at 0x4000 (RMR2), read 0x7FFE          -> block 1
;  9 J  bank 0 at 0x8000 (RMR2), read 0xBFFD          -> block 2
; 10 K  bank 0 as upper ROM (0xDF 0x80), read 0xFFFE  -> block 1
; 11 L  bank 1 at 0x0000 (RMR2), read 0x3FFE          -> block 0 (no change)
; 12 M  bank 1 as upper ROM, read 0xFFFE              -> block 0 (no change)
; 13 N  write 0x3FFE (lower ROM on)                   -> block 0 (no change)
; 14 O  read 0x3FFE, then at once 0x3F04 (bank 0's block byte) -> 1
; 15 P  OPEN: call 0x3FFE (an opcode fetch there; RET in every block):
;       WHITE = it switched to block 1, white / black STRIPES = it did not
; 16 Q  the triggering read's byte comes from the OLD block (0x3FFD read in
;       block 0 gives D0; 0x3FFF read in block 2 gives F2)
; The control (SMALL=1) expects block 0 everywhere and Q: D0, F0.
; Bit rows (white = 1, MSB first, red separators):
; 18 R1 the block seen after E F G H I J K L
; 20 R2 after M N O P; the bytes read by E F G H
; 22 R3 errors B C D, boot mismatches, boot block, SMALL, A5, 5A
; Border blue while running (~20 s: the checksums), black when done.
        ifndef SMALL
        define SMALL 0
        endif
LOG     equ 0x9F00
OBS     equ LOG+4               ; +4..+15: the block after E..P
RAWE    equ LOG+16
RAWF    equ LOG+17
RAWG    equ LOG+18
RAWH    equ LOG+19
ERRB    equ LOG+20              ; B, C, D
BOOTM   equ LOG+23
BOOTB   equ LOG+24
RAMC    equ 0x8000
STUBJ   equ 0x4000              ; test J runs here (0x8000 is ROM then)
RMR_LO  equ 0x89                ; mode 1, lower ROM on, upper off
RMR_UP  equ 0x85                ; lower off, upper on
RMR_OFF equ 0x8D                ; both off
        org 0x0000
        di
        ld sp,0xC000
        ld hl,rc_src
        ld de,RAMC
        ld bc,rc_len
        ldir
        ld hl,stubj_src         ; (the lower ROM is still on here)
        ld de,STUBJ
        ld bc,stubj_len
        ldir
        jp RAMC

rc_src:
        phase RAMC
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
        ld a,RMR_OFF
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
        ld bc,0xBC00            ; unlock the ASIC (RMR2)
        ld hl,knock
        ld e,17
unl:    ld a,(hl)
        out (c),a
        inc hl
        dec e
        jr nz,unl
        ld a,0xA0               ; RMR2: bank 0 at 0x0000, the ASIC page out
        call gaout

; A: before any switch - every bank's signature
        ld a,0x80
        call rsel
        ld a,RMR_UP
        call gaout
        ld a,(0xFF04)
        ld (BOOTB),a
        ld b,0
        ld c,0                  ; C = mismatches
bt:     ld a,0x80
        or b
        push bc
        call rsel
        pop bc
        ld a,(0xFF04)           ; the block (0x3F04: safe in bank 0 too)
        or a
        jr nz,bt_bad
        ld a,(0xFF05)
        cp b
        jr z,bt_ok
bt_bad: inc c
bt_ok:  inc b
        ld a,b
        cp 32
        jr nz,bt
        ld a,c
        ld (BOOTM),a
        ld a,RMR_OFF
        call gaout

; B, C, D: the checksums of each block (the control: block 0 only)
        ld hl,0x3FFF            ; block 0
        call lo_rd
        ld a,0
        call integ
        if SMALL == 0
        ld hl,0x3FFE            ; block 1
        call lo_rd
        ld a,1
        call integ
        ld hl,0x3FFD            ; block 2
        call lo_rd
        ld a,2
        call integ
        endif

; E: 0x3FFE
        call first
        ld hl,0x3FFE
        call lo_rd
        ld (RAWE),a
        call blk
        ld (OBS+0),a
; F: 0x3FFD
        call first
        ld hl,0x3FFD
        call lo_rd
        ld (RAWF),a
        call blk
        ld (OBS+1),a
; G: from block 2, 0x3FFF
        call first
        ld hl,0x3FFD
        call lo_rd
        ld hl,0x3FFF
        call lo_rd
        ld (RAWG),a
        call blk
        ld (OBS+2),a
; H: from block 1, 0x3FFC
        call first
        ld hl,0x3FFE
        call lo_rd
        ld hl,0x3FFC
        call lo_rd
        ld (RAWH),a
        call blk
        ld (OBS+3),a
; I: bank 0 at 0x4000
        call first
        ld bc,0x7F00
        ld a,0xA8
        out (c),a
        ld a,RMR_LO
        out (c),a
        ld a,(0x7FFE)
        ld a,0xA0
        out (c),a
        ld a,RMR_OFF
        out (c),a
        call blk
        ld (OBS+4),a
; J: bank 0 at 0x8000 (from the stub at 0x4000)
        call first
        call STUBJ
        call blk
        ld (OBS+5),a
; K: bank 0 as the upper ROM
        call first
        ld a,0x80
        call rsel
        ld a,RMR_UP
        call gaout
        ld a,(0xFFFE)
        ld a,RMR_OFF
        call gaout
        call blk
        ld (OBS+6),a
; L: bank 1 at 0x0000 - no change
        call first
        ld bc,0x7F00
        ld a,0xA1
        out (c),a
        ld a,RMR_LO
        out (c),a
        ld a,(0x3FFE)
        ld a,0xA0
        out (c),a
        ld a,RMR_OFF
        out (c),a
        call blk
        ld (OBS+7),a
; M: bank 1 as the upper ROM - no change
        call first
        ld a,0x81
        call rsel
        ld a,RMR_UP
        call gaout
        ld a,(0xFFFE)
        ld a,RMR_OFF
        call gaout
        call blk
        ld (OBS+8),a
; N: a write - no change
        call first
        ld bc,0x7F00
        ld a,0xA0
        out (c),a
        ld a,RMR_LO
        out (c),a
        ld (0x3FFE),a
        ld a,RMR_OFF
        out (c),a
        call blk
        ld (OBS+9),a
; O: the very next read
        call first
        ld bc,0x7F00
        ld a,0xA0
        out (c),a
        ld a,RMR_LO
        out (c),a
        ld a,(0x3FFE)
        ld a,(0x3F04)
        ld e,a
        ld a,RMR_OFF
        out (c),a
        ld a,e
        ld (OBS+10),a
; P: an opcode fetch at 0x3FFE
        call first
        ld bc,0x7F00
        ld a,0xA0
        out (c),a
        ld a,RMR_LO
        out (c),a
        call 0x3FFE             ; RET in every block
        ld bc,0x7F00
        ld a,RMR_OFF
        out (c),a
        call blk
        ld (OBS+11),a
        call first

        ld a,SMALL
        ld (LOG+25),a
        ld a,0xA5
        ld (LOG+26),a
        ld a,0x5A
        ld (LOG+27),a
        ld bc,0x7F00
        ld a,RMR_OFF
        out (c),a
        ld a,0x10
        out (c),a
        ld a,0x54               ; border black: done
        out (c),a

; the verdicts
        ld a,(BOOTM)
        ld c,a
        ld a,(BOOTB)
        or c
        ld a,0
        call band_v
        ld a,(ERRB)
        or a
        ld a,1
        call band_v
        if SMALL == 0
        ld a,(ERRB+1)
        or a
        ld a,2
        call band_v
        ld a,(ERRB+2)
        or a
        ld a,3
        call band_v
        endif
        ld hl,OBS               ; E..O against the expected blocks
        ld de,expect
        ld a,4
vl:     push af
        ld a,(de)
        cp (hl)
        pop bc                  ; B = the row (flags kept)
        push hl
        push de
        ld a,b
        push af
        call band_v
        pop af
        pop de
        pop hl
        inc hl
        inc de
        inc a
        cp 15
        jr nz,vl
        ld a,(OBS+11)           ; P: open
        cp 1
        ld c,0xF0               ; white: switched
        jr z,pv
        ld c,0xC0               ; stripes: not
pv:     ld a,15
        call row_fill
        ld a,(RAWF)             ; Q: the old block serves the trigger
        cp 0xD0
        jr nz,qv
        ld a,(RAWG)
        cp QG
qv:     ld a,16
        call band_v
        ld a,18
        ld hl,OBS
        call bits8
        ld a,20
        ld hl,OBS+8
        call bits8
        ld a,22
        ld hl,ERRB
        call bits8
halt_:  jr halt_

        if SMALL == 0
expect: defb 1,2,0,1,1,2,1,0,0,0,1      ; E F G H I J K L M N O
QG      equ 0xF2
        else
expect: defb 0,0,0,0,0,0,0,0,0,0,0
QG      equ 0xF0
        endif

; --- banking
gaout:  ld bc,0x7F00
        out (c),a
        ret
rsel:   ld bc,0xDF00
        out (c),a
        ret
; A = the block now (bank 1's signature, upper ROM)
blk:    ld a,0x81
        call rsel
        ld a,RMR_UP
        call gaout
        ld a,(0xFF04)
        push af
        ld a,RMR_OFF
        call gaout
        pop af
        ret
; HL = an address of bank 0 at 0x0000 (lower ROM) -> A = the byte read
lo_rd:  ld a,0xA0
        call gaout
        ld a,RMR_LO
        call gaout
        ld a,(hl)
        push af
        ld a,RMR_OFF
        call gaout
        pop af
        ret
first:  ld hl,0x3FFF
        jp lo_rd

; A = the block expected: bank 0's signature (lower ROM), then banks 1-31
; summed (upper ROM) against sums[32b + k] and their signatures; the
; errors (to 255) at ERRB + b
integ:  ld (ig_b),a
        ld hl,0x3F04
        call lo_rd
        ld c,a
        ld a,(ig_b)
        cp c
        call nz,ig_err
        ld a,1
ig_k:   ld (ig_k_),a
        or 0x80
        call rsel
        ld a,RMR_UP
        call gaout
        ld a,(0xFF04)
        ld c,a
        ld a,(ig_b)
        cp c
        call nz,ig_err
        ld a,(0xFF05)
        ld c,a
        ld a,(ig_k_)
        cp c
        call nz,ig_err
        ld hl,0xC000
        ld de,0
cs:     ld a,(hl)
        add a,e
        ld e,a
        jr nc,cs1
        inc d
cs1:    inc hl
        ld a,h
        or a
        jr nz,cs
        ld a,RMR_OFF
        call gaout
        ld a,(ig_b)             ; HL = &sums[32b + k]
        rrca
        rrca
        rrca                    ; b * 32
        ld c,a
        ld a,(ig_k_)
        add a,c
        ld l,a
        ld h,0
        add hl,hl
        ld bc,sums
        add hl,bc
        ld a,(hl)
        cp e
        jr nz,ig_e2
        inc hl
        ld a,(hl)
        cp d
        jr z,ig_ok
ig_e2:  call ig_err
ig_ok:  ld a,(ig_k_)
        inc a
        cp 32
        jr nz,ig_k
        call blk                ; still the same block after 31 banks
        ld c,a
        ld a,(ig_b)
        cp c
        ret z
ig_err: push hl
        ld a,(ig_b)
        ld l,a
        ld h,0
        ld bc,ERRB
        add hl,bc
        inc (hl)
        jr nz,ige1
        dec (hl)                ; stays 255
ige1:   pop hl
        ret
ig_b:   defb 0
ig_k_:  defb 0

; Z in: a green band at row A, else red
band_v: ld c,0x0F               ; green (pen 2)
        jr z,bv
        ld c,0xFF               ; red (pen 3)
bv:     jp row_fill
; A = char row, C = byte: 6 of its 8 raster lines (a gap between rows)
row_fill:
        call row_addr
        ld d,6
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
        add hl,hl
        ld d,h
        ld e,l
        add hl,hl
        add hl,hl
        add hl,de
        ld de,0xC000
        add hl,de
        ret
; A = char row, HL = 8 bytes: each bit one screen byte, a red separator
bits8:  push hl
        call row_addr
        ex de,hl
        pop hl
        ld c,8
bb1:    ld a,(hl)
        inc hl
        ld b,8
bb2:    rlca
        push af
        ld a,0xF0
        jr c,bb3
        xor a
bb3:    call put8
        pop af
        djnz bb2
        push af
        ld a,0xFF
        call put8
        pop af
        dec c
        jr nz,bb1
        ret
put8:   push de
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

crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x52,0x4C
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
sums:   incbin "xpr_sums.bin"
        dephase
rc_len  equ $ - rc_src

; test J's stub, copied to 0x4000: bank 0 at 0x8000 hides the code above
stubj_src:
        phase STUBJ
        ld bc,0x7F00
        ld a,0xB0               ; RMR2: bank 0 at 0x8000
        out (c),a
        ld a,RMR_LO
        out (c),a
        ld a,(0xBFFD)
        ld a,0xA0
        out (c),a
        ld a,RMR_OFF
        out (c),a
        ret
        dephase
stubj_len equ $ - stubj_src
        assert $ <= 0x3F00
