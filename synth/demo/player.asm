; EMPTY-32 test player for the Atari 7800. Built by build.js
        processor 6502
INPTCTRL = $01
BACKGRND = $20
MSTAT    = $28
DPPH     = $2C
DPPL     = $30
CHBASE   = $34
OFFSET   = $38
CTRL     = $3C
SWCHA    = $0280
E32DATA  = $0410
E32STAT  = $0411
SCREEN   = $1800        ; 24 rows x 32

        seg.u zp
        org $40
ptr     ds 2
bank    ds 1
tune    ds 1
wait    ds 1
count   ds 1
tmp     ds 1
dst     ds 2
state   ds 1            ; 1 = next is a note, 2 = next is a velocity
chan    ds 1
joyold  ds 1
found   ds 1
level   ds 16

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
        lda txtfoot,x
        sta SCREEN+22*32,x
        dex
        bpl hdr

        lda #$C0
        sta joyold
        lda E32STAT
        and #$7F
        cmp #$32
        bne nodev
        inc found
        jsr loadtune
        jmp video
nodev   ldx #31
nd1     lda txtnone,x
        sta SCREEN+2*32,x
        dex
        bpl nd1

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
        jsr play
        jsr meters
        jsr stick
        jmp main

vblank  bit MSTAT
        bmi vblank
vb1     bit MSTAT
        bpl vb1
        rts

; ---- joystick left/right: change tune
stick   lda SWCHA
        and #$C0
        cmp joyold
        beq stx1
        sta joyold
        cmp #$40                ; right is bit 7, low = pushed
        beq next
        cmp #$80
        beq prev
stx1    rts
next    ldx tune
        inx
        cpx #NTUNES
        bcc setup
        ldx #0
        beq setup
prev    ldx tune
        dex
        bpl setup
        ldx #NTUNES-1
setup   stx tune
        jsr silence
        ; fall through

; ---- show the tune's text and start it
loadtune
        ldx tune
        lda tunebnk,x
        sta bank
        sta $8000
        lda tunelo,x
        sta ptr
        lda tunehi,x
        sta ptr+1
        ldx #0                  ; title and composer: rows 2, 3
lt1     jsr getbyte
        sta SCREEN+2*32,x
        inx
        cpx #64
        bne lt1
        lda #<(SCREEN+5*32)     ; 16 channel names: rows 5-20
        sta dst
        lda #>(SCREEN+5*32)
        sta dst+1
        ldx #16
lt2     lda #0
        sta tmp
lt3     jsr getbyte
        ldy tmp
        sta (dst),y
        inc tmp
        lda tmp
        cmp #16
        bne lt3
        lda dst
        clc
        adc #32
        sta dst
        bcc lt4
        inc dst+1
lt4     dex
        bne lt2
        stx state
        ldx #15
        lda #0
lt5     sta level,x
        dex
        bpl lt5
        lda #30                 ; half a second between tunes
        sta wait
        rts

; ---- all sound off, all channels
silence ldx #15
sl1     txa
        ora #$B0
        jsr send
        lda #120
        jsr send
        lda #0
        jsr send
        dex
        bpl sl1
        rts

; ---- one frame of music: n = n bytes to send, $FD n = wait, $FE = end
play    lda wait
        beq pl1
        dec wait
        rts
pl1     jsr getbyte
        cmp #$FE
        bne pl0
        jmp next
pl0
        cmp #$FD
        bne pl2
        jsr getbyte
        sta wait
        rts
pl2     sta count
        cmp #0
        beq plx
pl3     jsr getbyte
        jsr send
        jsr watch
        dec count
        bne pl3
plx     rts

; ---- send A to the synth once there is room
send    bit E32STAT
        bmi send
        sta E32DATA
        rts

; ---- note-ons drive the meters
watch   cmp #0
        bpl wdata
        ldy #0
        sty state
        tay
        and #$F0
        cmp #$90
        bne wx
        tya
        and #$0F
        sta chan
        inc state
wx      rts
wdata   ldy state
        beq wx
        dey
        beq wnote
        ldy chan
        cmp level,y
        bcc w1
        sta level,y
w1      lda #1
        sta state
        rts
wnote   inc state
        rts

getbyte ldy #0
        lda (ptr),y
        inc ptr
        bne gbx
        inc ptr+1
        ldy ptr+1
        cpy #$C0
        bne gbx
        ldy #$80
        sty ptr+1
        inc bank
        ldy bank
        sty $8000
gbx     rts

; ---- 16 meters, 14 cells each
meters  lda #<(SCREEN+5*32+17)
        sta dst
        lda #>(SCREEN+5*32+17)
        sta dst+1
        ldx #0
mt1     lda level,x
        sec
        sbc #3
        bcs mt2
        lda #0
mt2     sta level,x
        lsr
        lsr
        lsr
        sta tmp
        ldy #13
mt3     lda #0
        cpy tmp
        bcs mt4
        lda #96                 ; block
mt4     sta (dst),y
        dey
        bpl mt3
        lda dst
        clc
        adc #32
        sta dst
        bcc mt5
        inc dst+1
mt5     inx
        cpx #16
        bne mt1
        rts

irq     rti

colors  .byte $0F,$1C,$0A,$C8,$9A,$3A,$5A,$06

        include "build/data.inc"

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
