; PicoGX timing diagnostic (2026-11-25), rev 2: EVERYTHING runs
; from RAM and both ROMs are switched off before drawing (rev 1 drew from
; the cartridge ROM; on the real PicoGX that ROM read back wrong after the
; test - the owner's three photos).  Extra row R2: bank 0 at 0x100 after the
; last stop (ROMSIG01 = the ROM is back).
; The documented protocol (Neo2003/PicoGX Programming.md) has no delays; the
; first self-test on a real PicoGX failed in a timing-shaped way.  This cart
; measures, from RAM with interrupts off:
;   wait ~3 s after power-on (the device may be loading the .SAV)
;   N1: polls after READ (5) until bank 0 stops showing the ROM signature
;   N2: polls after STOP (7) until the ROM signature is back
;   (write: 0x100 pad bytes + the pattern 11..88, then STOP = commit)
;   N3: polls after that STOP until the ROM signature is back (commit time)
;   N4: polls after READ until the ROM signature is gone; R1 = the 8 bytes
;   N5: polls after STOP until the ROM is back
; One poll = one 8-byte compare at 0x100 plus a fixed delay: about 50 us.
; 0xFFFF = never happened (a ~3 s timeout).
; Screen, top to bottom: N1..N5 as 16 squares each (white = 1, MSB left),
; then R0 (the save's first 8 bytes at boot, after N1) and R1 as 8 bytes of
; bits (red separators), then a verdict band: GREEN if R1 = the pattern,
; and a second band GREEN if R0 already held the pattern (a second run).
RAMCODE equ 0x8000
LOG     equ 0x9000      ; N1..N5 words at +0..+9, R0 at +16, R1 at +24
        org 0x0000
        di
        ld sp,0xC000
        ld hl,rc_src
        ld de,RAMCODE
        ld bc,rc_len
        ldir
        jp RAMCODE
        ds 0x100-$,0
sig:    defb "ROMSIG01"
rc_src:
        phase RAMCODE
        ld hl,LOG               ; clear the log
        ld de,LOG+1
        ld bc,63
        ld (hl),0
        ldir
        ld b,7                  ; ~3.2 s: 7 x 65536 x ~7 us
w3:     ld de,0
w3i:    dec de
        ld a,d
        or e
        jr nz,w3i               ; ~0.46 s (dec de 2 + ld 1 + or 1 + jr 3 us)
        djnz w3
        ld bc,5                 ; READ
        call cmd
        call poll_gone
        ld (LOG+0),hl
        ld hl,0x0100
        ld de,LOG+16
        ld bc,8
        ldir                    ; R0
        ld bc,7                 ; STOP
        call cmd
        call poll_back
        ld (LOG+2),hl
        ld bc,6                 ; WRITE: 0x100 pad, the pattern
        call cmd
        ld b,0
        ld de,0x100
pad:    ld c,0xEE
        ld a,(bc)
        dec de
        ld a,d
        or e
        jr nz,pad
        ld hl,pattern
        ld e,8
wr:     ld c,(hl)
        ld a,(bc)
        inc hl
        dec e
        jr nz,wr
        ld bc,7                 ; STOP = commit
        call cmd
        call poll_back
        ld (LOG+4),hl
        ld bc,5                 ; READ again
        call cmd
        call poll_gone
        ld (LOG+6),hl
        ld hl,0x0100
        ld de,LOG+24
        ld bc,8
        ldir                    ; R1
        ld bc,7
        call cmd
        call poll_back
        ld (LOG+8),hl
        ld hl,0x0100            ; R2: what bank 0 serves after the last stop
        ld de,LOG+32
        ld bc,8
        ldir
        ld bc,0x7F00            ; lower and upper ROM OFF: nothing below
        ld a,0x8D               ; 0x4000 is read again (rev 2)
        out (c),a
        jp draw
cmd:    ld a,(0x133C)
        ld a,(0x25C4)
        ld a,(bc)
        ret
; HL = polls until 0x100..0x107 != the signature (0xFFFF: timeout)
poll_gone:
        ld hl,0
pg1:    call sigeq
        ret nz
        call pdelay
        inc hl
        ld a,h
        and l
        inc a
        jr nz,pg1
        ret
; HL = polls until 0x100..0x107 == the signature
poll_back:
        ld hl,0
pb1:    call sigeq
        ret z
        call pdelay
        inc hl
        ld a,h
        and l
        inc a
        jr nz,pb1
        ret
sigeq:  push hl                 ; Z = bank 0 shows the ROM signature
        ld hl,0x0100
        ld de,sigram
        ld b,8
sq1:    ld a,(de)
        cp (hl)
        jr nz,sq2
        inc hl
        inc de
        djnz sq1
sq2:    pop hl
        ret
pdelay: ld b,8                  ; ~ 40 us
pd1:    djnz pd1
        ret
sigram: defb "ROMSIG01"
pattern: defb 0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88
draw:   ld hl,crtc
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
        ld a,0x8D               ; mode 1, both ROMs off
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
        ld hl,0xC000
        ld de,0xC001
        ld bc,0x3FFF
        ld (hl),0
        ldir
        ld b,0                  ; N1..N5: rows 1,3,5,7,9
dn:     push bc
        ld a,b
        add a,a
        ld l,a
        ld h,0
        ld de,LOG
        add hl,de
        ld e,(hl)
        inc hl
        ld d,(hl)
        ld a,b
        add a,a
        inc a                   ; row 2b+1
        call bits16
        pop bc
        inc b
        ld a,b
        cp 5
        jr nz,dn
        ld a,12
        ld hl,LOG+16
        call bits8              ; R0
        ld a,14
        ld hl,LOG+24
        call bits8              ; R1
        ld a,16
        ld hl,LOG+32
        call bits8              ; R2
        ld hl,LOG+24            ; verdict: R1 = the pattern
        ld de,pattern_rom
        call cmp8
        ld c,0x0F
        jr z,v1
        ld c,0xFF
v1:     ld a,18
        call row_fill
        ld a,19
        call row_fill
        ld hl,LOG+16            ; R0 = the pattern (a second run)
        ld de,pattern_rom
        call cmp8
        ld c,0x0F
        jr z,v2
        ld c,0x00
v2:     ld a,21
        call row_fill
        ld a,22
        call row_fill
halt_:  jr halt_
cmp8:   ld b,8
cm:     ld a,(de)
        cp (hl)
        ret nz
        inc hl
        inc de
        djnz cm
        ret
row_fill:
        call row_addr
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
row_addr:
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
; A = row, DE = a word: 16 squares (3 bytes lit + 1 gap; white 1, dark 0)
bits16: push de
        call row_addr
        pop de
        ld c,16
b16:    sla e
        rl d
        ld a,0xF0               ; white (pen 1)
        jr c,b16w
        ld a,0x0F               ; green-ish frame (pen 2) for a 0
b16w:   push hl
        ld b,7
b16l:   ld (hl),a
        inc hl
        ld (hl),a
        inc hl
        ld (hl),a
        dec hl
        dec hl
        push de
        ld de,0x0800
        add hl,de
        pop de
        djnz b16l
        pop hl
        inc hl
        inc hl
        inc hl
        inc hl
        dec c
        jr nz,b16
        ret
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

pattern_rom: defb 0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x52,0x4C
        dephase
rc_len  equ $-rc_src
