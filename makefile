#TOP?=$(shell pwd)
export BUILD_ROOT := $(shell pwd)
include config.mak

SUBDIRS+=KMotionX/src
SUBDIRS+=KMotionDLL
SUBDIRS+=GCodeInterpreter
SUBDIRS+=KMotionServer
SUBDIRS+=KMotionX/examples/test
SUBDIRS+=KMotionX/examples/KFlopConsole
SUBDIRS+=KMotionX/examples/ExecuteGCode
SUBDIRS+=KMotionX/examples/kmxWeb
SUBDIRS+=TCC67

ifeq ($(BUILD_JNI),true)
SUBDIRS+=KMotionX/JNI
endif

KMXHELPERS+=KMotionServer$(EXESUF)
KMXHELPERS+=tcc67$(EXESUF)
KMXPROGS+=kmxWeb$(EXESUF)
KMXLIBS+=libGCodeInterpreter$(LIBEXT)
KMXLIBS+=libKMotion$(LIBEXT)
KMXLIBS+=libKMotionX$(LIBEXT)

DSP_HEADERS:=$(wildcard DSP_KFLOP/*.h)
GCI_HEADERS:= $(wildcard GCodeInterpreter/*.h)
KM_HEADERS:=$(wildcard KMotionDLL/*.h)
KMX_HEADERS:=$(notdir $(wildcard KMotionX/include/*.h)) 
#$(subst KMotionX/include/,,$(wildcard KMotionX/include/**/*.h))

all: subdirs

subdirs: $(SUBDIRS)

$(SUBDIRS):
	$(MAKE) -C $@

INSTALL=install

install: subdirs
	mkdir -p "$(kmxdir)"
	$(INSTALL) -m755 $(addprefix $(BUILD_ROOT)/bin/,$(KMXLIBS)) "$(kmxdir)"
	mkdir -p "$(includedir)/kmx"
	mkdir -p "$(includedir)/kmx/DSP_KFLOP"
	mkdir -p "$(includedir)/kmx/DSP_KOGNA"
	mkdir -p "$(includedir)/kmx/GCodeInterpreter"
	mkdir -p "$(includedir)/kmx/KMotion"
	mkdir -p "$(includedir)/kmx/KMotionX"
	mkdir -p "$(kmxlibexecdir)"
	$(foreach P,$(KMXHELPERS),$(INSTALL) -m755 "$(BUILD_ROOT)/bin/$P" "$(kmxlibexecdir)/$P";)
	mkdir -p "$(bindir)"
	$(foreach P,$(KMXPROGS),$(INSTALL) -m755 "$(BUILD_ROOT)/bin/$P" "$(bindir)/$P";)
	$(INSTALL) -m644 $(addprefix $(BUILD_ROOT)/,$(DSP_HEADERS)) "$(includedir)/kmx/DSP_KFLOP"
	$(INSTALL) -m644 $(addprefix $(BUILD_ROOT)/,$(GCI_HEADERS)) "$(includedir)/kmx/GCodeInterpreter"
	$(INSTALL) -m644 $(addprefix $(BUILD_ROOT)/,$(KM_HEADERS)) "$(includedir)/kmx/KMotion"
	$(INSTALL) -m644 $(addprefix $(BUILD_ROOT)/KMotionX/include/,$(KMX_HEADERS)) "$(includedir)/kmx/KMotionX"
	cp -R "$(BUILD_ROOT)/KMotionX/include/ftdi" "$(includedir)/kmx/KMotionX"
	cp -R "$(BUILD_ROOT)/KMotionX/include/win" "$(includedir)/kmx/KMotionX"
	mkdir -p "$(kmxdatadir)/DSP_KFLOP" "$(kmxdatadir)/DSP_KOGNA" "$(kmxdatadir)/tool-images"
	cp -R "$(BUILD_ROOT)/DSP_KFLOP/." "$(kmxdatadir)/DSP_KFLOP/"
	cp -R "$(BUILD_ROOT)/DSP_KOGNA/." "$(kmxdatadir)/DSP_KOGNA/"
	cp -R "$(BUILD_ROOT)/KMotion/Data/ToolImages/." "$(kmxdatadir)/tool-images/"
	@if test -z "$(DESTDIR)"; then \
	  machine_root="$(HOME)/.kmotionx/default-machine"; \
	  mkdir -p "$$machine_root/data" "$$machine_root/data/tool-images" "$$machine_root/c-programs" "$$machine_root/gcode" "$$machine_root/settings"; \
	  for file in emc.var Default.tbl; do \
	    if test ! -e "$$machine_root/data/$$file"; then \
	      $(INSTALL) -m644 "$(BUILD_ROOT)/KMotionX/default-machine/data/$$file" "$$machine_root/data/$$file"; \
	    fi; \
	  done; \
	  if test ! -e "$$machine_root/c-programs/BlinkKFLOP.c"; then \
	    $(INSTALL) -m644 "$(BUILD_ROOT)/KMotionX/default-machine/c-programs/BlinkKFLOP.c" "$$machine_root/c-programs/BlinkKFLOP.c"; \
	  fi; \
	  if test ! -e "$$machine_root/settings/machine.json"; then \
	    $(INSTALL) -m644 "$(BUILD_ROOT)/KMotionX/default-machine/settings/machine.json" "$$machine_root/settings/machine.json"; \
	  fi; \
	  for src in "$(BUILD_ROOT)/GCode Programs/"*; do \
	    if test -f "$$src"; then \
	      base=$$(basename "$$src"); \
	      if test ! -e "$$machine_root/gcode/$$base"; then \
	        $(INSTALL) -m644 "$$src" "$$machine_root/gcode/$$base"; \
	      fi; \
	    fi; \
	  done; \
	else echo "DESTDIR set: skipping user machine seeding"; fi


uninstall:
	rm -fv $(foreach P,$(KMXLIBS),"$(kmxdir)/$P")
	rm -rfv "$(includedir)/kmx"
	rm -fv $(foreach P,$(KMXPROGS),"$(bindir)/$P")
	rm -fv $(foreach P,$(KMXHELPERS),"$(kmxlibexecdir)/$P")
	rm -rfv "$(kmxdatadir)/DSP_KFLOP" "$(kmxdatadir)/DSP_KOGNA" "$(kmxdatadir)/tool-images"

clean:
#rm -f *.o *~
	rm -f ./bin/*
	for n in $(SUBDIRS); do $(MAKE) -C $$n clean; done
	
testtcc:
	make -C TCC67 testtcc


distclean: clean
	rm -vf config.h config.mak

config.mak:
	@echo "Please run ./configure."
	@exit 1


.PHONY: install uninstall subdirs $(SUBDIRS) clean distclean testtcc
