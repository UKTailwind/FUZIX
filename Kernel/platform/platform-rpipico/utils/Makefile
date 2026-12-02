ROOT=../../../..
FUZIX_ROOT=$(ROOT)
USERCPU=armm0
VERBOSE=1
include $(FUZIX_ROOT)/Target/rules.$(USERCPU)

UTILS = libmbench.c gpioin.c allocbench.c forkroom.c picoctl.c picogpio.c gpiotog.c gfxtest.c bufs.c arenatest.c exectest.c wraptest.c keydump.c psbench.c memprobe.c syscallbench.c ripple.c bmtest.c linebench.c saveimage.c loadimage.c mp3bench.c pcmtest.c playmp3.c playwav.c playflac.c i2ctest.c locktest.c adval.c keyprobe.c i2c2probe.c lltest.c blitbench.c fifotest.c sc2test.c playsnd.c snd.c pcmpace.c sndclient.c fontdef.c wifi.c sockwait.c tlsget.c tlsca.c cnttest.c spingap.c captest.c hcprobe.c pioouttest.c pioprobe.c pioprobe2.c striptest.c stripscope.c inoscan.c twosock.c
UTILSBIN = $(UTILS:.c=)

# mp3bench is the ONE program here allowed near the hardware FPU, and
# only when asked - see PC3-MP3-PLAN.md.  The whole no-FP-context-save
# argument rests on exactly one process at a time having live FP state,
# and that is BUILD discipline, not something the code can enforce: a
# second program compiled with -mfpu would corrupt this one's decoder
# state and produce garbage audio rather than a crash.  So if a rule
# like this is ever added for anything else, the plan has to be re-read
# first.
#
#	make mp3bench			soft float, exactly as shipped
#	make mp3bench FPU=1		hardware single precision
#	make mp3bench OPT=-O2		-Os is a handicap on a DSP inner loop
#
# FPU=1 needs a kernel granting CP10/CP11; without one the first float
# instruction takes a UsageFault, which is a clear enough answer.
FPFLAGS = -mfloat-abi=softfp -mfpu=fpv5-sp-d16

ifdef FPU
mp3bench.o: CCOPTS += $(FPFLAGS)
endif
mp3bench.o: CCOPTS += $(OPT)

# playmp3 is NOT optional about it: measured, soft float decodes at
# 0.59x real time and the FPU at 3.00x, so a soft-float build of this
# would simply stutter.  It is the second and last program permitted
# the flags - and it holds the PCM stream open while it runs, which is
# what keeps "exactly one FP process" true, since the kernel saves no
# FP context across a context switch (see main.c).
#
# playwav and playflac deliberately DO NOT get these flags.  Both are
# integer codecs - WAV is a format conversion and FLAC's predictor and
# residuals are fixed point - so neither has a float inner loop to lose,
# and staying soft-float keeps the count of programs in that argument at
# two.  They hold the same exclusive PCM stream, so adding the flags
# later would not break the invariant, but it is not free to reason
# about and there is nothing to gain: measure first.
playmp3.o: CCOPTS += $(FPFLAGS)

# THE STRIPPED NETWORK PROGRAMS ARE PART OF `all'.
#
# update-flash.sh installs wifi, tlsget and tlsca onto the card from
# `.stripped' names - the card has no room for the debug information and
# these three carry a lot of it (wifi 105K unstripped, 15K stripped).
# Nothing built them.  relink-userland.sh rebuilds wifi/tlsget/tlsca
# here, this Makefile had no .stripped rule, and update-flash.sh only
# checks that the file EXISTS - so at v0.21 the card was two days from
# shipping three binaries linked against the previous C library while
# every other program on it was fresh, and every gate would have stayed
# green.  That is the same class as the hand-written staged lists in
# Applications/CC/hwtest, and the same answer: the thing that builds
# the binary writes the artefact the installer takes.
#
# They rebuild whenever the unstripped binary does, so a libc change
# reaches the card by itself.
STRIPPED = wifi.stripped tlsget.stripped tlsca.stripped

.PHONY: all clean

all: $(UTILSBIN) playmod loadjpg loadpng $(STRIPPED)

%.stripped: %
	$(STRIP) $(STRIP_OPT) -o $@ $<

clean:
	rm -f *.o
	rm -f $(UTILSBIN) playmod loadjpg loadpng $(STRIPPED)

# playmod links the vendored hxcmod tracker alongside its own object
playmod: playmod.o hxcmod.o
	$(LINKER) $(CRT0) $^ -o $@ $(LINKER_OPT) $(LINKER_TAIL)

# loadjpg links MMBasic's own picojpeg, unmodified, the same way.
# It is NOT in UTILS because that list drives the one-object pattern
# rule below.  loadpng links MMBasic's upng on the same terms.
loadpng: loadpng.o upng.o upng_pc3.o
	$(LINKER) $(CRT0) $^ -o $@ $(LINKER_OPT) $(LINKER_TAIL)

# upng reads its own file through MMBasic file numbers; loadpng reads
# the file itself and calls upng_new_from_bytes, so that entry point is
# compiled out.
upng.o: CCOPTS += -DUPNG_NO_FILE

loadjpg: loadjpg.o picojpeg.o
	$(LINKER) $(CRT0) $^ -o $@ $(LINKER_OPT) $(LINKER_TAIL)

# Progressive JPEGs: picojpeg has them under rp2350, as the RP2350
# firmware builds it, and pjpeg_image_info_t gains a field there, so
# both halves must see it.
loadjpg.o picojpeg.o: CCOPTS += -Drp2350

$(UTILSBIN): %: %.o
	$(LINKER) $(CRT0) $^ -o $@ $(LINKER_OPT) $(LINKER_TAIL)

%.o: %.c
	$(CC) $(CFLAGS) $(CCOPTS) -c $<
