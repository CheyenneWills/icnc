# Runtime for the stackless Icon compiler, built as LLVM bitcode so it can
# be link-time optimized together with the generated code.
# the configuration (../config.mk), also when icnc runs this Makefile; a
# Unicon given only on make's command line is remembered (dialect.home)
-include ../config.mk
UNICON_HOME ?= $(shell cat dialect.home 2>/dev/null)
ICON_HOME ?= $(shell cat icon.home 2>/dev/null)

ifeq ($(origin CC),default)
CC      = clang
endif
CFLAGS  = -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O2 -flto -Wall -Wextra -Wno-unused-parameter
SRCS    = rt_func.c rt_func2.c rt_posix.c rt_special.c rt_dbm.c rt_msg.c rt_odbc.c rt_window.c rt_helper.c
BCS     = $(SRCS:.c=.bc)
# modules written in typed Icon (.ticn files, compiled by icnc -sys; see compiler/sysgen.icn)
ISRCS   = rt_table.ticn rt_list.ticn rt_gc.ticn rt_arith.ticn rt_struct.ticn rt_value.ticn rt_proc.ticn rt_fn.ticn rt_image.ticn rt_fn2.ticn rt_pattern.ticn rt_reflect.ticn rt_big.ticn rt_extern.ticn rt_main.ticn rt_io.ticn rt_keyword.ticn rt_builtin.ticn rt_color.ticn rt_thread.ticn rt_load.ticn rt_str.ticn
.PRECIOUS: %.ll
IBCS    = $(ISRCS:.ticn=.bc)
ICNC_SYS = ../bin/icnc-boot
HDRS    = rt.h rt_graphics.h builtins.def arity.h version.h errjump.h ids.h threads.h


# icnc's version (../version.sh), rewritten only when it changes: built
# into every program as the string icnc_version, and installed beside the
# runtime so that icnc can tell whether the two match
version: FORCE
	@../version.sh > $@.tmp$$$$ && (cmp -s $@.tmp$$$$ $@ && rm -f $@.tmp$$$$ || mv $@.tmp$$$$ $@)

version.h: version
	v=$$(cat version) && { echo "#define ICNC_VERSION \"$$v\""; \
	   echo "#define ICNC_VERSION_NUMBER \"$${v#v}\""; } > $@

# how a run-time error converted to failure (&error) jumps back to the
# compiled code: builtin, LLVM's setjmp intrinsics (fast; x86-64 only, other
# targets silently miscompile them), or libc, the C library's _setjmp and
# _longjmp (portable).  auto: builtin on x86-64, libc elsewhere.  The result
# is remembered (errjump), so builds icnc starts keep it; ERRJUMP=auto
# chooses again.
ERRJUMP ?= $(or $(shell cat errjump 2>/dev/null),auto)
errjump: FORCE
	@case "$(ERRJUMP)" in \
	   auto) case "$$($(CC) -dumpmachine)" in x86_64-* | amd64-*) v=builtin ;; *) v=libc ;; esac ;; \
	   builtin | libc) v=$(ERRJUMP) ;; \
	   *) echo "ERRJUMP must be auto, builtin or libc" >&2; exit 1 ;; \
	esac; \
	echo $$v > $@.tmp$$$$ && (cmp -s $@.tmp$$$$ $@ && rm -f $@.tmp$$$$ || mv $@.tmp$$$$ $@)

# the numbers the compiler and runtime share, for C (from ../compiler/ids.icn)
ids.h: ../compiler/ids.icn
	(echo "/* generated from compiler/ids.icn by runtime/Makefile: do not edit */"; \
	 sed -n 's/^\$$define[ \t]*\([A-Za-z_0-9]*\)[ \t]*\(-*[0-9][0-9]*\).*/#define \1 (\2)/p' ../compiler/ids.icn) > $@

# helper threads (rt_helper.c, doc/threads.md): yes uses POSIX threads to
# take blocking system calls off the green threads; no keeps every call on
# the one thread.  auto: yes if <pthread.h> is there.  Remembered (threads)
# like ERRJUMP; THREADS=auto chooses again.
THREADS ?= $(or $(shell cat threads 2>/dev/null),auto)
threads: FORCE
	@case "$(THREADS)" in \
	   auto) if echo '#include <pthread.h>' | $(CC) -E -x c - > /dev/null 2>&1; then v=yes; else v=no; fi ;; \
	   yes | no) v=$(THREADS) ;; \
	   *) echo "THREADS must be auto, yes or no" >&2; exit 1 ;; \
	esac; \
	echo $$v > $@.tmp$$$$ && (cmp -s $@.tmp$$$$ $@ && rm -f $@.tmp$$$$ || mv $@.tmp$$$$ $@)

threads.h: threads
	if [ "$$(cat threads)" = yes ]; then echo "#define ICNC_THREADS 1" > $@; else echo "/* no helper threads */" > $@; fi

errjump.h: errjump
	echo "#define ICNC_ERRJUMP_$$(tr a-z A-Z < errjump) 1" > $@

librt.bc: version errjump threads icon-builtins $(BCS) $(IBCS)
	llvm-link $(BCS) $(IBCS) -o $@

%.ll: %.ticn rt_types.ticn ../compiler/ids.icn $(ICNC_SYS)
	ICNC_HOME=$(CURDIR)/.. $(ICNC_SYS) -sys -o $@ $<

