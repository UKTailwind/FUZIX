#include <kernel.h>
#include <kdata.h>
#include <printf.h>
#include <exec.h>
#include "picosdk.h"
#include "pico_ioctl.h"
#include "config.h"
#include "psram.h"
#include <pico/platform/sections.h>	/* __uninitialized_psram */
#ifdef CONFIG_PC3_DISPLAY
#include "display.h"
#endif
#ifdef CONFIG_PC3_PINLOCK
#include "pinlock.h"
#endif
#ifdef CONFIG_DEV_I2C
#include <i2c.h>		/* struct i2c_msg, for PICOIOC_I2CXFER */
#endif
#include <pico/multicore.h>
#include <pico/bootrom.h>
#include <pico/rand.h>		/* get_rand_32, PICOIOC_RANDOM */
#include <hardware/watchdog.h>
#include <hardware/exception.h>
#include "rawuart.h"

uint8_t sys_cpu = A_ARM;
uint8_t sys_cpu_feat = AF_CORTEX_M0;
uint8_t need_resched;
uaddr_t ramtop = (uaddr_t) PROGTOP;
uint8_t sys_stubs[sizeof(struct exec)];
uint16_t swap_dev = 0xffff;

/* Unused on this port */

void set_cpu_type(void) {}
void map_init(void) {}
void plt_discard(void) {}
void program_vectors(uint16_t* pageptr) {}

void plt_reboot(void)
{
    rawuart_flush_polled();     /* say it before the watchdog bites */
    multicore_reset_core1();
    watchdog_reboot(0, 0, 0);
}

void plt_monitor(void)
{
    /* This is where panic() ends up, so getting the message out is the
     * entire job.  It used to be sleep_ms(1) "wait to print any
     * remaining messages" - about eleven characters at 115200, against
     * panic lines of well over a hundred, and nothing at all if the
     * transmit interrupt cannot run.  Poll the ring out instead. */
    rawuart_flush_polled();
    multicore_reset_core1();
    for(;;) { sleep_until(at_the_end_of_time); }
}

/* Pre-emption support (see tricks.S): user-space PC bounds for the
 * PendSV redirect check. */
uint32_t preempt_lo, preempt_hi;

void preempt_init(void)
{
    preempt_lo = (uint32_t)PROGBASE;
    preempt_hi = (uint32_t)PROGBASE + USERMEM;
    /* PendSV must be the lowest priority exception so it runs only when
     * all other interrupt work is done */
    exception_set_priority(PENDSV_EXCEPTION, PICO_LOWEST_IRQ_PRIORITY);
}

/* Called from the PendSV trampoline (tricks.S) in thread mode on the
 * kernel stack: the pre-emption twin of unix_syscall's tail. The
 * trampoline only fires for user-mode PCs, so we cannot be here inside
 * a syscall or kernel code. */
void preempt_handler(void)
{
    udata.u_insys = 1;
#ifdef CONFIG_PC3_USB_KBD
    {
        /* Thread context on a fresh kernel stack: the safe place to pump
         * the USB host stack when a spinning process has starved it */
        extern void usbkbd_task(void);
        usbkbd_task();
    }
#endif
#ifdef CONFIG_PC3_NET
    {
        /* Same argument as the USB pump above, and the reason the
           network pump needs this site as well as plt_idle: a process
           that never idles and never sleeps on the tty would otherwise
           starve lwIP's timers, and TCP would stall for the length of
           a compile. */
        extern void pc3_net_poll_c(void);
        pc3_net_poll_c();
    }
#endif
    di();
    need_resched = 0;
    if (nready > 1 && runticks >= udata.u_ptab->p_priority) {
        udata.u_ptab->p_status = P_READY;
        plt_switchout();
    }
    ei();
    chksigs();
    udata.u_insys = 0;
}

