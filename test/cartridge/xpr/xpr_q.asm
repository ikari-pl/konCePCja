; XPR open questions on the PicoGX (measured on a GX4000, 2026-12-09; see
; README.md here).  Built by build.py with CART = the bank count:
; 32, 40, 64 (Q1: carts that are not whole 512 KB blocks) and 96 (the
; reference, plus Q2 and Q3).  The banks as xpr_test's: bank k of block b
; (g = 32b + k) holds at 0x3F00 "XPRT" b k g ~g; bank 0 of every block
; present is this code, 0x3FFC-F = B0+b D0+b C9 F0+b.
; Everything runs from RAM; both ROMs are off while drawing.  The results
; are printed in hex, one line each: an id, then the bytes.  A signature is
; shown as 4 bytes: 58 ("X" - the signature is there) b k g.
;  00  CART, the boot block, A5, 5A
;  01  bank 0's signature at boot (lower ROM)
;  1x  after a read of 0x3FFE (the 2nd block): banks 0, 1, 7, 8, 31
;      (ids 10 11 17 18 1F)
;  2x  after a read of 0x3FFD (the 3rd block): the same (20 21 27 28 2F)
;  3x  from there, after 0x3FFF (the 1st): banks 0 and 1 (30 31)
;  CART 96 only:
;  40  Q3 write mode: the block before, after a read of 0x3FFE in write
;      mode, after the stop (and the busy time)
;  41  Q3 read mode: save[0] (42 = written by 40), save[1] (FE = 40's
;      0x3FFE read was stored as data), the byte read at 0x3FFE in read
;      mode, the block then, the block after the stop
;  50  Q2: the block the cart is left in (0x3FFD read last: 02).  A
;      RESET now (not a power cycle) reboots; line 00's 2nd byte then says
;      which block the PicoGX booted from.
; Border blue while running, black when done.
        ifndef CART
        define CART 96
        endif
LOG     equ 0x9000
RAMC    equ 0x8000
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
        ld b,0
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

; 00 / 01: before any switch
        ld a,CART
        ld (LOG+0),a
        ld a,0x80
        call rsel
        ld a,RMR_UP
        call gaout
        ld a,(0xFF04)           ; bank 0's block byte
        ld (LOG+1),a
        ld a,RMR_OFF
        call gaout
        ld a,0xA5
        ld (LOG+2),a
        ld a,0x5A
        ld (LOG+3),a
        ld de,LOG+4
        call sig_lo
; 1x: the 2nd block
        call first
        ld hl,0x3FFE
        call lo_rd
        ld de,LOG+8
        call probe5
; 2x: the 3rd block
        call first
        ld hl,0x3FFD
        call lo_rd
        ld de,LOG+28
        call probe5
; 3x: from the 3rd, back to the 1st
        ld hl,0x3FFF
        call lo_rd
        ld de,LOG+48
        call sig_lo
        ld a,1
        call sig_up

        if CART == 96
; 40: Q3, write mode
        call first
        call blk
        ld (LOG+56),a           ; before
        ld bc,6
        call cmd                ; write mode
        ld hl,0x0042            ; save[0] = 42
        call lo_rd
        ld hl,0x3FFE            ; save[1] = FE - or a switch?
        call lo_rd
        call blk
        ld (LOG+57),a           ; in write mode, after the 0x3FFE read
        ld bc,7
        call cmd                ; stop: commit
        call wait               ; the busy time after a commit
        call blk
        ld (LOG+58),a           ; after the stop
; 41: Q3, read mode
        call first
        ld bc,5
        call cmd                ; read mode
        ld hl,0x0000
        call lo_rd
        ld (LOG+60),a           ; save[0]
        ld hl,0x0001
        call lo_rd
        ld (LOG+61),a           ; save[1]
        ld hl,0x3FFE
        call lo_rd
        ld (LOG+62),a           ; the byte served at 0x3FFE in read mode
        call blk
        ld (LOG+63),a           ; in read mode, after the 0x3FFE read
        ld bc,7
        call cmd                ; stop
        call blk
        ld (LOG+64),a           ; after the stop
; 50: Q2, leave the 3rd block selected (the last cartridge reads)
        call first
        ld hl,0x3FFD
        call lo_rd
        call blk
        ld (LOG+66),a
        endif

        ld bc,0x7F00
        ld a,RMR_OFF
        out (c),a
        ld a,0x10
        out (c),a
        ld a,0x54               ; border black: done
        out (c),a
        ld ix,ltab
tl:     ld b,(ix+1)
        ld l,(ix+2)
        ld h,LOG >> 8
        ld c,(ix+3)
        ld a,(ix+0)
        cp 0xFF
        jr z,halt_
        push ix
        call pline
        pop ix
        ld de,4
        add ix,de
        jr tl
halt_:  jr halt_

