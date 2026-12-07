' The raster commands' pixels: one picture in F through each of
' FRAMEBUFFER WARPH (with and without rows), WARPV, AFFINE, SPAN (inside
' and outside) and BLIT RESIZE (between buffers and within one, the
' overlap the board's kernel copies first), the screen saved after each.
'
' pc3host's image gate keeps the files' sums (tests/images there).  The
' board's kernel and pc3d draw these with the same display_warp.c, and
' on 2026-12-02 the board's files had the same sums as pc3host's, so a
' change to either that moves a pixel shows here.  The last line is
' PIXEL() after MAP: MMBasic's fixed colour for the entry, not the
' screen's.  Under the gates there is no display: it runs, no more.
OPTION DEFAULT INTEGER
MODE 2
FRAMEBUFFER CREATE
DIM o(239), e(319), l(239), rt(239), o2(119), r2(119)
DIM u(0), v(0), du(0), dv(0)
FOR i = 0 TO 239
  o(i) = (i * 7) MOD 50 - 25
  l(i) = i \ 2
  rt(i) = 319 - i \ 3
NEXT
FOR i = 0 TO 119
  o2(i) = (i * 11) MOD 60 - 30
  r2(i) = 239 - i * 2
NEXT
FOR i = 0 TO 319
  e(i) = (i * 5) MOD 40 - 20
NEXT
u(0) = 10 * 65536 : v(0) = 5 * 65536 : du(0) = 60000 : dv(0) = 8000

' the picture: all sixteen entries, diagonals and a ring
FRAMEBUFFER WRITE F
CLS
FOR i = 0 TO 15
  BOX i * 20, 0, 20, 240, 0, , MAP(i)
  LINE 0, i * 15, 319, 239 - i * 15, 1, MAP(15 - i)
NEXT
CIRCLE 160, 120, 60, 3, , MAP(12)
TEXT 100, 100, "WARP", , , , MAP(1)
FRAMEBUFFER WRITE N

CLS : FRAMEBUFFER COPY F, N : SAVE IMAGE "w01copy.bmp"
CLS : FRAMEBUFFER WARPH F, N, o() : SAVE IMAGE "w02warph.bmp"
CLS : FRAMEBUFFER WARPH F, N, o2(), 2, 1, 0, , , r2() : SAVE IMAGE "w03rows.bmp"
CLS : FRAMEBUFFER WARPV F, N, e() : SAVE IMAGE "w04warpv.bmp"
CLS : FRAMEBUFFER AFFINE F, N, u(), v(), du(), dv(), 240 : SAVE IMAGE "w05affine.bmp"
CLS : FRAMEBUFFER SPAN F, N, l(), rt() : SAVE IMAGE "w06span.bmp"
CLS : FRAMEBUFFER SPAN F, N, l(), rt(), , , RGB(BLUE), , 1 : SAVE IMAGE "w07outside.bmp"
CLS : BLIT RESIZE F, N, 0, 0, 320, 240, 40, 30, 240, 180 : SAVE IMAGE "w08shrink.bmp"
CLS : FRAMEBUFFER COPY F, N
BLIT RESIZE N, N, 0, 0, 160, 120, 0, 0, 320, 240 : SAVE IMAGE "w09overlap.bmp"
CLS : FRAMEBUFFER COPY F, N
BLIT RESIZE N, N, 100, 60, 120, 120, 90, 50, 60, 60, 0 : SAVE IMAGE "w10overlap2.bmp"

CLS
PIXEL 5, 5, MAP(2)
MAP(2) = RGB(WHITE) : MAP SET
p1 = PIXEL(5, 5)
MAP RESET
PRINT "pixel after MAP: "; HEX$(p1)
