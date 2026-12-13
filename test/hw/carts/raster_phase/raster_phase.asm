; Where a palette write made by a raster interrupt handler lands.
; Ten bands, 20 lines each; in each, every 3rd line interrupts and pen 0 turns
; red / blue in turn.  The handler is a raster-colour screen's: own stack, RMR2, a jump into
; NOPs, LD (0x6400),HL.  US = the end of that write, us into the handler.  The ruler: a grey tick a character (1 us), a wide one each 10.
;   band 0-3  US 80: the write falls INSIDE the next line, so the colour's edge
;             shows its place.  The program under it: 0 HALT, 1 NOPs, 2 EX (SP),HL
;             (6 us, the longest wait), 3 PUSHes (the filler)
;   band 4    US 46 under HALT
;   band 5-8  US 43, 46, 47, 55 under PUSHes
;   band 9    US 64 under PUSHes
; (numbered as the BAND macro's argument; README.md's table counts from 1)
PAL     equ 0x6400
PRI     equ 0x6800
ISTACK  equ 0xBF00
SCRATCH equ 0xB000
VARS    equ 0xA000
SLEDN   equ 48
USMIN   equ 43
        org 0x0000
        di
        ld sp,ISTACK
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
        ld a,0x89               ; mode 1, upper ROM off, lower ROM on
        out (c),a
        ld bc,0xF782            ; the PPI: port A out
        out (c),c
        ld hl,aymute            ; silence: the cart may come after a tune
        ld d,3
mute:   ld b,0xF4
        ld a,(hl)
        out (c),a
        inc hl
        ld bc,0xF6C0
        out (c),c
        ld bc,0xF600
        out (c),c
        ld b,0xF4
        xor a
        out (c),a
        ld bc,0xF680
        out (c),c
        ld bc,0xF600
        out (c),c
        dec d
        jr nz,mute
        ld hl,ramsrc            ; the handler and the loops run in RAM
        ld de,0x9000
        ld bc,ramend-ramsrc
        ldir
        ld de,0xC000            ; the ruler on every line
        ld a,8
bank:   push af
        push de
        ld a,100
rowl:   ld hl,ruler
        ld bc,20
        ldir
        dec a
        jr nz,rowl
        pop de
        ld hl,0x0800
        add hl,de
        ex de,hl
        pop af
        dec a
        jr nz,bank
        ld bc,0xBC00
        ld hl,knock
        ld e,17
unl:    ld a,(hl)
        out (c),a
        inc hl
        dec e
        jr nz,unl
        ld bc,0x7FB8            ; the ASIC page in
        out (c),c
        xor a
        ld (0x6804),a           ; no soft scroll
        ld (0x6801),a           ; no split
        ld hl,0x000F
        ld (PAL),hl             ; pen 0 blue
        ld hl,0x0888
        ld (PAL+2),hl           ; pen 1 grey
        ld hl,0x0000
        ld (PAL+32),hl          ; border black
        ld hl,list+3
        ld (rptr),hl
        ld hl,0x00F0
        ld (rnext),hl
        ld a,(list)
        ld (PRI),a
        ld a,USMIN+SLEDN-80
        ld (isled+1),a
        ld bc,0x7FA0            ; and out
        out (c),c
        ld sp,SCRATCH           ; off the handler's stack: one may be waiting
        ei
        jp loop0

; line, then the colour word the interrupt there writes, for each interrupt;
; line 255 = a new band follows: the sled's jump, the loop; line 0 = the end.
aymute: defb 8,9,10
ruler:  defb 0xF0,0x00
        dup 9
        defb 0x80,0x00
        edup
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE

        macro BAND n
        defb 2+20*n
        defw 0x00F0
        defb 5+20*n
        defw 0x000F
        defb 8+20*n
        defw 0x00F0
        defb 11+20*n
        defw 0x000F
        defb 14+20*n
        defw 0x00F0
        defb 17+20*n
        defw 0x000F
        endm
list:
        BAND 0
        defb 255,USMIN+SLEDN-80
        defw loop1
        BAND 1
        defb 255,USMIN+SLEDN-80
        defw loop2
        BAND 2
        defb 255,USMIN+SLEDN-80
        defw loop3
        BAND 3
        defb 255,USMIN+SLEDN-46
        defw loop0
        BAND 4
        defb 255,USMIN+SLEDN-43
        defw loop3
        BAND 5
        defb 255,USMIN+SLEDN-46
        defw loop3
        BAND 6
        defb 255,USMIN+SLEDN-47
        defw loop3
        BAND 7
        defb 255,USMIN+SLEDN-55
        defw loop3
        BAND 8
        defb 255,USMIN+SLEDN-64
        defw loop3
        BAND 9
        defb 0

ramsrc:
        phase 0x9000
isr:    ld (isp),sp             ; the handler
        ld sp,ISTACK
        push af
        push bc
        push hl
        ld bc,0x7FB8
        out (c),c
        ld hl,(rnext)
isled:  jr sled
sled:   dup SLEDN
        nop
        edup
        ld (PAL),hl             ; the write looked at
        ld hl,(rptr)
        ld a,(hl)
        inc a
        jr z,newband
        dec a
        jr z,wrap
arm:    ld (PRI),a
        inc hl
        ld c,(hl)
        inc hl
        ld b,(hl)
        inc hl
        ld (rptr),hl
        ld (rnext),bc
iret:   ld bc,0x7FA0
        out (c),c
        pop hl
        pop bc
        pop af
        ld sp,(isp)
        ei
        ret
wrap:   push de
        ld de,loop0
        ld a,USMIN+SLEDN-80
        ld hl,list
        jr setb
newband: push de
        inc hl
        ld a,(hl)
        inc hl
        ld e,(hl)
        inc hl
        ld d,(hl)
        inc hl
setb:   ld (isled+1),a
        push hl
        ld hl,(isp)             ; return into the next loop instead
        ld (hl),e
        inc hl
        ld (hl),d
        pop hl
        pop de
        ld a,(hl)
        jr arm

loop0:  ld sp,SCRATCH
l0:     halt
        jr l0
loop1:  ld sp,SCRATCH
l1:     dup 32
        nop
        edup
        jr l1
loop2:  ld sp,SCRATCH
l2:     dup 32
        ex (sp),hl
        edup
        jr l2
loop3:  ld sp,SCRATCH
        dup 32
        push hl
        edup
        jr loop3
        dephase
ramend:
isp     equ VARS
rptr    equ VARS+2
rnext   equ VARS+4
