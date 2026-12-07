# PicoMite changes since the 11-26 review: what is missing

This review covers PicoMite `0dc2553..f2365ea` (2026-11-26 to 2026-12-02, V8.00.00b4 and b5, the threads merge and
Gerad's review of the V7.00.00 code): 62 commits, about 45 of them touching sources. They were checked against FUZIX
`pc3` at `ba776b12c`. The format follows `REVIEW-PICOMITE-2026-11-26.md`, and the decisions in the earlier files
still stand.

**Targets:**
- **SHARED**: FUZIX code that both the board and pc3host compile (mmb2c.py + mmbc, the runtime, mmbedit, the utils).
- **BOARD**: the kernel or hardware only.

Every translator change goes into both mmb2c.py and mmbc, and cgate must stay byte-identical.

**Scope rule** (Peter, 2026-10-24): mmb2c translates programs that already run under MMBasic. Rows cover what a
correct program sees: a wrong result, a crash, or valid code refused. Error messages and error order are out of scope.

**Paths:** **M** = `Applications/mmb2c`, **K** = `Kernel/platform/platform-rpipico`, **U** = K/utils.

**How each row was checked:** **R** = translated and run on Linux; **r** = by reading the code.

## To incorporate

| # | PicoMite | What changed | Ours | Change, size |
|---|---|---|---|---|
| 1 R | ee2a448 (M4) | The web server: a request that arrives in more than one piece (a form's POST, typically) lost its first part. The pieces are now put together, up to 2048 bytes, until WEB TCP READ takes them. | **The same bug.** M/mmb_webs.h:126 reads each arrival to the start of the slot's buffer and sets `mm_webs_len` to it, so a second piece that comes before the program reads replaces the first. | **Done 12-02.** While the slot is unread, an arrival is added to it, up to MMW_REQMAX; what does not fit stays in the socket until the read. websharness's exchange 7 sends a POST's header, then its body 300 ms later, and the program reads once both are in: HEAD's code fails it (the header lost), the new code passes. |
| 2 r | 3654b6e (#163) | WEB CONNECT with no arguments rejoins the saved network unless the link is joined. | M/mmb_net.h:594 treats it as a gate: "WIFI not connected" unless the radio has an address, so a program that calls it to get a dropped link back stops instead. | **Done 12-02.** When the radio has no address, it runs `wifi -f` (the join from /etc/wifi.conf) and raises "WIFI not connected" only if the link is still not up; on a PC (no /dev/sys) unchanged. The manual says so. **Board-tested** (B), radio off, compiled on the board: built against the card's old header, the program stopped with "WIFI not connected"; with this mmb_net.h it joined and MM.INFO(IP ADDRESS) gave the lease, and a second WEB CONNECT with the link up returned at once. |
| 3 r | fb47edc | MM.VER 8.000005 (b5). | 8.000003 (M/mmb_runtime.h:1064). | **Done 12-02**, and the manual's MM.INFO(VERSION) row. |
| 4 r | c9a1f9c | LOAD JPG decodes progressive JPEG files (RP2350 builds): every scan read into a store of the DCT coefficients, 3 bytes a pixel for 4:2:0, then each MCU made from it as a baseline file's. | U/loadjpg.c:263 says "progressive JPEG files are not supported". | **Done 12-02.** picojpeg.c and .h are the firmware's c9a1f9c copies, verbatim, built with -Drp2350 as the firmware builds them (both halves: the image info gains a field). loadjpg gives picojpeg its store through PSRAMIOC_ALLOC and refuses a file whose store does not fit. Tests (R): 21 Pillow twins, progressive against baseline (4:2:0, 4:2:2, 4:4:4, grey; 320x240, 317x213, 64x48, 600x400; restart markers), give the same MCUs; jpgharness draws 105 cases the same (scales 1-8, offsets). Board (B): 420, 444, grey and a scale-2 twin capture the same as their baselines; 1920x1080 loads; 4000x3000 (36 MB) is refused. That last one found a kernel bug: pico-sdk's malloc wrapper **panicked** on a failed allocation instead of returning NULL, so the PSRAMIOC_ALLOC took the board down. The kernel is now built with PICO_MALLOC_PANIC=0. |
| 5 r | 1da5d48 (C10, C8) | Malformed files: hxcmod refuses a pattern number of 128 or more and a song length of 0 or over 128 (both ran past tables); upng refuses a width over 16384 (32-bit size sums wrapped and made the buffers tiny). | U/hxcmod.c is the firmware's pre-fix copy; U/upng.c (our non-streaming adaptation) bounds neither, and its sizes at :1280 and :1301 are 32-bit. A bad file overruns memory in playmod or loadpng, not the kernel. | **Done 12-02.** hxcmod.c is the firmware's fixed copy, byte for byte. upng.c refuses a width or height over 16384 and a picture whose size at 8 bytes a pixel passes 2^31, since this decoder holds the whole picture. A harness put crafted files through both copies (R): song length 200 and 0, and PNGs 16385 x 1, 2^30+1 x 4, 16384 x 16384 and 65536 x 65536, all accepted before and refused now; doppler.mod and 100 x 100 to 16384 x 1 as before. |

## Threads

The threads went into mmb2c on 11-26 (FUZIX 7e68a9373), after most of the PicoMite's threads commits. What came after:

- **ad71b85 (#167, raised from mmb2c's port):** texitint, trot and tstopcut, the CMM2's and PicoMite's new tests, pass
  unchanged under mmb2c on Linux (R).
- **c670222, MAXTHREADS 8:** ours stays 16, as decided (PLAN-threads D2). tpack's "a ninth is refused" differs for that
  reason alone.
- **The whole Bas/threads corpus** (58 programs with output) was run under mmb2c on Linux, headless, with any .in file
  fed at once (R). 25 match (tprio but for the firmware's trailing blank line). 26 differ for known reasons: hardware
  or features not translated here (pins: tpin PEEKs the RP2350's pad registers, a segfault on a PC; SQL, FLASH RUN, CPU SLEEP, LOAD PNG's stack, the network, MAP SET, frame
  timing with no display), EXECUTE (not translated), line numbers in thread errors (left out by design),
  MM.INFO(VARCNT), the 8-thread limit, and ERASE under ON ERROR SKIP (an error path).
- **Not explained yet (7):** tinput, tintown, tintown_p, tintown_r and tkey fail "the busy threads ran while it was
  typed" and "the keys, in order", which may only be the keys arriving all at once from a file; tscreen fails "its
  print position" after PRINT and TEXT, and twrite_p stops, which may only be the missing display. All seven predate
  our port and were not in its corpus. **Run them on pc3host, with a display and typed keys, before calling them
  either way.**
- **2842f67** (CONTINUE), **2875a89** (FLASH and RAM RUN/CHAIN), **a36e7b2** (FILES in a thread: the firmware's heap
  reuse), **2fd5ebe** (CSubYield), **5c72549** (RP2040), **39d5be5** (SQL, USER; CPU SLEEP, which we do not translate):
  N/A.
- **Bas/threads/picofrog** translates and compiles; **Bas/threads/chess** needs a CSUB (N/A).

## Already matches (checked)

3654b6e #162 LGETSTR$ of 255 characters: our temporaries are MM_STRSZ (257) bytes, room for the length, 255 and the NUL (r)
· e7fad02 FILES with the name in a variable: do_fileword takes any string expression (r); LOAD, RAM FILE LOAD and
CMM2 LOAD are N/A · 8ade6c8 greyscale JPEG overrun: loadjpg draws from the MCU buffers and has no row buffer (r) ·
ee2a448 WEB TRANSMIT FILE and PAGE answer 404 when the file will not open (M/mmb_webs.h:319, :469), and a page has
the file's size plus the buffer size (:486), as now on the firmware; one that overflows is cut rather than refused,
an error path (r) · ee2a448 WEB PING and Ctrl-C: ours runs ping(8) (r).

## N/A

- **MQTT** (ee2a448 H3, M7, M6): not built yet (PLAN-web.md section 8). When it is: a message up to 255 characters
  arrives whole, with one interrupt.
- **The firmware's lwIP glue and options** (ee2a448): DNS answers after a timeout, NTP's state, the UDP pcbs, OPTION
  WIFI's hostname and addresses, telnet.
- **Error paths:** 0518dfc (path lengths; ours are FUZIX's), 1da5d48 C5/C6 (WAV and FLAC of more than 2 channels), C9
  (sprite height), cf9a26f, C7 and C13 (PIO DMA, not translated).
- **Not translated:** STEPPER (ebd4dd6, 067ac28), PIO DMA, LIST VARIABLES/COMMANDS/FUNCTIONS/PINS ALL (e008773), the
  paged LIST forms (38e2642).
- **The firmware's own machinery:** 0a1a81d (FRAMEBUFFER on I2C displays), 1da5d48 C12 (Blit's stack), 174c40d (PNG
  tables off the stack), 8be18bf (heap size), ca6b502 (RAM and FLASH slots).
- **The loader and its apps:** f2365ea (Heretic, Hexen), c899e86 (curl.app), df46673.
- **Documentation, release notes, tests and merges:** the rest.

## Since the review: `f2365ea..64e5157` (V8.00.00b6, 2026-12-02 evening)

Eighteen commits, checked against FUZIX `pc3` at `fbb4b2dd4`. Language-visible list confirmed by the PicoMite session.

| # | PicoMite | What changed | Ours | Change, size |
|---|---|---|---|---|
| 19 R | ed562ff, 12e0687 | MM.INFO(STACK FREE): the bytes of stack left before "Stack overflow" (SP less the floor: the heap's end for the main program, a thread's own stack above its guard). MM.INFO(THREAD FREE): the largest block free for a thread's stack and record (with 69cc997, the larger of the SRAM's and the PSRAM's). MM.VER 8.000006. | **THREAD FREE is translated WRONG, silently:** M/mmb2c.py:5839 and mmbc_builtin.c:1650 take any THREAD that is not THREAD LOCK as MM.INFO(THREAD n), so FREE becomes a float variable and the answer is thread 0's state (with OPTION EXPLICIT, "FREE is not declared" when the line runs). STACK FREE is refused by name, as MM.INFO(STACK) always was. MM_VERSION is 8.000005 (mmb_runtime.h:1064). | Both names in mmb2c.py and mmbc, with FUZIX meanings: a thread's C or VM stack (mmb_thread.c: malloc natively, the VM heap under bcrun) and the process's for the main program; THREAD FREE the most a THREAD START could get. Then MM_VERSION 8.000006. When it lands, tell the CMM2 session: CMM2 b7 lists both as known problems of compiled programs, and its runtime takes them at its next re-pin (b7 keeps 07b4c5a29). **S-M** |

**N/A:** 6e35583 (CHAIN's threads: CHAIN is not translated), 69cc997 (RAM FILE LOAD: RAM slots are not translated;
threads' PSRAM fallback: ours come from malloc or the VM heap), 7d8f707 #168 (one TLS record a write and the TLS
poll: the kernel has both, #47 and #52 - net_cyw43.c's write and connect), 8c63b9d (a comment), the apps (Heretic,
Hexen, their saves) and the documentation.

## Still open from earlier reviews

| From | Item | Size |
|---|---|---|
| 11-26 row 15 | WEB SCAN (board: NETIOC_SCAN; pc3host: the OS's scan, or an empty list). **Done 12-02:** NETIOC_SCAN and NETIOC_SCANRD in the kernel, `wifi scan`, and WEB SCAN [a%()] running it; the runtime starts the scan itself, so anything without the request - the gates, pc3host, a Pico Computer 2 - gets an empty list. Board (B): printed, into a LONGSTRING (CR LF, a%(0) the length), and "Array too small" for a three-element array with wifi's output still drained; 2-5 networks a scan, a second or two each. pc3host: an empty list (tests/net) | M |
| 11-26 row 16 | USB: port hub.patch; compare the two RX_TIMEOUT treatments on hardware. **Done 12-02:** usb/hub.patch (over-current and disabled-port recovery, rewritten for 0.21.0's hub.c, code in flash); usb/hcd_rp2040.patch stops EPX on an RX timeout only when it has a transaction on the wire, and a new SETUP closes a stale grace window (the grace window itself FUZIX already had). Board (B), a keyboard behind the hub, both treatments with counters, three boots each: all mounted, no RX timeout of any kind in 75 s, no error latches - they do not differ on this rig, and the report is not reproduced. The hub's recovery paths not made to run (PC3-IRQ-REVIEW.md, addendum) | M |
| 11-26 row 17 | FUZIX #46-#52: **fixed and board-tested 12-02** (130012398, af1b0fa16, 866df9f7f, 4a5896a4a). #52 items 1 and 2 were not provoked. **Closed 12-02**, each with a comment saying what fixed it | close |
| 11-26 row 18 | The board's kernel: dispatch GFXIOC_WARP and GFXIOC_RESIZE, and GETPIXEL's FIXED flag (WARPH and the rest say "not available" there). **Done 12-02:** display_warp.c in the kernel (from flash), RESIZE's overlap scratch from the PSRAM heap, the FIXED flag passed on. Board (B): ten pictures, one per command and form, the same bytes as pc3host's; PIXEL() after MAP reads the fixed colour; timings in PC3-GFX-DESIGN.md | S-M |
| 11-26 decision | Serial ports on the board | M |
| PLAN-threads | Threads on the board (Stage 4: the Thumb switch, statement-counted slices, sizes) | M-L |
| 11-26 rows 2, 6, 14 | Never run on the board: PLAY MODSAMPLE heard, MM.INFO(BBC BUFFER) on the new kernel, #INCLUDE through the board's mmbc | check |
| 10-21 ADD | Bluetooth | L, low priority |
| 12-02 | NOTES-upstream.md: five shared-code findings to file upstream as issues | file |
| 12-02 | The board's `dig` prints wrong A records (two bytes off). **Done 12-02:** upstream's dig.c and gethostbyname.c, plus a fix for name compression past byte 255; on the board dig, ping and htget agree with an independent decoder. The card's dig is the old binary until the next image | S |
| 12-02 | Seven threads tests not explained yet (Threads, above): run on pc3host | check |
| 12-02 | A plain debugger reset (OpenOCD `init; reset run`) of the COM55 board can break the next boot, whichever kernel was running: 5 of 11 hung or panicked, more often when reset at 40 s of uptime than at 75 s (final kernel 0 of 2 at 40 s, 2 of 3 at 75 s; kernel B 0 of 1 at 40 s, 2 of 2 at 75 s). A boot after programming (OpenOCD halts first) never failed (7 of 7), nor a power-on, nor the kernel's own reboot after fsck. Two forms: pc3_clock_init's set_sys_clock_pll spinning on clk_ref's mux with a code address as the source in r1 - the RAM code matches the ELF, but the stack above SP was rewritten after the call, so something else writes core 0's boot stack; and a HardFault into panic before the clocks were set. A panicking boot can leave root to fsck. Not looked into: what a core reset leaves running (the radio, the overclock's regulator, QMI) | check |
