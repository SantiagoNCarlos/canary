# Canary - top-level Makefile
#
#   make target        build every QNX x86_64 binary into build/x86_64/ (PLATFORM= kvm|qemu|hw)
#   make host          create host/.venv (numpy, scipy) for the Python tools
#   make test          host C tests + Python tests
#   make models        train the demo models into build/models/*.cnry
#   make kick-sweep    calibrate the demo kick (writes params.json demo.kick_*)
#   make image         build the QNX QEMU image (IMAGE_DIR=~/canary-image), ENV-4
#   make analyze       static analysis of the safety core (gcc -fanalyzer, cppcheck + MISRA C:2012)
#   make deploy        copy binaries, scripts and models to <target>:/data/canary
#   make secpol        install the security policy (ISO-3), then restart QEMU
#   make check-target | start | stop | status | logs | demo
#   TARGET=kvm (default, QEMU/KVM server) or TARGET=tcg (QEMU TCG on the Mac)
#   make run BIN=<name> [ARGS="..."] [T=<seconds>]
#
# All target commands are non-interactive (ssh -o BatchMode=yes, no -t) and
# bounded by a timeout, see scripts/qnx_env.sh.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0

SHELL := /bin/bash
QNX_SDP ?= $(HOME)/qnx800
QNX_ENV ?= $(QNX_SDP)/qnxsdp-env.sh

QCC      ?= qcc -Vgcc_ntox86_64
HOSTCC   ?= gcc
WARN     := -Wall -Wextra -Werror=implicit-function-declaration  # MISRA 17.3 (mandatory), docs/MISRA_DEVIATIONS.md
CSTD     := -std=c11
QCFLAGS  := $(CSTD) -D_QNX_SOURCE $(WARN) -O2 -g -Icommon -Itarget/lib
HCFLAGS  := $(CSTD) -D_DEFAULT_SOURCE $(WARN) -O2 -g -Icommon
LDLIBS   := -lm
TLDLIBS  := -lm -lslog2 -lsocket
# HAM (com.qnx.qnx800.target.os_services.ham) is not in the QEMU image: `make
# deploy` copies ham, hamctrl and libham.so.2 from the SDP into $(CANARY_DIR)
# on every deploy (/data is reset on each QEMU boot), and binaries that use
# libham find it through this runpath.
CANARY_DIR ?= /data/canary

# Target profile: kvm (default: QEMU/KVM on the Linux server, ssh alias qnx-kvm
# via ProxyJump kvmhost) or tcg (QEMU TCG on the Mac, ssh alias qnx).
# The telemetry destination per target is in params.json telemetry.targets
# (addresses of your own network in the git-ignored common/params.local.json).
TARGET ?= kvm
ifeq ($(TARGET),kvm)
CANARY_TARGET ?= qnx-kvm
DEFAULT_PLATFORM := kvm
else ifeq ($(TARGET),tcg)
CANARY_TARGET ?= qnx
DEFAULT_PLATFORM := qemu
else
$(error unknown TARGET=$(TARGET) (tcg or kvm))
endif
export TARGET CANARY_TARGET
HAM_SDP  := $(or $(QNX_TARGET),$(QNX_SDP)/target/qnx)/x86_64
HAM_FILES := $(HAM_SDP)/usr/sbin/ham $(HAM_SDP)/usr/sbin/hamctrl $(HAM_SDP)/usr/lib/libham.so.2
HAM_LDLIBS := -lham -Wl,-rpath,$(CANARY_DIR)/lib

BUILD    := build
TBUILD   := $(BUILD)/x86_64
HBUILD   := $(BUILD)/host