%.bc: %.ll
	$(CC) -O2 -flto -c -Wno-override-module $< -o $@

$(ICNC_SYS): ../compiler/icnc.icn ../compiler/sysgen.icn
	$(MAKE) -C .. bin/icnc-boot

%.bc: %.c $(HDRS)
	$(CC) $(CFLAGS) -c -emit-llvm $< -o $@

# regenerate the list of built-in functions from the sources
builtins.def: $(SRCS) $(ISRCS)
	(cat $(SRCS) | grep -o '^FUNC([A-Za-z_0-9]*)\|^FUNCF([A-Za-z_0-9]*\|^MATH1([A-Za-z_0-9]*' | \
	  sed 's/FUNCF(//; s/FUNC(//; s/MATH1(//; s/)//'; \
	 cat $(ISRCS) | sed -n 's/^function \.\([A-Za-z_0-9]*\).*/\1/p') | \
	  LC_ALL=C sort -u | sed 's/.*/BI(&)/' > $@

# the table of built-in functions, for rt_builtin.ticn
builtins.inc: builtins.def arity.h
	(echo "# generated from builtins.def and arity.h by the Makefile: do not edit"; \
	 echo "\$$define NBUILTINS `grep -c '^BI(' builtins.def`"; \
	 sed -n 's/^BI(\(.*\))/external bi_\1 : Proc/p' builtins.def; \
	 echo "const bitab:[]*Proc"; sed -n 's/^BI(\(.*\))/   bi_\1/p' builtins.def; echo "end"; \
	 echo "const arities:[]Arity"; \
	 sed -n 's/^ARITY(\([^,]*\), *\(-*[0-9]*\))/   bi_\1, \2, 0/p; s/^ICON_ARITY(\([^,]*\), *\(-*[0-9]*\))/   bi_\1, \2, 1/p' arity.h; \
	 echo "   &null, 0, 0"; echo "end") > $@

# the configured Unicon's settings for -unicon (probe/probe.icn), or the
# defaults when there is none; regenerated when that Unicon changes
# which Unicon dialect.inc came from, rewritten only when that changes
dialect.home: FORCE
	@echo "$(UNICON_HOME)" > $@.tmp$$$$ && (cmp -s $@.tmp$$$$ $@ && rm -f $@.tmp$$$$ || mv $@.tmp$$$$ $@)

dialect.inc: probe/probe.icn probe/dialect.default builtins.def dialect.home $(if $(UNICON_HOME),$(UNICON_HOME)/bin/iconx)
	@if [ -n "$(UNICON_HOME)" ]; then \
	   d=$$(mktemp -d) && cp probe/probe.icn $$d/ && \
	   (cd $$d && "$(UNICON_HOME)/bin/unicon" -s probe.icn > /dev/null 2>&1) && \
	   (cd $$d && PATH="$(UNICON_HOME)/bin:$$PATH" ./probe $$(sed -n 's/^BI(\(.*\))/\1/p' $(CURDIR)/builtins.def)) > $@.tmp$$$$ && \
	   mv $@.tmp$$$$ $@; s=$$?; rm -rf $$d; exit $$s; \
	else cp probe/dialect.default $@; echo "dialect.inc: no UNICON_HOME, default settings"; fi

# the built-in functions Arizona Icon has (probe/iconprobe.icn, run under
# the configured Icon, or the default list): a program Arizona Icon
# translated sees only these (compiler/icnc.icn reads icon-builtins;
# rt_builtin.ticn includes icon-builtins.inc)
icon.home: FORCE
	@echo "$(ICON_HOME)" > $@.tmp$$$$ && (cmp -s $@.tmp$$$$ $@ && rm -f $@.tmp$$$$ || mv $@.tmp$$$$ $@)

icon-builtins: probe/iconprobe.icn probe/icon-builtins.default builtins.def icon.home
	@if [ -n "$(ICON_HOME)" ]; then \
	   d=$$(mktemp -d) && cp probe/iconprobe.icn $$d/ && \
	   (cd $$d && "$(ICON_HOME)/bin/icont" -s iconprobe.icn > /dev/null 2>&1) && \
	   (cd $$d && PATH="$(ICON_HOME)/bin:$$PATH" ./iconprobe $$(sed -n 's/^BI(\(.*\))/\1/p' $(CURDIR)/builtins.def)) > $@.tmp$$$$ && \
	   mv $@.tmp$$$$ $@; s=$$?; rm -rf $$d; echo "icon-builtins: $$(grep -vc '^#' $@) of Icon's built-ins (ICON_HOME)"; exit $$s; \
	else cp probe/icon-builtins.default $@; echo "icon-builtins: no ICON_HOME, the default list"; fi

icon-builtins.inc: icon-builtins
	(echo "# generated from icon-builtins by the Makefile: do not edit"; \
	 echo "const icon_bitab:[]*Proc"; grep -v '^#' icon-builtins | sed 's/.*/    bi_&/'; \
	 echo "    &null"; echo "end") > $@

rt_builtin.ll: builtins.inc dialect.inc icon-builtins.inc

clean:
	rm -f *.bc $(ISRCS:.ticn=.ll) version version.h errjump errjump.h threads threads.h ids.h dialect.home icon.home icon-builtins icon-builtins.inc

FORCE:
.PHONY: clean FORCE
