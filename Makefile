# llvm-icon: a stackless Icon compiler using LLVM.
#
#   make            build the runtime and bin/icnc (self-hosted)
#   make check      run the focused tests and the Arizona Icon suite
#   make verify     compare icnc with the configured Icon and Unicon (all tests)
#   make install    install icnc (PREFIX=/usr/local, DESTDIR, BINDIR, LIBDIR)
#
# Bootstrap: icnc.icn is first translated by icont (running under iconx)
# to bin/icnc-boot; icnc-boot compiles icnc.icn to native code (bin/icnc1);
# icnc1 compiles icnc.icn again (bin/icnc) and the two generated .ll files
# must be identical.

# Configuration: which Icon and Unicon to use.  Set these in config.mk (not
# part of the distribution; see config.mk.example) or on the command line:
#   ICON_HOME     Arizona Icon 9.5: a built source tree or an installation
#                 prefix (bin/icont, bin/iconx; tests/general and ipl/ when
#                 it is a source tree)
#   UNICON_HOME   Unicon: likewise (bin/unicon, bin/icont, bin/iconx)
#   ICON_TESTS, UNICON_TESTS, ICON_IPL: the test suites and the IPL, if they
#                 are not under ICON_HOME and UNICON_HOME
# Unset, the tools on PATH are used.  The bootstrap runs on ICON_HOME's icont
# and iconx if it is set, otherwise on UNICON_HOME's.
-include config.mk
export ICON_HOME UNICON_HOME ICON_TESTS UNICON_TESTS ICON_IPL
BOOT_HOME = $(or $(ICON_HOME),$(UNICON_HOME))
ICONT = $(if $(BOOT_HOME),$(BOOT_HOME)/bin/icont,icont)
export ICNC_ICONT := $(ICONT)
export PATH := $(if $(BOOT_HOME),$(BOOT_HOME)/bin:,)$(PATH)

# runtime modules written in typed Icon (rt_types.ticn holds shared declarations)
TYPED = $(filter-out runtime/rt_types.ticn,$(wildcard runtime/*.ticn))

all: bin/icnc runtime/icnc.conf

# the translators icnc uses by default: those the build is configured with
# (icnc reads icnc.conf beside its runtime; make install copies it)
runtime/icnc.conf: FORCE
	@t=$@.tmp$$$$; : > $$t; \
	$(if $(or $(ICON_HOME),$(UNICON_HOME)),echo "icont=$(or $(ICON_HOME),$(UNICON_HOME))/bin/icont" >> $$t;) \
	$(if $(UNICON_HOME),echo "unicon=$(UNICON_HOME)/bin/unicon" >> $$t;) \
	cmp -s $$t $@ 2>/dev/null && rm -f $$t || mv $$t $@

runtime/librt.bc: FORCE bin/icnc-boot
	$(MAKE) -s -C runtime librt.bc

# icnc's version (version.sh), for icnc -version
runtime/version: FORCE
	$(MAKE) -s -C runtime version

# how &error's conversions jump (runtime/Makefile, ERRJUMP)
runtime/errjump: FORCE
	$(MAKE) -s -C runtime errjump

# helper threads (runtime/Makefile, THREADS)
runtime/threads: FORCE
	$(MAKE) -s -C runtime threads

compiler/version.icn: runtime/version runtime/errjump runtime/threads
	{ echo "\$$define ICNC_VERSION \"$$(cat runtime/version)\""; \
	  echo "\$$define ICNC_ERRJUMP \"$$(cat runtime/errjump)\""; \
	  echo "\$$define ICNC_THREADS \"$$(cat runtime/threads)\""; } > $@

bin/icnc-boot: compiler/icnc.icn compiler/sysgen.icn compiler/ids.icn compiler/version.icn
	mkdir -p bin
	cd bin && LPATH=../compiler $(ICONT) -s -o icnc-boot ../compiler/icnc.icn

bin/icnc1: bin/icnc-boot runtime/librt.bc
	ICNC_HOME=$(CURDIR) bin/icnc-boot -k -o bin/icnc1 compiler/icnc.icn

bin/icnc: bin/icnc1
	ICNC_HOME=$(CURDIR) bin/icnc1 -k -o bin/icnc compiler/icnc.icn
	cmp bin/icnc1.ll bin/icnc.ll && echo "bootstrap: stage 1 and stage 2 output identical"
	for m in $(TYPED); do ICNC_HOME=$(CURDIR) bin/icnc -sys -o bin/sys.ll $$m && \
	   cmp bin/sys.ll $${m%.ticn}.ll || exit 1; done && echo "typed runtime modules: native compiler output identical"

check: bin/icnc
	cd tests && ICNC=$(CURDIR)/bin/icnc ./run.sh
	cd tests && ICNC=$(CURDIR)/bin/icnc ./arizona.sh

# compare icnc with the configured Icon and Unicon everywhere it can: the
# focused tests, both suites, and (when their tools are present) graphics,
# load/monitoring, messaging and SQL; each runner reports which tools it used
verify: bin/icnc
	@cd tests && for t in run.sh arizona.sh suite.sh load.sh graphics.sh messaging.sh odbc.sh; do \
	   echo "== $$t"; ICNC=$(CURDIR)/bin/icnc ./$$t 2>&1 | grep -v '^    ' | tail -4; done

# installation: icnc in BINDIR, its support files (the runtime bitcode and
# the list of built-in functions) in LIBDIR, where icnc looks for them
# (<prefix>/bin/icnc uses <prefix>/lib/icnc), and the documentation; the
# configured translators are recorded in LIBDIR/icnc.conf
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
LIBDIR ?= $(PREFIX)/lib/icnc
DOCDIR ?= $(PREFIX)/share/doc/icnc

install: bin/icnc runtime/icnc.conf
	install -d "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(LIBDIR)" "$(DESTDIR)$(DOCDIR)"
	install -m 755 bin/icnc "$(DESTDIR)$(BINDIR)/icnc"
	install -m 644 runtime/librt.bc runtime/builtins.def runtime/version runtime/errjump runtime/threads runtime/icon-builtins "$(DESTDIR)$(LIBDIR)/"
	install -m 644 runtime/icnc.conf "$(DESTDIR)$(LIBDIR)/"
	install -m 644 README.md LICENSE HISTORY.md MAINTAINING.md "$(DESTDIR)$(DOCDIR)/"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/icnc"
	rm -rf "$(DESTDIR)$(LIBDIR)" "$(DESTDIR)$(DOCDIR)"

clean:
	rm -rf bin
	$(MAKE) -s -C runtime clean

FORCE:
.PHONY: install uninstall all check clean FORCE