int plt_dev_ioctl(uarg_t request, char *data)
{
    used(data);
    if (request == PICOIOC_FLASH)
    {
        reset_usb_boot(0, 0);
        return 0;
    }
#ifdef CONFIG_PC3_USB_KBD
    if (request == PICOIOC_KBDMAP)
    {
        extern int kbd_set_layout(const char *name);
        char name[3];
        if (uget(data, name, 2))
            return -1;
        name[2] = 0;
        if (kbd_set_layout(name)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == PICOIOC_CONMIRROR)
    {
        /* data is the value itself, like GFXIOC_FBOPEN's neighbours.
         * The asker is recorded, so that only it hands the screen back
         * (console.c: con_mirror_owner). */
        console_mirror_claim(udata.u_ptab, (int)(intptr_t)data ? 1 : 0);
        return 0;
    }
    if (request == PICOIOC_NUMLOCK)
    {
        extern int usb_kbd_numlock_get(void);
        extern void usb_kbd_numlock_set(int on);
        extern void usb_kbd_numlock_pref_apply(uint16_t vid, uint16_t pid, int on);
        extern int usb_kbd_numlock_led(void);
        extern uint32_t usb_kbd_id(void);
        struct kbd_numlock k;
        uint32_t id;
        if (uget(data, &k, sizeof(k)))
            return -1;
        if (k.set) {
            /* A named keyboard records a preference without touching the
               one in use; unnamed means "the keyboard I am typing on". */
            if (k.vid || k.pid)
                usb_kbd_numlock_pref_apply(k.vid, k.pid, k.on ? 1 : 0);
            else
                usb_kbd_numlock_set(k.on ? 1 : 0);
        }
        id = usb_kbd_id();
        k.on = usb_kbd_numlock_get();
        k.led = usb_kbd_numlock_led();
        k.vid = (uint16_t)(id >> 16);
        k.pid = (uint16_t)id;
        k.pad = 0;
        if (uput(&k, data, sizeof(k)))
            return -1;
        return 0;
    }
    if (request == PICOIOC_KEYDOWN)
    {
        /* usb_kbd_keydown() is MMBasic's fun_keydown by index; here the
           whole snapshot goes out at once so a caller reading the count
           and then the codes cannot see two different instants. */
        extern int usb_kbd_keydown(int n);
        struct kbd_down d;
        int i;

        d.count = (uint8_t)usb_kbd_keydown(0);
        d.mods = (uint8_t)usb_kbd_keydown(7);
        d.locks = (uint8_t)usb_kbd_keydown(8);
        d.pad = 0;
        for (i = 0; i < 6; i++)
            d.key[i] = (uint8_t)usb_kbd_keydown(i + 1);
        d.pad2[0] = d.pad2[1] = 0;
        if (uput(&d, data, sizeof(d)))
            return -1;
        return 0;
    }
#endif
#if defined(CONFIG_PC3_USB_KBD) && !defined(PC3_NO_USB_BUS_RESET)
    if (request == PICOIOC_USBRESET)
    {
        extern void usb_bus_reset(void);
        usb_bus_reset();
        return 0;
    }
#endif
#ifdef CONFIG_PC3_DISPLAY
    /* Everything below draws through the CALLER's own write target, so
     * point the primitives at it before any of them runs.  Unconditional
     * rather than picked out per request: it is a compare and a store,
     * and the one thing that must never happen is a drawing ioctl that
     * was missed off the list landing in another process's layer. */
    display_fb_enter(udata.u_ptab);
    if (request == GFXIOC_MODE)
    {
        int m;
        if (uget(data, &m, sizeof(m)))
            return -1;
        if (display_gfx_mode(m) < 0) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_PAL)
    {
        int v;
        if (uget(data, &v, sizeof(v)))
            return -1;
        display_gfx_pal((v >> 8) & 15, v & 15);
        return 0;
    }
    if (request == GFXIOC_PIXEL)
    {
        /* The hot path.  The coordinates are packed into the data
         * argument ITSELF, so there is no uget and nothing to validate
         * - the whole call is a switch and a store.  MMBasic's PIXEL
         * statement costs 5us; this measured 1.30us. */
        uint32_t v = (uint32_t)data;
        return display_gfx_pixel(v & 0x3FF, (v >> 10) & 0x1FF,
                                 display_gfx_curcol());
    }
    if (request == GFXIOC_COLOUR)
    {
        /* data IS the RGB888 value - 24 bits fit in the argument. */
        display_gfx_colour((uint32_t)data);
        /* ...and RETURN the index it mapped to.  It used to return 0
         * and throw that away, and a caller reading the framebuffer
         * natively (GFXIOC_BLITRD) has no other way to learn which
         * index a colour became - the palette and the nearest-match
         * are the kernel's.  FILL needs exactly this to know what a
         * boundary colour looks like in the bytes it is scanning.
         *
         * Safe to change: success was 0 and is now a small positive
         * index, and every caller tests for failure with < 0. */
        return display_gfx_curcol();
    }
    if (request == GFXIOC_GETPIXEL)
    {
        uint32_t v = (uint32_t)data;
        /* GFX_GETPIXEL_FIXED: the colour MMBasic's PIXEL() reads, fixed
         * for each index whatever MAP has done; without it the screen's,
         * which SAVE IMAGE writes (pico_ioctl.h) */
        if (v & GFX_GETPIXEL_FIXED)
            return display_gfx_pixel_read(v & 0x3FF, (v >> 10) & 0x1FF);
        return display_gfx_getpixel(v & 0x3FF, (v >> 10) & 0x1FF);
    }
    if (request == GFXIOC_RECT)
    {
        struct gfx_rect gr;
        if (uget(data, &gr, sizeof(gr)))
            return -1;
        return display_gfx_rect(gr.x1, gr.y1, gr.x2, gr.y2,
                                display_gfx_curcol());
    }
    if (request == GFXIOC_PIXELS || request == GFXIOC_RECTS)
    {
        /* One shape, one crossing.  The arrays are read where they lie,
         * blessed once by valaddr_r - the same trick GFXIOC_BITMAP uses,
         * and the reason a 640 point line costs 2.5K of transfer rather
         * than a copy into a kernel buffer there is no room for. */
        struct gfx_batch gb;
        int isz, bytes;

        if (uget(data, &gb, sizeof(gb)))
            return -1;
        if (gb.count == 0)
            return 0;
        if (gb.count > GFX_BATCH_MAX || gb.flags) {
            udata.u_error = EINVAL;
            return -1;
        }
        isz = (request == GFXIOC_PIXELS) ? (int)sizeof(struct gfx_pt)
                                         : (int)sizeof(struct gfx_rc);
        bytes = (int)gb.count * isz;
        if (valaddr_r(gb.items, bytes) != (usize_t)bytes) {
            udata.u_error = EFAULT;
            return -1;
        }
        if (gb.colours) {
            int cb = (int)gb.count * 4;
            if (valaddr_r(gb.colours, cb) != (usize_t)cb) {
                udata.u_error = EFAULT;
                return -1;
            }
        }
        if (request == GFXIOC_PIXELS)
            return display_gfx_pixels(gb.items, gb.count, gb.colours);
        return display_gfx_rects(gb.items, gb.count, gb.colours);
    }
    if (request == GFXIOC_BITMAP)
    {
        /* The bits are read where they lie.  Copying them in would want
         * a buffer the kernel has no room for - RAM here is within a
         * few hundred bytes of full - and valaddr_r blesses the whole
         * span once, which is the same guarantee for a lot less. */
        struct gfx_bitmap gb;
        int nbytes;
        if (uget(data, &gb, sizeof(gb)))
            return -1;
        if (gb.width == 0 || gb.height == 0 || gb.scale == 0) {
            udata.u_error = EINVAL;
            return -1;
        }
        nbytes = ((int)gb.width * gb.height + 7) / 8;
        if (valaddr_r(gb.bits, nbytes) != (usize_t)nbytes) {
            udata.u_error = EFAULT;
            return -1;
        }
        return display_gfx_bitmap(gb.x, gb.y, gb.width, gb.height,
                                  gb.scale,
                                  display_gfx_map((uint32_t)gb.fg),
                                  gb.bg < 0 ? -1
                                            : display_gfx_map((uint32_t)gb.bg),
                                  gb.bits);
    }
    if (request == GFXIOC_WARP)
    {
        /* FRAMEBUFFER WARPH, WARPV, AFFINE and SPAN (display_warp.c).
         * The arrays are read where they lie, as GFXIOC_PIXELS's are:
         * each one the command uses blessed by valaddr_r for its n
         * elements, and word aligned, because the 64-bit ones are read
         * with LDRD, which faults on an unaligned address even on this
         * core.  The slots the command does not use are cleared, so
         * nothing else is read.  display_warp.c checks every value. */
        struct gfx_warp g;
        int used, i;
        usize_t bytes;

        if (uget(data, &g, sizeof(g)))
            return -1;
        used = g.op == GFX_WARPH ? 2 : g.op == GFX_WARPV ? 1 :
               g.op == GFX_AFFINE ? 4 : g.op == GFX_SPAN ? 2 : 0;
        bytes = (usize_t)g.n *
                ((g.op == GFX_AFFINE || g.op == GFX_SPAN) ? 8 : 4);
        for (i = 0; i < 4; i++) {
            if (i >= used)
                g.a[i] = NULL;
            else if (g.a[i] != NULL && bytes &&
                     (((uintptr_t)g.a[i] & 3) ||
                      valaddr_r(g.a[i], bytes) != bytes)) {
                udata.u_error = EFAULT;
                return -1;
            }
        }
        if (display_gfx_warp(udata.u_ptab, &g)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_RESIZE)
    {
        /* BLIT RESIZE (display_warp.c), which checks it all */
        struct gfx_resize gz;

        if (uget(data, &gz, sizeof(gz)))
            return -1;
        if (display_gfx_resize(udata.u_ptab, &gz)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_FBOPEN)
    {
        /* data is the value itself, not a pointer: one int in, like
           GFXIOC_MODE's neighbours. */
        int v = (int)(intptr_t)data;
        int r = display_fb_open(udata.u_ptab, v & 0xFF, (v >> 8) & 0xFF);
        if (r) {
            /* EBUSY and EINVAL say different things, and a program that
               cannot have the layer deserves to know which. */
            udata.u_error = (r == -2) ? EBUSY : EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_FBSEL)
    {
        if (display_fb_select(udata.u_ptab, (int)(intptr_t)data)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_FBCOPY2)
    {
        int v = (int)(intptr_t)data;

        if (display_fb_copy(udata.u_ptab, (v >> 4) & 0xF, v & 0xF)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_VSYNCTRY)
    {
        /* data is the microsecond budget, not a pointer.  See the
           header: the caller loops on this so that it is in user mode -
           where the tick can preempt it - between the slices. */
        return display_wait_vblank_try((unsigned int)(intptr_t)data);
    }
    if (request == GFXIOC_MERGE)
    {
        if (display_fb_merge(udata.u_ptab, (int)(intptr_t)data)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_VSYNC)
    {
        display_wait_vblank();
        return 0;
    }
    if (request == GFXIOC_SCROLL)
    {
        /* rows in the top byte, signed; the colour to fill with in the
         * low 24 as RGB888, like every other call here - the caller
         * should not have to know the mode's own colour numbers. */
        uint32_t v = (uint32_t)data;
        int rows = (int)(int8_t)(v >> 24);

        if (display_gfx_scroll(rows, display_gfx_map(v & 0xFFFFFF))) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_SCROLL2)
    {
        /* dx/dy in pixels with the reference's senses; fill is RGB888
         * reduced here (like every colour crossing), with -1 (leave)
         * and -2 (wrap) passed through as themselves. */
        struct gfx_scroll2 s2;
        int fillarg;

        if (uget(data, &s2, sizeof(s2)))
            return -1;
        fillarg = (s2.fill < 0) ? (int)s2.fill
                                : (int)display_gfx_map((uint32_t)s2.fill &
                                                       0xFFFFFF);
        if (s2.fill < -2 || display_gfx_scroll2(s2.dx, s2.dy, fillarg)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_TEXT)
    {
        /* The string is read where it lies, blessed once by valaddr_r -
         * the same trick GFXIOC_BITMAP and the batch calls use, and the
         * reason a line of text costs one crossing and no kernel
         * buffer. */
        struct gfx_text gt;

        if (uget(data, &gt, sizeof(gt)))
            return -1;
        if (gt.len == 0)
            return 0;
        if (gt.len > GFX_TEXT_MAX || GFX_TEXT_SCALE(gt.scale) == 0 ||
            GFX_TEXT_ORIENT(gt.scale) > GORIENT_D) {
            udata.u_error = EINVAL;
            return -1;
        }
        if (valaddr_r(gt.str, gt.len) != (usize_t)gt.len) {
            udata.u_error = EFAULT;
            return -1;
        }
        /* 0 means font 1, so a caller built before there were fonts to
         * choose from still gets the console's.  Still returns the x the
         * text ended at, which is what lets a caller lay a line out
         * piece by piece; a font that does not exist is the one error. */
        if (!display_font(gt.font ? gt.font : 1, 0, 0, 0, 0)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return display_gfx_text(gt.x, gt.y, gt.font ? gt.font : 1,
                                GFX_TEXT_SCALE(gt.scale),
                                display_gfx_map((uint32_t)gt.fg),
                                gt.bg < 0 ? -1
                                          : display_gfx_map((uint32_t)gt.bg),
                                gt.str, (int)gt.len,
                                GFX_TEXT_ORIENT(gt.scale));
    }
    if (request == PICOIOC_RANDOM)
    {
        /* 32 bits of hardware entropy.  Free-running, so no open, no
         * close, and no lock - see pico_ioctl.h. */
        uint32_t r = get_rand_32();

        if (uput(&r, data, sizeof(r)))
            return -1;
        return 0;
    }
    if (request == PICOIOC_BOARD)
    {
        /* 2 or 3, the number in the name the banner prints; 4 for the
           Olimex RP2350pc (board.h). */
        extern int board_kind(void);
        int n = board_kind();

        if (uput(&n, data, sizeof(n)))
            return -1;
        return 0;
    }
#ifdef CONFIG_DEV_I2C
    if (request == PICOIOC_I2COPEN)
    {
        extern int plt_i2c_open(uint8_t bus, uint8_t sda, uint8_t scl,
                                uint32_t khz, uint16_t timeout_ms);
        struct i2c_open rq;
        int r;

        if (uget(data, &rq, sizeof(rq)))
            return -1;
        r = plt_i2c_open(rq.bus, rq.sda, rq.scl, rq.khz, rq.timeout_ms);
        if (r) {
            udata.u_error = -r;
            return -1;
        }
        return 0;
    }
    if (request == PICOIOC_I2CCLOSE)
    {
        /* The RELEASING form.  plt_i2c_close only shuts the block; it is
           what the pin lock calls on the way out, and calling it from
           here would shut the controller while this process still owned
           it - so nothing else could open it and this one could not use
           it either. */
        extern void plt_i2c_release(uint8_t bus);

        plt_i2c_release((uint8_t)(intptr_t)data);
        return 0;
    }
    /*
     * One transfer WITH MMBasic's options - the PC3's own, beside
     * upstream's I2C_MSG rather than instead of it (pico_ioctl.h says
     * why).  The body is devi2c.c's, deliberately: same 64-byte bounce
     * buffer, same valaddr-returns-the-length test - which is the one
     * that had been written as "if (valaddr(...))" there and rejected
     * every transfer it should have passed.
     */
    if (request == PICOIOC_I2CXFER)
    {
        extern int plt_i2c_msg_flags(struct i2c_msg *msg, uint8_t *kbuf,
                                     uint8_t flags);
        struct i2c_xfer rq;
        struct i2c_msg msg;
        uint8_t buf[64];
        int r;

        if (uget(data, &rq, sizeof(rq)))
            return -1;
        if (rq.len > sizeof(buf)) {
            udata.u_error = EMSGSIZE;
            return -1;
        }
        msg.bus = rq.bus;
        msg.addr = rq.addr;
        msg.len = rq.len;
        msg.data = rq.data;
        if (valaddr((char *)rq.data, rq.len, (rq.addr & 1)) != rq.len)
            return -1;
        if ((rq.addr & 1) == 0 && rq.len)
            uget(rq.data, buf, rq.len);
        r = plt_i2c_msg_flags(&msg, buf, rq.flags);
        if (r == 0 && (rq.addr & 1) && rq.len)
            uput(buf, rq.data, rq.len);
        if (r) {
            udata.u_error = -r;
            return -1;
        }
        return 0;
    }
#endif
#ifdef CONFIG_PC3_SPI0
    if (request == PICOIOC_SPIOPEN)
    {
        extern int plt_spi_open(uint8_t bus, uint8_t sck, uint8_t tx,
                                uint8_t rx, uint32_t hz, uint8_t mode,
                                uint8_t bits);
        struct spi_open rq;
        int r;

        if (uget(data, &rq, sizeof(rq)))
            return -1;
        r = plt_spi_open(rq.bus, rq.sck, rq.tx, rq.rx, rq.hz, rq.mode,
                         rq.bits);
        if (r < 0) {
            udata.u_error = -r;
            return -1;
        }
        /* the rate actually achieved, not the one asked for */
        return r;
    }
    if (request == PICOIOC_SPICLOSE)
    {
        extern void plt_spi_release(uint8_t bus);

        plt_spi_release((uint8_t)(intptr_t)data);
        return 0;
    }
    /*
     * The transfer runs out of the CALLER's memory - no bounce buffer,
     * because one transfer here is a display frame and the kernel has
     * no room for a copy of it (pico_ioctl.h says why this is sound).
     * So valaddr is not a formality: it is the only thing standing
     * between a bad pointer and the DMA-less controller reading
     * whatever it is aimed at.  Both directions are checked, and the
     * write side is checked for READ too because the caller's rx
     * buffer is written into.
     */
    if (request == PICOIOC_SPIXFER)
    {
        extern int plt_spi_xfer(uint8_t bus, uint8_t *tx, uint8_t *rx,
                                uint32_t len);
        struct spi_xfer rq;
        uint32_t bytes;
        int r;

        if (uget(data, &rq, sizeof(rq)))
            return -1;
        /* units to bytes: a unit is 16 bits above 8 bits per word */
        bytes = rq.len;
        if (rq.len && (rq.tx || rq.rx)) {
            extern uint8_t plt_spi_unit_bytes(void);
            bytes = rq.len * plt_spi_unit_bytes();
        }
        if (rq.tx && valaddr((char *)rq.tx, bytes, 0) != bytes)
            return -1;
        if (rq.rx && valaddr((char *)rq.rx, bytes, 1) != bytes)
            return -1;
        r = plt_spi_xfer(rq.bus, rq.tx, rq.rx, rq.len);
        if (r < 0) {
            udata.u_error = -r;
            return -1;
        }
        return r;
    }
#endif
    if (request == PICOIOC_RTCREG)
    {
        extern int ds3231_user_reg(uint8_t reg, uint8_t *val, int write);
        struct rtc_reg rq;

        if (uget(data, &rq, sizeof(rq)))
            return -1;
        if (ds3231_user_reg(rq.reg, &rq.val, rq.write != 0)) {
            udata.u_error = EIO;
            return -1;
        }
        /* The value is copied back either way: a read wants it, and a
           write that was masked (EOSC) tells the caller what landed. */
        if (uput(&rq, data, sizeof(rq)))
            return -1;
        return 0;
    }
#ifdef CONFIG_PC3_PINLOCK
    if (request == PLKIOC_CLAIM || request == PLKIOC_RELEASE ||
        request == PLKIOC_OWNER)
    {
        struct pinlock_req rq;
        int r;

        if (uget(data, &rq, sizeof(rq)))
            return -1;
        /* flags is reserved: refuse a non-zero one now so it can mean
           something later without an old binary silently getting it. */
        if (rq.flags) {
            udata.u_error = EINVAL;
            return -1;
        }
        if (request == PLKIOC_OWNER)
            return pinlock_owner(rq.cls, rq.idx);
        r = (request == PLKIOC_CLAIM)
                ? pinlock_claim(udata.u_ptab, rq.cls, rq.idx)
                : pinlock_free(udata.u_ptab, rq.cls, rq.idx);
        if (r) {
            udata.u_error = -r;
            return -1;
        }
        return 0;
    }
#endif
    if (request == PICOIOC_LIBM)
    {
        /* The address of the table, for a program to call through.
         * Nothing is copied and nothing is validated beyond the write:
         * what comes back is a kernel flash address, and the caller
         * checks the magic and version before trusting it. */
        extern const struct pc3_libm *plt_libm(void);
        const void *p = (const void *)plt_libm();

        if (uput(&p, data, sizeof(p)))
            return -1;
        return 0;
    }
    if (request == GFXIOC_MAP)
    {
        /* index and colour both fit the argument: 24 bits of RGB888 and
         * the entry number in the top byte, so no uget. */
        uint32_t v = (uint32_t)data;

        if (display_gfx_remap((int)(v >> 24) & 0xFF, v & 0xFFFFFF)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_MAPCTL)
    {
        int r = ((int)(intptr_t)data == GFX_MAP_RESET)
                ? display_gfx_remap_reset()
                : display_gfx_remap_apply();
        if (r) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_FONTINFO)
    {
        struct gfx_fontinfo gf;
        int w = 0, h = 0, first = 0, count = 0;

        if (uget(data, &gf, sizeof(gf)))
            return -1;
        display_font(gf.font, &w, &h, &first, &count);
        gf.width = (uint8_t)w;
        gf.height = (uint8_t)h;
        gf.first = (uint8_t)first;
        gf.count = (uint16_t)count;
        gf.nfonts = (uint16_t)display_font_count();
        if (uput(&gf, data, sizeof(gf)))
            return -1;
        return 0;
    }
    if (request == GFXIOC_FONTADDR)
    {
        struct gfx_fontaddr ga;
        const unsigned char *fp;
        int w = 0, h = 0, first = 0, count = 0;

        if (uget(data, &ga, sizeof(ga)))
            return -1;
        /* No MMU, and the fonts are const so they are in XIP flash: the
         * address handed out here is one the caller can simply read.
         * Nothing is pinned or refcounted because nothing can move. */
        fp = display_font(ga.font, &w, &h, &first, &count);
        ga.pad[0] = ga.pad[1] = ga.pad[2] = 0;
        ga.addr = (uint32_t)(uintptr_t)fp;
        /* Header plus glyphs.  w*h is a multiple of 8 for all nine, so
         * this is exact rather than rounded - see fonts.c. */
        ga.bytes = fp ? (uint32_t)(4 + count * ((w * h) / 8)) : 0;
        if (uput(&ga, data, sizeof(ga)))
            return -1;
        return 0;
    }
    if (request == GFXIOC_FONTDEF)
    {
        struct gfx_fontdef fd;
        unsigned char hdr[4];
        uint32_t need;

        if (uget(data, &fd, sizeof(fd)))
            return -1;
        /* The WHOLE extent must be this process's, checked once here:
         * the renderer reads it later without asking again, which is
         * safe only because the slot is invisible to anyone else and
         * is dropped when this process goes. */
        if (fd.bytes < 4 ||
            valaddr((const uint8_t *)(uintptr_t)fd.addr, fd.bytes, 0)
                != fd.bytes)
            return -1;              /* valaddr sets EFAULT */
        if (uget((const void *)(uintptr_t)fd.addr, hdr, sizeof(hdr)))
            return -1;
        /* width*height a multiple of 8 is what makes the glyphs plain
         * MSB-first bytes rather than a bit stream (fonts.c), and the
         * renderer assumes it.  A font with no characters would index
         * off the front of its own data. */
        if (!hdr[0] || !hdr[1] || !hdr[3] || ((hdr[0] * hdr[1]) & 7)) {
            udata.u_error = EINVAL;
            return -1;
        }
        need = 4u + (uint32_t)hdr[3] *
                    ((uint32_t)hdr[0] * (uint32_t)hdr[1] / 8u);
        if (fd.bytes < need) {
            udata.u_error = EINVAL;
            return -1;
        }
        if (display_font_set(fd.font,
                             (const unsigned char *)(uintptr_t)fd.addr,
                             udata.u_ptab)) {
            udata.u_error = EINVAL;     /* not 1-16 */
            return -1;
        }
        return 0;
    }
    if (request == GFXIOC_INFO)
    {
        struct gfx_info gi;
        display_gfx_geom(&gi.width, &gi.height, &gi.stride, &gi.bpp,
                         &gi.mode);
        if (uput(&gi, data, sizeof(gi)))
            return -1;
        return 0;
    }
    if (request == GFXIOC_BLIT)
    {
        struct gfx_blit gb;
        int size = display_gfx_fbsize();
        if (uget(data, &gb, sizeof(gb)))
            return -1;
        if (size == 0 || gb.offset >= size || gb.len > size - gb.offset) {
            udata.u_error = EINVAL;
            return -1;
        }
        /* Into the caller's write target, not disp_fb: BLIT is a drawing
         * operation like the rest, so a shadow-buffer program keeps
         * working when it is pointed at the layer. */
        if (uget(gb.buf, display_fb_target() + gb.offset, gb.len))
            return -1;
        return 0;
    }
    if (request == GFXIOC_BLITR || request == GFXIOC_BLITRDR)
    {
        /* A rectangle as `rows` spans: one crossing, the row loop this
         * side.  Bounds are the single-row rule applied to the LAST
         * row, which covers every row before it because they are
         * ascending and evenly spaced. */
        struct gfx_blitr gr;
        int size = display_gfx_fbsize();
        uint32_t last;
        uint8_t *t;
        unsigned r;

        if (uget(data, &gr, sizeof(gr)))
            return -1;
        if (size == 0 || gr.rows == 0 || gr.len == 0
            || gr.stride == 0 || gr.len > gr.stride) {
            udata.u_error = EINVAL;
            return -1;
        }
        /* In 32 bits throughout: rows * stride on a big mode overflows
         * a uint16_t long before it reaches the framebuffer's end. */
        last = gr.offset + (uint32_t)(gr.rows - 1) * gr.stride + gr.len;
        if (gr.offset >= (uint32_t)size || last > (uint32_t)size) {
            udata.u_error = EINVAL;
            return -1;
        }
        t = display_fb_target() + gr.offset;
        for (r = 0; r < gr.rows; r++) {
            uint8_t *u = (uint8_t *)gr.buf + (unsigned)r * gr.len;

            if (request == GFXIOC_BLITR) {
                if (uget(u, t, gr.len))
                    return -1;
            } else {
                if (uput(t, u, gr.len))
                    return -1;
            }
            t += gr.stride;
        }
        return 0;
    }
    if (request == GFXIOC_BLITRD)
    {
        struct gfx_blit gb;
        int size = display_gfx_fbsize();
        if (uget(data, &gb, sizeof(gb)))
            return -1;
        if (size == 0 || gb.offset >= size || gb.len > size - gb.offset) {
            udata.u_error = EINVAL;
            return -1;
        }
        /* Out of the caller's own target, matching GFXIOC_BLIT and
         * display_gfx_getpixel - all three read and write gfx_draw, so
         * a program working in the layer sees the layer whichever it
         * uses.  Native bytes, not RGB888: this is ReadBufferFast. */
        if (uput(display_fb_target() + gb.offset, gb.buf, gb.len))
            return -1;
        return 0;
    }
#endif
    if (request == PSRAMIOC_REALLOC)
    {
        /* Grow or shrink an allocation. rq.base in, the NEW base out -
         * which may differ, because newlib moves the block when it
         * cannot extend in place. A caller holding interior pointers
         * into the old block has to rebuild them; that is why this is
         * a separate call and not something alloc does quietly. */
        struct psram_req rq;
        uint32_t b;
        if (uget(data, &rq, sizeof(rq)))
            return -1;
        b = arena_realloc(udata.u_ptab, rq.base, rq.len);
        if (!b) {
            udata.u_error = ENOMEM;
            return -1;
        }
        rq.base = b;
        if (uput(&rq, data, sizeof(rq)))
            return -1;
        return 0;
    }
    if (request == PSRAMIOC_ALLOC)
    {
        struct psram_req rq;
        uint32_t b;
        if (uget(data, &rq, sizeof(rq)))
            return -1;
        b = arena_alloc(udata.u_ptab, rq.len);
        if (!b) {
            udata.u_error = ENOMEM;
            return -1;
        }
        rq.base = b;
        if (uput(&rq, data, sizeof(rq)))
            return -1;
        return 0;
    }
    if (request == PSRAMIOC_FREE)
    {
        uint32_t b;
        if (uget(data, &b, sizeof(b)))
            return -1;
        if (arena_free(udata.u_ptab, b)) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == PSRAMIOC_STAT)
    {
        struct psram_stat st;
        arena_stat(&st.total, &st.free, &st.largest);
        if (uput(&st, data, sizeof(st)))
            return -1;
        return 0;
    }
    if (request == PICOIOC_ADVAL)
    {
        int n;

        if (uget(data, &n, sizeof(n)))
            return -1;

        /*
         * Selectors 0 (joystick, GP34-GP37) and 1-4 (ADC, GP41-GP44)
         * USED TO BE HERE and are gone.  They were pin work, and all
         * eight pins are on the I/O header, so they now belong to
         * whoever claims them: userland configures the pads and reads
         * the registers itself through <sys/pc3io.h>, and the kernel
         * keeps only the ownership (pinlock.c).
         *
         * There was no way to keep both.  ADVAL's setup was a one-shot,
         * and releasing a claimed pin RESETS it - so once any program
         * had borrowed GP34, this code went on reading a pin it
         * believed it had configured and the joystick returned 15,
         * every switch pressed at once, until reboot.  Measured on the
         * board, which is how it was found.
         *
         * Verified equivalent before removal: identical joystick
         * readings, and a potentiometer on GP41 agreeing to one and a
         * half counts of the twelve-bit converter (utils/adval.c, which
         * read both paths side by side while both existed).
         *
         * What is left here is not pin work: the sound queue depths
         * belong to the I2S engine, and the microsecond counter is a
         * timer every benchmark on the machine reads.
         */
#ifdef CONFIG_PC3_SOUND
        if (n <= -5 && n >= -8) {
            extern int sound_qfree(int);
            return sound_qfree(-5 - n);
        }
#endif
        if (n == -9) {
            /* microsecond counter, 31 bits in the return value: the
             * safe contract for callers that passed a 4-byte buffer */
            return (int)(time_us_64() & 0x7FFFFFFF);
        }
        if (n == -10) {
            /* microsecond counter, full 64 bits written back through
             * the caller's 8-byte buffer (low word held the selector).
             * A separate selector from -9: never write 8 bytes into a
             * caller that only promised 4. */
            uint64_t us = time_us_64();
            if (uput(&us, data, sizeof(us)))
                return -1;
            return 0;
        }
        return 0;
    }
#ifdef CONFIG_PC3_SOUND
    if (request == SNDIOC_SOUND)
    {
        extern int sound_cmd(uint16_t, int16_t, uint16_t, uint16_t);
        struct snd_cmd sc;
        if (uget(data, &sc, sizeof(sc)))
            return -1;
        if (sound_cmd(sc.chan, sc.amp, sc.pitch, sc.dur)) {
            udata.u_error = EAGAIN;
            return -1;
        }
        return 0;
    }
    if (request == SNDIOC_ENV)
    {
        extern void sound_envelope(const uint8_t *);
        uint8_t e[14];
        if (uget(data, e, sizeof(e)))
            return -1;
        sound_envelope(e);
        return 0;
    }
    if (request == SNDIOC_QUIET)
    {
        extern void sound_quiet(void);
        sound_quiet();
        return 0;
    }
    if (request == SNDIOC_PCMOPEN)
    {
        extern int sound_pcm_open(uint32_t, int, uint16_t);
        struct snd_pcm p;
        int r;
        if (uget(data, &p, sizeof(p)))
            return -1;
        if (p.bits != 16) {
            udata.u_error = EINVAL;
            return -1;
        }
        /* The stream belongs to a PROCESS, not to a file handle: the
         * pid is what a dead owner can be detected by, and what BASIC's
         * PLAY STOP has to signal. */
        r = sound_pcm_open(p.rate, p.channels, udata.u_ptab->p_pid);
        if (r) {
            udata.u_error = (r == -2) ? EBUSY : EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == SNDIOC_PCMWRITE)
    {
        extern int sound_pcm_write(const uint8_t *, uint32_t, uint16_t);
        struct snd_buf b;
        int n;
        if (uget(data, &b, sizeof(b)))
            return -1;
        /* sound_pcm_write ugets from b.base itself, so the caller's
         * buffer is validated there and not copied twice. */
        n = sound_pcm_write((const uint8_t *)b.base, b.len,
                            udata.u_ptab->p_pid);
        if (n < 0) {
            udata.u_error = EINVAL;
            return -1;
        }
        return n;
    }
    if (request == SNDIOC_PCMSTAT)
    {
        extern void sound_pcm_stat(uint32_t *, uint32_t *, uint32_t *);
        struct snd_stat st;
        sound_pcm_stat(&st.space, &st.queued, &st.underruns);
        if (uput(&st, data, sizeof(st)))
            return -1;
        return 0;
    }
    if (request == SNDIOC_PCMWAIT)
    {
        /* data is the low-water mark in bytes, not a pointer: sleep
           until the ring has drained to it.  See the header - this is
           what lets a player keep a SHORT queue, because it no longer
           has to cover usleep's 100ms floor with audio. */
        extern int sound_pcm_wait(uint32_t, uint16_t);
        if (sound_pcm_wait((uint32_t)(intptr_t)data,
                           udata.u_ptab->p_pid) < 0) {
            udata.u_error = EINVAL;
            return -1;
        }
        return 0;
    }
    if (request == SNDIOC_PCMCLOSE)
    {
        extern void sound_pcm_close(uint16_t);
        sound_pcm_close(udata.u_ptab->p_pid);
        return 0;
    }
    if (request == SNDIOC_PCMOWNER)
    {
        extern uint16_t sound_pcm_owner(void);
        return (int)sound_pcm_owner();
    }
    if (request == SNDIOC_MMCMD)
    {
        extern int sound_mm_cmd(uint8_t, uint8_t, uint8_t,
                                int32_t, int32_t, int32_t, uint16_t);
        struct snd_mmcmd m;
        int r;
        if (uget(data, &m, sizeof(m)))
            return -1;
        r = sound_mm_cmd(m.op, m.a, m.b, m.p1, m.p2, m.p3,
                         udata.u_ptab->p_pid);
        if (r) {
            udata.u_error = EBUSY;      /* an MP3/MOD player holds it */
            return -1;
        }
        return 0;
    }
    if (request == SNDIOC_MMSTOP)
    {
        extern void sound_mm_stop(void);
        sound_mm_stop();
        return 0;
    }
#endif
#ifdef CONFIG_PC3_NET
    if (request == NETIOC_UP)
    {
        extern int pc3_net_up(const char *, const char *, unsigned);
        struct net_join j;
        int r;

        if (esuper())
            return -1;
        if (uget(data, &j, sizeof(j)))
            return -1;
        /* A short SSID or key is fine; a run-on one is not - uget
           copied whatever the caller had. */
        j.ssid[sizeof(j.ssid) - 1] = 0;
        j.key[sizeof(j.key) - 1] = 0;
        r = pc3_net_up(j.ssid, j.key[0] ? j.key : NULL, j.auth);
        if (r == 0)
            return 0;
        udata.u_error = (r == PC3_NET_ENODEV) ? ENODEV :
                        (r == PC3_NET_EINVAL) ? EINVAL : EIO;
        return -1;
    }
    if (request == NETIOC_STATUS)
    {
        extern int pc3_net_status(struct net_status *);
        struct net_status st;

        if (pc3_net_status(&st))
            return -1;
        return uput(&st, data, sizeof(st));
    }
    if (request == NETIOC_DOWN)
    {
        extern void pc3_net_down(void);

        if (esuper())
            return -1;
        pc3_net_down();
        return 0;
    }
    if (request == NETIOC_TLSCA)
    {
        extern int netlw_tls_ca(const void *, unsigned);
        extern int netlw_tls_verifying(void);
        struct net_ca ca;

        if (esuper())
            return -1;
        if (uget(data, &ca, sizeof(ca)))
            return -1;
        /* A CA bundle is kilobytes, so it is not copied into the
           kernel: mbedtls parses it where it lies.  valaddr is what
           makes that safe, and it is not optional.

           len 0 is not an error, it is the way back: drop the bundle
           and return to encrypted-but-unauthenticated. */
        if (ca.len && valaddr_r(ca.buf, ca.len) != ca.len) {
            udata.u_error = EFAULT;
            return -1;
        }
        if (netlw_tls_ca(ca.len ? ca.buf : NULL, ca.len)) {
            udata.u_error = EINVAL;
            return -1;
        }
        /* 1 when certificates are checked from now on, 0 when they
           are not, so the caller can say which without guessing. */
        return netlw_tls_verifying();
    }
    if (request == NETIOC_SCAN)
    {
        /* root, as NETIOC_UP: the first scan brings the radio up */
        extern int pc3_net_scan(void);
        int r;

        if (esuper())
            return -1;
        r = pc3_net_scan();
        if (r == 0)
            return 0;
        udata.u_error = (r == PC3_NET_ENODEV) ? ENODEV : EIO;
        return -1;
    }
    if (request == NETIOC_SCANRD)
    {
        /* One result at a time through the stack and uput: 44 bytes
           here rather than a buffer, and the last call made says
           whether the scan is still running. */
        extern int pc3_net_scan_read(struct net_scan_ent *, unsigned,
                                     unsigned, int *);
        struct net_scanrd rq;
        struct net_scan_ent e;
        int active;

        if (uget(data, &rq, sizeof(rq)))
            return -1;
        for (rq.got = 0; ; rq.got++) {
            if (pc3_net_scan_read(&e, (unsigned)rq.from + rq.got,
                                  rq.got < rq.max, &active) != 1)
                break;
            if (uput(&e, rq.ent + rq.got, sizeof(e)))
                return -1;
        }
        rq.active = (uint8_t)active;
        return uput(&rq, data, sizeof(rq));
    }
#endif
    return -1;
}

uaddr_t pagemap_base(void)
{
    return PROGBASE;
}

/* The one interpreter "#!" execs (CONFIG_SCRIPT_INTERP): cc's output
 * starts with this line so compiled programs run as ./prog. */
const uint8_t script_interp_path[] = "/usr/bin/bcrun";

const uint8_t *plt_script_interp(void)
{
    return script_interp_path;
}

/* exec is committed to the new image: nothing out-of-process from the
 * old one survives (CONFIG_PLT_EXEC_CLEANUP) */
void plt_exec_cleanup(void)
{
    arena_release(udata.u_ptab);
#ifdef CONFIG_PC3_DISPLAY
    /* The new image did not create it and has no idea it is selected;
     * leaving the claim would have it drawing into a layer it cannot
     * show. */
    display_fb_release(udata.u_ptab);
    /* and its fonts, which point into the image being replaced */
    display_font_release(udata.u_ptab);
    /* and the console back onto the display: a program that turned the
       screen half off (OPTION CONSOLE SERIAL) must not leave the next
       one - or the shell - typing into a display that shows nothing.
       Only if THIS process turned it off: a child exec'ing a decoder
       would otherwise switch the mirror back on underneath the graphics
       program that forked it. */
    console_mirror_release(udata.u_ptab);
#endif
#ifdef CONFIG_PC3_PINLOCK
    /* The new image did not claim these pins and does not know what they
     * are wired to, so it must not inherit them driving. */
    pinlock_release(udata.u_ptab);
#endif
}

usize_t valaddr(const uint8_t *base, usize_t size, uint_fast8_t is_write)
{
        if (base + size < base)
                size = MAXUSIZE - (usize_t)base + 1;
        if (!base || base < (const uint8_t *)PROGBASE) {
                /* Not the image - but a buffer inside a PSRAM arena
                 * this process owns is equally legitimate (arena.c) */
                uint32_t n = arena_valaddr((uint32_t)(size_t)base, size);
                if (n)
                        return n;
                /* Exec's "#!" support hands n_open the interpreter's
                 * path, a kernel string: accept reads of exactly that
                 * one object and nothing else. */
                if (!is_write &&
                    base >= script_interp_path &&
                    base < script_interp_path + sizeof("/usr/bin/bcrun"))
                        return size;
                size = 0;
        }
        else if (base + size > (const uint8_t *)(size_t)udata.u_ptab->p_top)
                size = (uint8_t *)(size_t)udata.u_ptab->p_top - base;
        if (size == 0)
                udata.u_error = EFAULT;
        return size;
}

usize_t valaddr_r(const uint8_t *pp, usize_t l)
{
	return valaddr(pp, l, 0);
}

usize_t valaddr_w(const uint8_t *pp, usize_t l)
{
	return valaddr(pp, l, 1);
}

/* vim: sw=4 ts=4 et: */


