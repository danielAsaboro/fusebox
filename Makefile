# Fusebox
#
#   make              host build (macOS or Linux), simulated room
#   make test         unit tests + end-to-end behaviour tests on the host
#   make qnx          cross-build for the Pi 5 (SECPOL=0 to build without secpol;
#                     needs the QNX SDP 8.0 env:
#                     source ~/qnx800/qnxsdp-env.sh first)
#   make qnx QARCH=x86_64 QGPIO=qnx EMU=1   the Pi build + fake-rpi-gpio, for QEMU
#   make panel        virtual fuse panel on http://localhost:5730
#   make clean

CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Werror=implicit-function-declaration -pthread -Iinclude -Isrc -DFB_SIM_ROOM
LDFLAGS += -pthread

PROGS   := fuseboxd fbctl fb-valve fb-lights fb-leak fb-voice fb-radio fb-weather
CORE    := src/core/house.c src/core/fuse.c src/core/policy.c src/ipc/body.c src/common/fbproc.c

HOST_SRC := $(CORE) src/ipc/ipc_host.c src/hw/gpio_sim.c
# QGPIO=qnx: the Pi's rpi_gpio server. QGPIO=sim: simulated room (QEMU).
QGPIO    ?= qnx
QNX_SRC  := $(CORE) src/ipc/ipc_qnx.c src/hw/gpio_$(QGPIO).c

prog_src = $(firstword $(wildcard src/$(1).c src/drivers/$(1).c src/integrations/$(1).c))

# ---------------------------------------------------------------- host
HB := build/host
HOST_OBJ := $(patsubst src/%.c,$(HB)/obj/%.o,$(HOST_SRC))

all: host
host: $(addprefix $(HB)/bin/,$(PROGS)) $(HB)/policy/fusebox.secpol $(HB)/bin/house.conf

$(HB)/obj/%.o: src/%.c $(wildcard include/*.h src/*/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

define host_prog
$(HB)/bin/$(1): $(HB)/obj/$(patsubst src/%.c,%.o,$(call prog_src,$(1))) $(HOST_OBJ)
	@mkdir -p $$(dir $$@)
	$$(CC) $$^ $$(LDFLAGS) -o $$@
endef
$(foreach p,$(PROGS),$(eval $(call host_prog,$(p))))

$(HB)/bin/house.conf: house.conf
	@mkdir -p $(dir $@)
	cp $< $@

$(HB)/policy/fusebox.secpol: policy/fusebox.secpol
	@mkdir -p $(dir $@)
	cp $< $@

# ---------------------------------------------------------------- tests
TESTS := test_fuse test_policy test_house

$(HB)/bin/test_%: tests/unit/test_%.c $(HOST_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ $(LDFLAGS) -o $@

test: host $(addprefix $(HB)/bin/,$(TESTS))
	@for t in $(TESTS); do $(HB)/bin/$$t || exit 1; done
	python3 -I tests/e2e.py --bin $(HB)/bin

unit: $(addprefix $(HB)/bin/,$(TESTS))
	@for t in $(TESTS); do $(HB)/bin/$$t || exit 1; done

# ---------------------------------------------------------------- QNX 8.0, Pi 5
# EMU=1: the Pi build (QGPIO=qnx, real gpio_qnx.c) plus tools/fake-rpi-gpio,
# so the Pi code path runs on QNX under QEMU. fbctl room commands enabled.
EMU     ?= 0
QB      ?= build/qnx-$(QARCH)$(if $(filter sim,$(QGPIO)),-sim)$(if $(filter 1,$(EMU)),-emu)
QCC     ?= qcc
SECPOL  ?= 1
QARCH   ?= aarch64le
QFLAGS  := -Vgcc_nto$(QARCH) -O2 -g -std=gnu11 -Wall -Wextra -Iinclude -Isrc $(addprefix -I,$(QNX_EXTRA_INC))
ifeq ($(QGPIO),sim)
QFLAGS  += -DFB_SIM_ROOM
endif
ifeq ($(EMU),1)
QFLAGS  += -DFB_SIM_ROOM
QEXTRA  := $(QB)/bin/fake-rpi-gpio
endif
ifeq ($(SECPOL),1)
QFLAGS  += -DFB_SECPOL
QLIBS   := -lsecpol
endif
QLIBS   += -lsocket   # fb-weather: QNX keeps sockets in libsocket
QNX_OBJ := $(patsubst src/%.c,$(QB)/obj/%.o,$(QNX_SRC))

qnx: $(addprefix $(QB)/bin/,$(PROGS)) $(QB)/secpol.bin $(QB)/bin/house.conf $(QEXTRA)

$(QB)/bin/house.conf: house.conf
	@mkdir -p $(dir $@)
	cp $< $@

$(QB)/bin/fake-rpi-gpio: tools/fake-rpi-gpio.c include/house.h
	@mkdir -p $(dir $@)
	$(QCC) $(QFLAGS) $< -o $@

$(QB)/obj/%.o: src/%.c $(wildcard include/*.h src/*/*.h)
	@mkdir -p $(dir $@)
	$(QCC) $(QFLAGS) -c $< -o $@

define qnx_prog
$(QB)/bin/$(1): $(QB)/obj/$(patsubst src/%.c,%.o,$(call prog_src,$(1))) $(QNX_OBJ)
	@mkdir -p $$(dir $$@)
	$$(QCC) $$(QFLAGS) $$^ $$(QLIBS) -o $$@
endef
$(foreach p,$(PROGS),$(eval $(call qnx_prog,$(p))))

$(QB)/secpol.bin: policy/fusebox.secpol
	@mkdir -p $(dir $@)
	secpolcompile -o $@ $<

# ---------------------------------------------------------------- panel
panel: host
	node panel/server.mjs --bin $(HB)/bin

clean:
	rm -rf build

.PHONY: all host test unit qnx panel clean
