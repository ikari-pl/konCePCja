; Power-on RAM map (2026-11-25).  Runs from the cartridge ROM
; and writes no RAM page before it has been classified.
; Pages: base RAM 0x4000-0xFFFF (192) and the 128 KB expansion's banks 4..7
; (0x7F00 <- 0xC4..0xC7 maps bank n at 0x4000; 4 x 64).  0x0000-0x3FFF is
; not read (the cartridge ROM sits over it).
; Flags per page: bit0 saw 0x00, bit1 saw 0xFF, bit2 saw another value.
; Results at 0x8000 + index (pages 0x80 / 0x81 classified first, inline).
; Raw first 8 bytes kept: 0x8000, 0xC000, 0x4000 (base), 0x4000 (bank 4).
; Screen (mode 0): 14 rows x 32 squares, one per page in address order -
; rows 1-6 base 0x4000-0xFFFF, rows 7-14 banks 4..7 (2 rows each).
; blue = all 0x00, white = all 0xFF, green = only 00 / FF mixed, red = other.
; Rows 16-19: the raw bytes as bits (white 1, blue 0, red between bytes).
RES     equ 0x8000
RAW     equ 0x81E0
TMP     equ 0x81D0
        macro CLSINL page       ; A = flags of the page; HL, D used
        ld hl,page*256
        ld d,0
.l:     ld a,(hl)
        or a
        jr nz,.a
        set 0,d
        jr .n
.a:     inc a
        jr nz,.b
        set 1,d
        jr .n
.b:     set 2,d
.n:     inc l
        jr nz,.l
        ld a,d
        endm
        org 0x0000
        di
        ld bc,0x7FC0            ; base RAM mapping
        out (c),c
        ld c,0x88               ; RMR: mode 0, UPPER ROM OFF (the Plus maps the
        out (c),c               ; cart's page 1 at 0xC000 at power-on), lower ON
        ifdef TESTSTRIPE        ; test build only: page 0x90 = 00 / FF stripes
        ld hl,0x9000            ; (expect one green square: index 0x50, screen row 3, column 16)
.ts:    ld a,l
        and 4
        jr z,.t0
        ld a,0xFF
.t0:    ld (hl),a
        inc l
        jr nz,.ts
        endif
        CLSINL 0x80
        ld e,a
        CLSINL 0x81
        ld (TMP+1),a            ; page 0x81 is classified: usable now
        ld a,e
        ld (TMP),a
        ld sp,TMP               ; the stack: 0x81C0..0x81CF
        ld hl,0x8000            ; raw bytes BEFORE RES overwrites 0x8000
        ld de,RAW
        ld bc,8
        ldir
        ld hl,0xC000
        ld bc,8
        ldir
        ld hl,0x4000
        ld bc,8
        ldir
        ld a,(TMP)
        ld (RES+0x40),a
        ld a,(TMP+1)
        ld (RES+0x41),a
        ld b,0x40               ; base pages 0x40..0xFF (not 0x80 / 0x81)
pl:     ld a,b
        cp 0x80
        jr nz,pl1
        ld b,0x82
pl1:    ld h,b
        call clspage
        ld c,a
        ld a,b
        sub 0x40
        ld l,a
        ld h,RES/256
        ld (hl),c
        inc b
        jr nz,pl
        ld ix,RES+0xC0          ; banks 4..7: RES+0xC0 .. RES+0x1BF
        ld a,0xC4
bk:     ld bc,0x7F00
        out (c),a
        ld (TMP+2),a
        cp 0xC4
        jr nz,bk1
        ld hl,0x4000
        ld de,RAW+24
        ld bc,8
        ldir
bk1:    ld b,0x40
bp:     ld h,b
        call clspage
        ld (ix+0),a
        inc ix
        inc b
        ld a,b
        cp 0x80
        jr nz,bp
        ld a,(TMP+2)
        inc a
        cp 0xC8
        jr nz,bk
        ld bc,0x7FC0
        out (c),c
        ld c,0x88               ; (RMR unchanged: upper ROM still off)
        out (c),c
        jp draw
; H = page -> A = flags; L, D, A used
clspage:
        ld l,0
        ld d,0
cp1:    ld a,(hl)
        or a
        jr nz,cp2
        set 0,d
        jr cp4
cp2:    inc a
        jr nz,cp3
        set 1,d
        jr cp4
cp3:    set 2,d
cp4:    inc l
        jr nz,cp1
        ld a,d
        ret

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
        ld a,0x88               ; mode 0, upper ROM off, lower ROM ON (we run there)
        out (c),a
        ld hl,inks
        ld e,0
ink:    out (c),e
        ld a,(hl)
        out (c),a
        inc hl
        inc e
        ld a,e
        cp 5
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
        ld hl,RES               ; 448 squares
        ld b,1                  ; screen row
sq_r:   ld c,0                  ; column
sq_c:   ld a,(hl)
        inc hl
        push hl
        push bc
        cp 4
        jr c,sq1
        ld a,4
sq1:    ld e,a
        ld d,0
        ld hl,both
        add hl,de
        ld a,(hl)
        ld hl,left
        add hl,de
        ld e,(hl)
        ld d,a                  ; D = both pixels, E = left pixel only
        ld a,b
        call row_addr           ; HL = row start
        ld a,c
        add a,a
        add a,8
        add a,l
        ld l,a
        jr nc,sq2
        inc h
sq2:    ld b,6
sq3:    ld (hl),d
        inc hl
        ld (hl),e
        dec hl
        ld a,h
        add a,8
        ld h,a
        djnz sq3
        pop bc
        pop hl
        inc c
        ld a,c
        cp 32
        jr nz,sq_c
        inc b
        ld a,b
        cp 15
        jr nz,sq_r
        ld hl,RAW               ; 4 rows of raw bits
        ld b,16
bi_r:   push bc
        ld a,b
        push hl
        call row_addr
        ld de,4
        add hl,de
        ex de,hl                ; DE = screen
        pop hl
        ld c,8
bi_b:   ld a,(hl)
        inc hl
        ld b,8
bi_1:   rlca
        push af
        ld a,0x0C               ; white
        jr c,bi_2
        ld a,0xC0               ; blue
bi_2:   call put6
        pop af
        djnz bi_1
        ld a,0x30               ; red separator
        call put6
        dec c
        jr nz,bi_b
        pop bc
        inc b
        ld a,b
        cp 20
        jr nz,bi_r
halt_:  jr halt_
; A -> HL = 0xC000 + A * 80
row_addr:
        ld l,a
        ld h,0
        add hl,hl
        add hl,hl
        add hl,hl
        add hl,hl
        push de
        ld d,h
        ld e,l
        add hl,hl
        add hl,hl
        add hl,de
        ld de,0xC000
        add hl,de
        pop de
        ret
; A into (DE) on 6 lines, DE + 1
put6:   push de
        push bc
        ld b,6
p6:     ld (de),a
        push af
        ld a,d
        add a,8
        ld d,a
        pop af
        djnz p6
        pop bc
        pop de
        inc de
        ret
both:   defb 0x00,0xC0,0x0C,0xCC,0x30
left:   defb 0x00,0x80,0x08,0x88,0x20
crtc:   defb 63,40,46,0x8E,38,0,25,30,0,7,0,0,0x30,0x00
inks:   defb 0x54,0x55,0x4B,0x52,0x4C   ; black, bright blue, white, green, red
