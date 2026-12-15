; EMPTY-32 player test: sends one whole MIDI file to the sound chip, says
; "play", and then does nothing for the music. Built by build-upload.js
        processor 6502
INPTCTRL = $01
INPT4    = $0C
BACKGRND = $20
MSTAT    = $28
DPPH     = $2C
DPPL     = $30
CHBASE   = $34
OFFSET   = $38
CTRL     = $3C
E32STAT  = $0411
E32CMD   = $0412        ; W: command    R: bit 7 = playing
E32SONG  = $0413        ; W: the file   R: meter
SCREEN   = $1800        ; 24 rows x 32

        seg.u zp
        org $40
ptr     ds 2
bank    ds 1
left    ds 2            ; bytes still to send (counted up to 0)
tmp     ds 1
dst     ds 2
fireold ds 1
paused  ds 1
found   ds 1

        seg code
        org $C000
start   sei
        cld
        lda #$07
        sta INPTCTRL
        ldx #$FF
        txs
        lda #$7F
        sta CTRL                ; DMA off
        lda #0
        sta OFFSET
        sta BACKGRND
        ldx #$40
zpclr   sta $00,x
        inx
        bne zpclr
        ldx #0
scrclr  sta SCREEN,x
        sta SCREEN+$100,x
        sta SCREEN+$200,x
        inx
        bne scrclr
        ldx #7
palset  txa
        asl
        asl
        tay
        lda colors,x
        sta $0022,y
        dex
        bpl palset

        ldx #31
hdr     lda txthead,x
        sta SCREEN,x
        lda txttitle,x
        sta SCREEN+2*32,x
        lda txtby,x
        sta SCREEN+3*32,x
        lda txtfoot,x
        sta SCREEN+22*32,x
        dex
        bpl hdr
        ldx #0
names   lda txtnames,x          ; 16 rows of 16
        jsr putname
        inx
        bne names

        lda E32STAT
        and #$7F
        cmp #$32
        beq device
        ldx #31
nd1     lda txtnone,x
        sta SCREEN+2*32,x
        dex
        bpl nd1
        jmp video
device  inc found
        jsr upload
        lda #2                  ; play, looped
        sta E32CMD

video   jsr vblank
        lda #>dll
        sta DPPH
        lda #<dll
        sta DPPL
        lda #>font
        sta CHBASE
        lda #$43                ; DMA on, 320A
        sta CTRL

main    jsr vblank
        lda found
        beq main
        jsr meters
        jsr fire
        jmp main

vblank  bit MSTAT
        bmi vblank
vb1     bit MSTAT
        bpl vb1
        rts

; ---- the whole song, as fast as the 6502 can go
upload  lda #5                  ; new song
        sta E32CMD
        lda #0
        sta bank
        sta $8000
        sta ptr
        lda #$80
        sta ptr+1
        lda #<(0-SONGLEN)
        sta left
        lda #>(0-SONGLEN)
        sta left+1
        ldy #0
up1     lda (ptr),y
        sta E32SONG
        inc left
        bne up2
        inc left+1
        beq updone
up2     iny
        bne up1
        inc ptr+1
        lda ptr+1
        cmp #$C0
        bne up1
        lda #$80
        sta ptr+1
        inc bank
        lda bank
        sta $8000
        jmp up1
updone  rts

; ---- name character A, number X: row X / 16, column X & 15
putname sta tmp
        txa
        lsr
        lsr
        lsr
        lsr
        tay
        lda rowlo,y
        sta dst
        lda rowhi,y
        sta dst+1
        txa
        and #15
        tay
        lda tmp
        sta (dst),y
        rts

; ---- fire: pause / resume
fire    lda INPT4
        and #$80
        cmp fireold
        beq fx
        sta fireold
        cmp #0                  ; low = pushed
        bne fx
        lda paused
        eor #1
        sta paused
        beq fresume
        lda #3
        sta E32CMD
        rts
fresume lda #4
        sta E32CMD
fx      rts

; ---- 16 meters, 14 cells each: the chip says how loud each channel is
meters  ldx #0
mt1     txa
        ora #$10
        sta E32CMD
        lda E32SONG
        lsr
        lsr
        lsr
        lsr
        sta tmp
        lda rowlo,x
        clc
        adc #17
        sta dst
        lda rowhi,x
        adc #0
        sta dst+1
        ldy #13
mt3     lda #0
        cpy tmp
        bcs mt4
        lda #96                 ; block
mt4     sta (dst),y
        dey
        bpl mt3
        inx
        cpx #16
        bne mt1
        rts

irq     rti

rowlo
R       set 5
        repeat 16
        .byte <(SCREEN+R*32)
R       set R+1
        repend
rowhi
R       set 5
        repeat 16
        .byte >(SCREEN+R*32)
R       set R+1
        repend

colors  .byte $0F,$1C,$0A,$C8,$9A,$3A,$5A,$06

        include "build/udata.inc"

        align 256
dll     .byte $0F,>blank,<blank, $08,>blank,<blank
R       set 0
        repeat 24
        .byte $07,>(dls+R*8),<(dls+R*8)
R       set R+1
        repend
        .byte $0F,>blank,<blank, $09,>blank,<blank
dls
; one 32-character line per row: address, $60 = indirect, palette
        mac row
        .byte <(SCREEN+{1}*32),$60,>(SCREEN+{1}*32),{2}*32,16, 0,0,0
        endm
        row 0,0
        row 1,0
        row 2,1
        row 3,2
        row 4,0
R       set 5
        repeat 16
        row R,(3+((R-5)&3))
R       set R+1
        repend
        row 21,7
        row 22,7
        row 23,7
blank   .byte 0,0

        org $F000
font    include "build/font.inc"

        org $FFF8
        .byte $FF,$C7           ; region byte; code starts at $C000
        .word irq, start, irq
