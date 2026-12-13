; Z80 instruction timing (generated).
; Ten bands, 20 lines apart.  Each: a raster interrupt (CPU HALTed - a fixed
; response), then for ~17 lines pen 0 toggles RED / GREEN; each half period =
; OUT (4 us) + the sequence x 6; one period ends with DEC D (1) + JP NZ (3).
; The ruler: pen 0 / grey (pen 1) in alternate characters (1 us each).
; Documented CPC periods (us):
;   band 0 NOP              1 us x 6 -> period 24 us
;   band 1 LD L,(IX+0)      5 us x 6 -> period 72 us
;   band 2 EX (SP),HL       6 us x 6 -> period 84 us
;   band 3 OUT (C),C        4 us x 6 -> period 60 us
;   band 4 PUSH BC:POP BC   7 us x 6 -> period 96 us
;   band 5 EXX:LDI:EXX      7 us x 6 -> period 96 us
;   band 6 INC (HL)         3 us x 6 -> period 48 us
;   band 7 RES 0,(IX+0)     7 us x 6 -> period 96 us
;   band 8 ADD HL,HL        3 us x 6 -> period 48 us
;   band 9 CALL:RET         8 us x 6 -> period 108 us
SCR     equ 0x9000
band    equ 0xA000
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
        xor a
        out (c),a
        ld a,0x54
        out (c),a
        ld a,1
        out (c),a
        ld a,0x40
        out (c),a
        ld a,0x10
        out (c),a
        ld a,0x54
        out (c),a
        xor a
        out (c),a
        ld hl,0xC000
        ld bc,0x1000
rul:    ld (hl),0x00
        inc hl
        ld (hl),0x00
        inc hl
        ld (hl),0xF0
        inc hl
        ld (hl),0xF0
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,rul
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
        ld (band),a
        ld a,(lines)
        ld (0x6800),a
        ei
idle:   halt
        jr idle
isr:    ld a,(band)
        add a,a
        ld l,a
        ld h,0
        ld de,jt
        add hl,de
        ld e,(hl)
        inc hl
        ld d,(hl)
        ex de,hl
        ld bc,0x7F00
        ld e,0x4C               ; red
        ld a,0x56               ; green
        jp (hl)
done:   ld a,0x54               ; black until the next band
        out (c),a
        ld a,(band)
        inc a
        cp 10
        jr c,dn1
        xor a
dn1:    ld (band),a
        ld e,a
        ld d,0
        ld hl,lines
        add hl,de
        ld a,(hl)
        ld (0x6800),a
        ei
        ret
b0:                     ; NOP: period 24 us, 45 periods
        ld d,45
l0:     out (c),e
        nop
        nop
        nop
        nop
        nop
        nop
        out (c),a
        nop
        nop
        nop
        nop
        nop
        nop
        dec d
        jp nz,l0
        jp done
b1:                     ; LD L,(IX+0): period 72 us, 15 periods
        ld ix,SCR
        ld d,15
l1:     out (c),e
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        out (c),a
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        ld l,(ix+0)
        dec d
        jp nz,l1
        jp done
b2:                     ; EX (SP),HL: period 84 us, 12 periods
        ld d,12
l2:     out (c),e
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        out (c),a
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        ex (sp),hl
        dec d
        jp nz,l2
        jp done
b3:                     ; OUT (C),C: period 60 us, 18 periods
        ld d,18
l3:     out (c),e
        out (c),c
        out (c),c
        out (c),c
        out (c),c
        out (c),c
        out (c),c
        out (c),a
        out (c),c
        out (c),c
        out (c),c
        out (c),c
        out (c),c
        out (c),c
        dec d
        jp nz,l3
        jp done
b4:                     ; PUSH BC:POP BC: period 96 us, 11 periods
        ld d,11
l4:     out (c),e
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        out (c),a
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        push bc
        pop bc
        dec d
        jp nz,l4
        jp done
b5:                     ; EXX:LDI:EXX: period 96 us, 11 periods
        exx
        ld hl,SCR
        ld de,SCR+0x100
        ld bc,0x7F00
        exx
        ld d,11
l5:     out (c),e
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        out (c),a
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        exx
        ldi
        exx
        dec d
        jp nz,l5
        jp done
b6:                     ; INC (HL): period 48 us, 22 periods
        ld hl,SCR
        ld d,22
l6:     out (c),e
        inc (hl)
        inc (hl)
        inc (hl)
        inc (hl)
        inc (hl)
        inc (hl)
        out (c),a
        inc (hl)
        inc (hl)
        inc (hl)
        inc (hl)
        inc (hl)
        inc (hl)
        dec d
        jp nz,l6
        jp done
b7:                     ; RES 0,(IX+0): period 96 us, 11 periods
        ld ix,SCR
        ld d,11
l7:     out (c),e
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        out (c),a
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        res 0,(ix+0)
        dec d
        jp nz,l7
        jp done
b8:                     ; ADD HL,HL: period 48 us, 22 periods
        ld d,22
l8:     out (c),e
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl
        out (c),a
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl
        dec d
        jp nz,l8
        jp done
b9:                     ; CALL:RET: period 108 us, 10 periods
        ld d,10
l9:     out (c),e
        call justret
        call justret
        call justret
        call justret
        call justret
        call justret
        out (c),a
        call justret
        call justret
        call justret
        call justret
        call justret
        call justret
        dec d
        jp nz,l9
        jp done
justret: ret
jt:     defw b0,b1,b2,b3,b4,b5,b6,b7,b8,b9
lines:  defb 2,22,42,62,82,102,122,142,162,182
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
