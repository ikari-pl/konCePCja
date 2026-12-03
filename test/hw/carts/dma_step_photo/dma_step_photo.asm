; DMA step-timing photo (2026-11-25).
; Mode 1: every char row's first line white (the ruler), the rest blue (pen
; 3).  At line 10 a raster interrupt starts DMA channel 0 on a list of four
; steps [LOAD PSG R8 = 0, PAUSE 37, INT] then STOP.  Each DMA interrupt
; flips pen 3 between blue and red - so the screen shows bands whose
; HEIGHT is one step: 38 lines if the LOAD's own slot adds to the pause,
; 37 if it does not.  Every frame starts again at line 10.
LIST    equ 0x9000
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
        ld a,0x54
        out (c),a
        ld hl,0xC000            ; ra 0 lines white, the rest blue
        ld bc,0x0800
w0:     ld (hl),0xF0
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,w0
        ld hl,0xC800
        ld bc,0x37C0
w1:     ld (hl),0xFF
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,w1
        ld hl,LIST              ; 4 x [LOAD R8,0 ; PAUSE 37 ; INT] ; STOP
        ld b,4
bl:     ld (hl),0x00            ; LOAD R8, 0: 0x0800
        inc hl
        ld (hl),0x08
        inc hl
        ld (hl),37              ; PAUSE 37: 0x1025
        inc hl
        ld (hl),0x10
        inc hl
        ld (hl),0x10            ; INT: 0x4010
        inc hl
        ld (hl),0x40
        inc hl
        djnz bl
        ld (hl),0x20            ; STOP: 0x4020
        inc hl
        ld (hl),0x40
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
        ld (0x6805),a           ; IVR: DMA status cleared by the acknowledge
        ld (PHASE),a
        ld a,10
        ld (0x6800),a           ; raster interrupt at line 10
        ei
stop:   jr stop
isr:    push af
        push bc
        push hl
        ld a,(0x6C0F)           ; DCSR: bit 7 = a raster acknowledge
        rla
        jr nc,isr_dma
        ld bc,0x7F03            ; the raster interrupt: blue, start the DMA
        out (c),c
        ld a,0x55
        out (c),a
        xor a
        ld (PHASE),a
        ld hl,LIST
        ld (0x6C00),hl
        ld (0x6C02),a           ; prescaler 0
        ld a,0x01
        ld (0x6C0F),a           ; channel 0 on
        jr isr_x
isr_dma:
        ld a,(PHASE)            ; a DMA step: flip pen 3
        xor 1
        ld (PHASE),a
        ld bc,0x7F03
        out (c),c
        ld a,0x4C               ; red
        jr nz,isr_c
        ld a,0x55               ; blue
isr_c:  out (c),a
isr_x:  pop hl
        pop bc
        pop af
        ei
        ret
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x4B,0x52,0x55
knock:  defb 0xFF,0x00,0xFF,0x77,0xB3,0x51,0xA8,0xD4,0x62,0x39,0x9C,0x46,0x2B,0x15,0x8A,0xCD,0xEE