PARAMS_H := common/params.h
COMMON_SRC := $(wildcard common/*.c)
COMMON_HDR := $(wildcard common/*.h) $(PARAMS_H)
TLIB_SRC   := $(wildcard target/lib/*.c)
TLIB_HDR   := $(wildcard target/lib/*.h)

# Every target/<name>/ directory with .c files is one binary; extra
# single-file tools live in target/tools/<tool>.c.
APP_DIRS  := $(filter-out target/lib/ target/tools/ target/scripts/,$(sort $(dir $(wildcard target/*/*.c))))
APPS      := $(notdir $(patsubst %/,%,$(APP_DIRS)))
TOOLS     := $(basename $(notdir $(wildcard target/tools/*.c)))
TBINS     := $(addprefix $(TBUILD)/,$(APPS) $(TOOLS))

HOST_TESTS := $(basename $(notdir $(wildcard tests/host/test_*.c)))
HTBINS     := $(addprefix $(HBUILD)/,$(HOST_TESTS))

VENV     := host/.venv
PY       := $(VENV)/bin/python

.PHONY: all target gen host test test-c test-py clean deploy verify-deploy check-target models \
        start stop status logs run demo envprobe kick-sweep bbfetch secpol image analyze

all: target

gen: $(PARAMS_H)

# Platform profile for the V1 attribution threshold (params.json "platform"):
# kvm, qemu or hw; by default the one of TARGET (kvm -> kvm, tcg -> qemu).
# The stamp makes params.h regenerate when it changes.
PLATFORM ?= $(DEFAULT_PLATFORM)
PLATFORM_STAMP := $(BUILD)/platform.stamp
$(shell scripts/platform_stamp.sh $(PLATFORM_STAMP) $(PLATFORM))

$(PARAMS_H): common/params.json common/gen_params.py $(PLATFORM_STAMP)
	python3 common/gen_params.py $< $@ $(PLATFORM)

# ---------------------------------------------------------------- target ----
target: $(TBINS)

define APP_RULE
$(TBUILD)/$(1): $(wildcard target/$(1)/*.c) $(wildcard target/$(1)/*.h) $(COMMON_SRC) $(COMMON_HDR) $(TLIB_SRC) $(TLIB_HDR)
	@mkdir -p $(TBUILD)
	source $(QNX_ENV) >/dev/null && $(QCC) $(QCFLAGS) -o $$@ $(wildcard target/$(1)/*.c) $(COMMON_SRC) $(TLIB_SRC) $$(TLDLIBS)
endef
$(foreach a,$(APPS),$(eval $(call APP_RULE,$(a))))

# Processes that talk to HAM (HAM-1): model_mgr attaches every ctrl_ai by pid
# with a restart action. ctrl_ai itself never talks to HAM (ISO-1).
$(TBUILD)/model_mgr: TLDLIBS += $(HAM_LDLIBS) -lsecpol
# ISO-3: canary_exec -t switches to a security type (libsecpol, in the IFS).
$(TBUILD)/canary_exec: TLDLIBS += -lsecpol
# HAM-2: the supervisor adds notify-pulse conditions to the ctrl_ai entities.
$(TBUILD)/supervisor: TLDLIBS += $(HAM_LDLIBS)

$(TBUILD)/%: target/tools/%.c $(COMMON_SRC) $(COMMON_HDR) $(TLIB_SRC) $(TLIB_HDR)
	@mkdir -p $(TBUILD)
	source $(QNX_ENV) >/dev/null && $(QCC) $(QCFLAGS) -o $@ $< $(COMMON_SRC) $(TLIB_SRC) $(TLDLIBS)

# ------------------------------------------------------------------ host ----
host: $(VENV)/.stamp

$(VENV)/.stamp: host/requirements.txt scripts/make_venv.sh
	scripts/make_venv.sh $(VENV) host/requirements.txt
	@touch $@

$(HBUILD)/test_%: tests/host/test_%.c $(COMMON_SRC) $(COMMON_HDR)
	@mkdir -p $(HBUILD)
	$(HOSTCC) $(HCFLAGS) -o $@ $< $(COMMON_SRC) $(LDLIBS)

test: test-c test-py

test-c: $(HTBINS)
	@set -e; for t in $(HTBINS); do echo "== $$t"; $$t; done

test-py: host $(HTBINS)
	$(PY) -m unittest discover -s tests/host -p 'test_*.py' -v

# Demo models (AI-1, AI-4): trained offline, never committed.
models: host
	@for v in v2 v3 v4; do $(PY) host/train/train_bc.py --preset $$v | tail -n 1; done

# AI-4: demo kick calibration (plot + CSV in docs/evidence/).
kick-sweep: host
	$(PY) host/train/kick_sweep.py

clean:
	rm -rf $(BUILD) $(PARAMS_H)

# ---------------------------------------------------------- target ops ----
check-target:
	@scripts/check_target.sh

# Static analysis of the safety core: build/analysis/ (docs/MISRA_DEVIATIONS.md)
analyze:
	@QNX_SDP=$(QNX_SDP) scripts/static_analysis.sh

# ENV-4: the QEMU image with every option Canary needs (scripts/mkimage.sh)
image:
	@QNX_SDP=$(QNX_SDP) scripts/mkimage.sh

# ISO-3: compile image/secpol/canary.pol and install it on a --secpol=open image
secpol:
	@scripts/secpol_install.sh

deploy: target
	@HAM_FILES="$(HAM_FILES)" scripts/deploy.sh $(TBINS)

# the target runs exactly this build (SHA-256 of binaries, scripts, models)
verify-deploy:
	@HAM_FILES="$(HAM_FILES)" scripts/verify_deploy.sh $(TBINS)

start:
	@scripts/start.sh

stop:
	@scripts/stop.sh

status:
	@scripts/status.sh

logs:
	@scripts/logs.sh

T ?= 10
run:
	@test -n "$(BIN)" || { echo "usage: make run BIN=<name> [ARGS=...] [T=sec]"; exit 2; }
	@scripts/run.sh "$(BIN)" "$(T)" $(ARGS)

# TST-2: the video sequence on the target N times in a row (default 1), plus the black box check
demo:
	@PY=$(PY) N=$(or $(N),1) scripts/demo.sh

# BB-2/BB-3: copy the black box dumps to build/bb/ and verify them
bbfetch: host
	@scripts/bbfetch.sh build/bb
	@for f in build/bb/*.bin; do echo "== $$f"; $(PY) host/bbverify.py --anchors build/bb/anchors_slog2.txt $$f | tail -n 2; done

envprobe: deploy
	@scripts/run.sh envprobe 20 -n 300
