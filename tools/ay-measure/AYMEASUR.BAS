10 ' AY-3-8912 volume curve and mix measurement (konCePCja tools/ay-measure)
20 ' Time is kept by a frame-flyback event that counts frames. A "mark" is a
21 ' frame number. CALL &A050,r,v,n: at the mark, set PSG register r to v,
22 ' and the next mark is n frames later. CALL &A010,n: the same, no write.
23 ' CALL &A000,r,v: set r to v now. So BASIC's speed never moves a change.
30 DEFINT a-z:MODE 2:MEMORY &9FFF:FOR i=0 TO 165:READ b$:POKE &A000+i,VAL("&"+b$):NEXT
40 DATA DD,7E,02,DD,4E,00,C3,34,BD,00,00,00,00,00,00,00
41 DATA CD,30,A0,DD,6E,00,DD,66,01,ED,5B,70,A0,19,22,70
42 DATA A0,C9,00,00,00,00,00,00,00,00,00,00,00,00,00,00
43 DATA F3,ED,5B,72,A0,FB,2A,70,A0,EB,B7,ED,52,7C,17,38
44 DATA EF,C9,00,00,00,00,00,00,00,00,00,00,00,00,00,00
45 DATA CD,30,A0,DD,7E,04,DD,4E,02,CD,34,BD,C3,13,A0,00
46 DATA 2A,72,A0,23,22,72,A0,C9,00,00,00,00,00,00,00,00
47 DATA 00,00,00,00,00,00,00,00,00,00,00,00,00,00,00,00
48 DATA 21,32,00,22,70,A0,21,00,00,22,72,A0,21,B0,A0,06
49 DATA 81,0E,00,11,60,A0,C3,D7,BC,00,00,00,00,00,00,00
50 DATA 21,B0,A0,C3,DA,BC
60 ON BREAK GOSUB 2100
80 FOR r=0 TO 13:CALL &A000,r,0:NEXT:CALL &A000,7,&3F
90 PRINT "AY measurement v1. Start the recording, then press a key."
100 CALL &BB18:CALL &A080:PRINT "Running, about 6.5 minutes. Keep the machine quiet."
110 GOSUB 1000
120 ' S1: each channel alone, volume 0..15 up then down, each after a reference
130 FOR r=0 TO 4 STEP 2:CALL &A000,r,61:CALL &A000,r+1,0:NEXT
140 FOR ch=0 TO 2:m=63-2^ch:CALL &A000,7,m:PRINT "S1 channel ";CHR$(65+ch)
150 FOR k=0 TO 31:v=k:IF k>15 THEN v=31-k
160 CALL &A050,8+ch,15,40:CALL &A050,8+ch,v,75:CALL &A050,8+ch,0,10
170 NEXT k,ch
180 ' S3: a tone on channel t while channel d holds a steady (DC) level
190 FOR p=0 TO 2:t=VAL(MID$("001",p+1,1)):d=VAL(MID$("120",p+1,1)):m=63-2^t
200 CALL &A000,7,m:PRINT "S3 tone ";CHR$(65+t);", DC on ";CHR$(65+d)
210 FOR i=0 TO 3:CALL &A050,8+d,VAL(MID$("00081215",2*i+1,2)),25
220 FOR j=0 TO 3:CALL &A050,8+t,VAL(MID$("15120804",2*j+1,2)),60:CALL &A050,8+t,0,10:NEXT j,i
230 CALL &A000,8+d,0:NEXT p
240 ' S5: one slow envelope ramp up on channel A (16 steps on an AY, 32 on a YM)
250 PRINT "S5 envelope":CALL &A000,7,&3E:CALL &A000,11,255:CALL &A000,12,255
260 CALL &A050,8,16,0:CALL &A050,13,13,900:CALL &A050,8,0,25
270 ' S6: volume 15 at nine tone periods, for the board's frequency response
280 PRINT "S6 frequency response":CALL &A050,8,15,0
290 FOR i=0 TO 8:pr=VAL(MID$("1250 625 312 125  61  31  12   6   4",4*i+1,4))
300 CALL &A050,0,pr MOD 256,0:CALL &A050,1,pr\256,100:NEXT
310 CALL &A050,8,0,25
320 ' S7: a steady tone while you turn the volume knob
330 CALL &A000,0,61:CALL &A000,1,0
340 PRINT "S7: turn the volume knob fully down and back up now (20 s)"
350 CALL &A050,8,15,1000:CALL &A050,8,0,25
360 PRINT "Noise floor":CALL &A010,100
370 GOSUB 1000:CALL &A010,0:GOSUB 2000:PRINT "Done. Stop the recording.":END
1000 ' sync burst: all three channels at period 31, volume 15, 1 s, then 1 s off
1010 PRINT "sync":FOR r=0 TO 4 STEP 2:CALL &A000,r,31:CALL &A000,r+1,0:NEXT:CALL &A000,7,&38
1020 CALL &A050,8,15,0:CALL &A050,9,15,0:CALL &A050,10,15,50
1030 CALL &A050,8,0,0:CALL &A050,9,0,0:CALL &A050,10,0,50:RETURN
2000 ' stop: silence the chip, take the frame counter off the firmware's list
2010 CALL &A0A0:FOR r=8 TO 10:CALL &A000,r,0:NEXT:CALL &A000,7,&3F:RETURN
2100 GOSUB 2000:PRINT "Stopped.":END
