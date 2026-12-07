' WEB SCAN [a%()] - the networks in reach, printed or into a LONGSTRING
' (mmg_web_scan, "wifi scan" underneath).  Under the gates there is no
' radio, which is a PC's answer: the banner and nothing in reach, the
' array emptied.  An array of one element is too small, as on the
' WebMite, before anything is printed.  The board was checked by hand
' (REVIEW-PICOMITE-2026-12-02.md).
DIM a%(100), c%(0)
a%(0) = 99
WEB SCAN
WEB SCAN a%()
PRINT "into the array: "; a%(0)
ON ERROR SKIP : WEB SCAN c%()
PRINT "one element: "; MM.ERRMSG$
