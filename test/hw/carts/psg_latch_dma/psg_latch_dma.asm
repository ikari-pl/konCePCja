; PSG latch vs DMA (2026-11-25).
; DMA channel 0 writes PSG register 8 (volume A = 0, silent) on EVERY line
; (a list of 320 LOADs, restarted by a raster interrupt each frame).  The
; CPU reads PSG register 14 (keyboard row 0, nothing pressed: 0xFF) with the
; keyboard-scan sequence of a real program, forever.  A read that is not 0xFF means the
; DMA's LOAD changed the PSG's selected register between our select and our
; read.  Screen: GREEN = no bad read so far; RED = bad reads seen, and a
; white bar along the top grows one byte (4 pixels) per bad read.
; Do NOT touch any key or the pads while it runs.
LIST    equ 0x9000
BAD     equ 0x8000          ; word: the bad reads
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
        ld a,0x89               ; mode 1, upper ROM off
        out (c),a
        ld a,0x00               ; pen 0 green
        out (c),a
        ld a,0x56
        out (c),a
        ld a,0x10               ; border green
        out (c),a
        ld a,0x56
        out (c),a
        ld a,0x03               ; pen 3 white
        out (c),a
        ld a,0x4B
        out (c),a
        ld hl,0xC000            ; screen: pen 0
        ld de,0xC001
        ld bc,0x3FFF
        ld (hl),0
        ldir
        ld hl,LIST              ; 320 x LOAD R8,0 ; STOP
        ld b,0
        ld c,2                  ; 2 x 160 = 320
bl:     ld (hl),0x00
        inc hl
        ld (hl),0x08
        inc hl
        djnz bl0
        dec c
        jr z,bld
        ld b,64                 ; second round: 64 more (256 + 64)
        jr bl
bl0:    jr bl
bld:    ld (hl),0x20            ; STOP
        inc hl
        ld (hl),0x40
        ld hl,0
        ld (BAD),hl
        ld a,7                  ; AY R7: port A input, tones off
        ld bc,0xF40E
        out (c),a
        ld bc,0xF6C0
        out (c),c
        ld bc,0xF600
        out (c),c
        ld a,0x3F
        ld bc,0xF40E
        out (c),a
        ld bc,0xF680
        out (c),c
        ld bc,0xF600
        out (c),c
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
        ld a,1
        ld (0x6800),a           ; raster interrupt at line 1
        ei
main:   ld e,0                  ; row 0
        call ks_read
        cp 0xFF
        jr z,main
        ld hl,(BAD)             ; a bad read
        inc hl
        ld (BAD),hl
        ld bc,0x7F00            ; red
        out (c),c
        ld a,0x4C
        out (c),a
        ld a,0x10
        out (c),a
        ld a,0x4C
        out (c),a
        ld de,0xC000-1          ; the bar: byte BAD-1 of the top lines
        add hl,de
        ld a,h
        cp 0xC8
        jr nc,main
        ld (hl),0xFF
        jr main
; the keyboard scan, verbatim from a real program, E = the row
ks_read:
        ld    bc,0xF782
        out   (c),c
        ld    bc,0xF40E
        ld    a,14
        out   (c),a
        ld    bc,0xF6C0
        out   (c),c
        ld    bc,0xF600
        out   (c),c
        ld    bc,0xF792
        out   (c),c
        ld    a,0x40
        or    e
        ld    bc,0xF600
        out   (c),a
        ld    bc,0xF40E
        in    a,(c)
        ld    bc,0xF600
        out   (c),c
        ret
isr:    push af
        push hl
        ld hl,LIST              ; restart the DMA list each frame
        ld (0x6C00),hl
        xor a
        ld (0x6C02),a
        ld a,0x01
        ld (0x6C0F),a
        pop hl
        pop af
        ei
        ret
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