; row, id, LOG offset, count
ltab:   defb 0,0x00,0,4
        defb 1,0x01,4,4
        defb 3,0x10,8,4
        defb 4,0x11,12,4
        defb 5,0x17,16,4
        defb 6,0x18,20,4
        defb 7,0x1F,24,4
        defb 9,0x20,28,4
        defb 10,0x21,32,4
        defb 11,0x27,36,4
        defb 12,0x28,40,4
        defb 13,0x2F,44,4
        defb 15,0x30,48,4
        defb 16,0x31,52,4
        if CART == 96
        defb 18,0x40,56,3
        defb 19,0x41,60,5
        defb 21,0x50,66,1
        endif
        defb 0xFF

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
; a PicoGX command: bank 0 at 0x133C, 0x25C4, then C (three cartridge reads
; in a row, the code in RAM)
cmd:    push bc
        ld a,0xA0
        call gaout
        ld a,RMR_LO
        call gaout
        pop bc
        ld a,(0x133C)
        ld a,(0x25C4)
        ld a,(bc)
        ld a,RMR_OFF
        jp gaout
; ~0.9 s (the busy time after a commit: 100 ms in konCePCja, unmeasured)
wait:   ld e,2
w1:     ld bc,0
w2:     dec bc
        ld a,b
        or c
        jr nz,w2
        dec e
        jr nz,w1
        ret
; DE -> 4 bytes: bank 0's signature (lower ROM): 0x3F00, 0x3F04-0x3F06
sig_lo: ld a,0xA0
        call gaout
        ld a,RMR_LO
        call gaout
        ld a,(0x3F00)
        ld (de),a
        inc de
        ld a,(0x3F04)
        ld (de),a
        inc de
        ld a,(0x3F05)
        ld (de),a
        inc de
        ld a,(0x3F06)
        ld (de),a
        inc de
        ld a,RMR_OFF
        jp gaout
; A = bank (0-31), DE -> 4 bytes: its signature (upper ROM)
sig_up: or 0x80
        call rsel
        ld a,RMR_UP
        call gaout
        ld a,(0xFF00)
        ld (de),a
        inc de
        ld a,(0xFF04)
        ld (de),a
        inc de
        ld a,(0xFF05)
        ld (de),a
        inc de
        ld a,(0xFF06)
        ld (de),a
        inc de
        ld a,RMR_OFF
        jp gaout
; DE -> 20 bytes: banks 0 (lower ROM), 1, 7, 8, 31 (upper ROM)
probe5: call sig_lo
        ld a,1
        call sig_up
        ld a,7
        call sig_up
        ld a,8
        call sig_up
        ld a,31
        jp sig_up

; --- drawing (mode 1, pen 1 white)
; A = char row, B = id, HL = bytes, C = count: "id  bb bb ..."
pline:  push hl
        push bc
        call row_addr
        ex de,hl
        pop bc
        ld a,b
        push bc
        call phex
        pop bc
        inc de                  ; two spaces
        inc de
        inc de
        inc de
        pop hl
pl1:    ld a,(hl)
        inc hl
        push hl
        push bc
        call phex
        pop bc
        pop hl
        inc de                  ; a space
        inc de
        dec c
        jr nz,pl1
        ret
; A -> two hex digits at DE (DE advances 4 bytes)
phex:   push af
        rrca
        rrca
        rrca
        rrca
        call pnib
        pop af
pnib:   and 0x0F
        push de
        ld l,a
        ld h,0
        add hl,hl
        add hl,hl
        add hl,hl
        ld bc,font
        add hl,bc
        ld b,8
pn1:    ld a,(hl)
        and 0xF0                ; pixels 0-3: pen 1 = bits 7-4
        ld (de),a
        inc de
        ld a,(hl)
        rlca
        rlca
        rlca
        rlca
        and 0xF0                ; pixels 4-7
        ld (de),a
        dec de
        inc hl
        ld a,d
        add a,8
        ld d,a
        djnz pn1
        pop de
        inc de
        inc de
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

font:   defb 0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00   ; 0
        defb 0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00   ; 1
        defb 0x3C,0x66,0x06,0x0C,0x30,0x60,0x7E,0x00   ; 2
        defb 0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00   ; 3
        defb 0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00   ; 4
        defb 0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00   ; 5
        defb 0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,0x00   ; 6
        defb 0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00   ; 7
        defb 0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00   ; 8
        defb 0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00   ; 9
        defb 0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00   ; A
        defb 0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00   ; B
        defb 0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00   ; C
        defb 0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00   ; D
        defb 0x7E,0x60,0x60,0x7C,0x60,0x60,0x7E,0x00   ; E
        defb 0x7E,0x60,0x60,0x7C,0x60,0x60,0x60,0x00   ; F

crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x52,0x4C
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
        dephase
rc_len  equ $ - rc_src
        assert $ <= 0x3F00
        assert RAMC + rc_len <= LOG
