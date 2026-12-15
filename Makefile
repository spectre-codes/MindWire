# SPDX-License-Identifier: MIT
# MINDWIRE build (Phase 1 contracts + Phase 2 core, libraries, host runner).
#   make host-test        host gcc: contracts, core, plant, ndjson/sha512, whole-system tests,
#                         evidence signing + mw-verify, neural forward pass, surgical-profile reuse
#   make verify           build/host/mw-verify (offline evidence chain + Ed25519 check)
#   make hostsim          build/host/mw_hostsim (Linux runner on 127.0.0.1:7001/7002)
#   make ubsan-test       core + parser under UBSan (trap mode; Fedora lacks the runtimes)
#   make gonogo REC=recordings/NAME.jsonl     Phase 2 gate on a recording
#   make qnx              qcc x86_64 + aarch64le (source qnxsdp-env.sh first):
#                         Gate 0 tools, library objects, and the Phase 3 daemons
#                         (plantd arbiterd driver_detd rescue_aid supervisord telemetryd hogd)
#   make repro-drv-stale  Phase 5: reproducer for finding F1 (docs/PHASE5_NOTES.md)
#   make fault-matrix     Phase 5 item 4: host fault matrix (1,092 runs incl. 84 controls); make adversarial: crafted rescue proposals; make repro-lc-straddle: finding F3
#   make qnx-tools        Phase 5: QNX-only live-smoke tools (mw-pubkey: evidence key over devctl 0x45)
#   make proofs           Phase 5: CBMC proofs of core/mw_core.c in the mw-verify-tools container
#                         (docs/PROOFS.md; evidence/phase5/cbmc_*.txt); proofs-trace K=n, proofs-mutants,
#                         proofs-selftest (host gcc, no container), repro-handback-slow (finding F2)
#   make fuzz             Phase 5 item 3: libFuzzer + ASan/UBSan, 5 targets incl. the core property fuzzer
#                         (fuzz/, evidence/phase5/fuzz/); fuzz-build, fuzz-post; make misra: cppcheck MISRA on core/
#   make clean
# Paths are relative on purpose: the checkout may live in a directory with spaces.

CC_HOST  ?= gcc
QCC      ?= qcc
PY       ?= python3
STD_PURE := -std=c11 -pedantic
STD_QNX  := -std=c11 -D_QNX_SOURCE
WARN     := -Wall -Wextra -Werror -Wpadded -Wshadow -Wcast-align
TWARN    := -Wall -Wextra -Werror -Wshadow
DWARN    := -Wall -Wextra -Werror -Wshadow -Wcast-align -Wformat=2 -Wstrict-prototypes
# Vendored Monocypher 4.0.3 (third_party/monocypher/, verbatim): its own rule, C99, warnings as errors,
# but without the -Wpadded/-Wconversion/-Wcast-align layout checks that apply to MINDWIRE's own code.
MONO_INC := -Ithird_party/monocypher
MWARN    := -Wall -Wextra -Werror
STD_MONO := -std=c99 -pedantic
# Phase 4: Track B models switch on by themselves when their generated headers exist; absent, every
# object is the classical build, byte for byte. The defines change mw_drv_t/mw_planner_t/mw_sim_t, so
# they go to every MINDWIRE translation unit through INC (never to the core, which uses -Iinclude only).
NN_DEFS  := $(if $(wildcard include/generated/mw_model_mind.h),-DMW_HAS_MIND_NET=1) \
            $(if $(wildcard include/generated/mw_model_rescue.h),-DMW_HAS_RESCUE_NET=1)
INC      := -Iinclude -Ilib $(MONO_INC) $(NN_DEFS)
OPT      := -O2
B        := build
HDRS     := $(wildcard include/*.h) $(wildcard lib/*.h) $(wildcard third_party/monocypher/*.h) \
            $(wildcard include/generated/*.h)
CORE     := core/mw_core.c
LIBS     := lib/mw_plant.c lib/mw_arbiter.c lib/mw_score.c lib/mw_synth.c lib/mw_driver.c \
            lib/mw_planner.c lib/mw_sim.c lib/mw_ndjson.c lib/mw_sha512.c lib/mw_evverify.c \
            lib/mw_nn.c
MONO     := third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c
MONO_OBJ  = $(patsubst third_party/monocypher/%.c,$(B)/$(1)/obj/mono_%.o,$(MONO))
OBJS     := $(patsubst lib/%.c,$(B)/host/obj/%.o,$(LIBS)) $(B)/host/obj/mw_core.o $(call MONO_OBJ,host)

.PHONY: all host-test ubsan-test hostsim verify gonogo qnx qnx-x86_64 qnx-aarch64le clean

# Phase 3 QNX daemons (qnx/<name>/<name>.c) and their shared helpers.
QNXD     := plantd arbiterd driver_detd rescue_aid supervisord telemetryd hogd
QNXD_NET := driver_detd telemetryd
QNXD_INC := $(INC) -Iqnx/common
QNXD_HDRS:= $(HDRS) $(wildcard qnx/common/*.h)

all: host-test hostsim

$(B)/host/test_contracts: tests/test_contracts.c $(HDRS)
	@mkdir -p $(@D)
	$(CC_HOST) $(STD_PURE) $(WARN) $(OPT) $(INC) $< -o $@

# The core: strict, conversion-clean, and built without FP registers (proves no floating point).
$(B)/host/obj/mw_core.o: $(CORE) $(HDRS)
	@mkdir -p $(@D)
	$(CC_HOST) $(STD_PURE) $(WARN) -Wconversion -Wsign-conversion $(OPT) -Iinclude -mgeneral-regs-only -c $< -o $@

$(B)/host/obj/%.o: lib/%.c $(HDRS)
	@mkdir -p $(@D)
	$(CC_HOST) $(STD_PURE) $(WARN) $(OPT) $(INC) -c $< -o $@

$(B)/host/obj/mono_%.o: third_party/monocypher/%.c $(wildcard third_party/monocypher/*.h)
	@mkdir -p $(@D)
	$(CC_HOST) $(STD_MONO) $(MWARN) $(OPT) $(MONO_INC) -c $< -o $@

$(B)/host/test_%: tests/test_%.c $(OBJS)
	$(CC_HOST) $(STD_PURE) $(TWARN) $(OPT) $(INC) $^ -lm -o $@

$(B)/host/mw_hostsim: host/sim/mw_hostsim.c $(OBJS)
	$(CC_HOST) -std=c11 $(TWARN) $(OPT) $(INC) $^ -lm -o $@

hostsim: $(B)/host/mw_hostsim

# Phase 4: offline verifier for signed evidence captures (NDJSON).
$(B)/host/mw-verify: tools/mw-verify/mw_verify.c $(OBJS)
	$(CC_HOST) $(STD_PURE) $(TWARN) $(OPT) $(INC) $^ -lm -o $@

verify: $(B)/host/mw-verify

# Phase 5 (new target): reproducer for finding F1 in docs/PHASE5_NOTES.md (a wheel sample stamped ahead
# of the stepped tick -> DRIVER_STALE + Q1_START while steering). Exit 0 = the defect reproduced. F1 is fixed
# (fix pass, lib/mw_driver.c sample_age()), so on today's objects it prints NOT REPRODUCED and exits 1; kept
# for the record. The regression test is tests/test_f1_sample_ahead.c, in host-test.
.PHONY: repro-drv-stale
$(B)/host/repro_drv_future_sample: tools/repro/drv_future_sample.c $(OBJS)
	$(CC_HOST) $(STD_PURE) $(TWARN) $(OPT) $(INC) $^ -lm -o $@

repro-drv-stale: $(B)/host/repro_drv_future_sample
	./$(B)/host/repro_drv_future_sample

# Phase 3: lock-free hand-off structures and the private QNX wire extensions
# (qnx/common/mw_slot.h, mw_qxwire.h) checked on the host, -Wpadded included.
$(B)/host/test_phase3: tests/test_phase3.c $(OBJS) $(wildcard qnx/common/*.h)
	$(CC_HOST) $(STD_PURE) $(TWARN) -Wpadded $(OPT) $(INC) -Iqnx/common tests/test_phase3.c $(OBJS) \
	    -lm -pthread -o $@

host-test: $(B)/host/test_contracts $(B)/host/test_core $(B)/host/test_plant $(B)/host/test_ndjson \
           $(B)/host/test_sim $(B)/host/test_phase3 $(B)/host/mw_hostsim \
           $(B)/host/test_verify $(B)/host/mw-verify $(B)/host/test_nn $(B)/host/test_surgical_profile \
           $(B)/host/test_f1_sample_ahead $(B)/host/test_f2_handback
	./$(B)/host/test_contracts
	./$(B)/host/test_core 3000000
	./$(B)/host/test_plant
	./$(B)/host/test_ndjson 2000000
	./$(B)/host/test_sim 15
	./$(B)/host/test_phase3
	./$(B)/host/test_verify
	./$(B)/host/test_nn
	./$(B)/host/test_surgical_profile
	./$(B)/host/test_f1_sample_ahead
	./$(B)/host/test_f2_handback

ubsan-test:
	@mkdir -p $(B)/host
	$(CC_HOST) -std=c11 -O1 -g $(INC) -fsanitize=undefined,bounds-strict -fsanitize-trap=all \
	    tests/test_core.c $(CORE) -lm -o $(B)/host/test_core_ubsan
	$(CC_HOST) -std=c11 -O1 -g $(INC) -fsanitize=undefined,bounds-strict -fsanitize-trap=all \
	    tests/test_ndjson.c lib/mw_ndjson.c lib/mw_sha512.c $(MONO) -o $(B)/host/test_ndjson_ubsan
	./$(B)/host/test_core_ubsan 3000000
	./$(B)/host/test_ndjson_ubsan 1000000

gonogo: $(B)/host/mw_hostsim
	$(PY) scripts/gonogo.py $(REC)

# $(1) = output arch directory, $(2) = qcc target
define QNX_ARCH
$(B)/$(1)/test_contracts: tests/test_contracts.c $(HDRS)
	@mkdir -p $$(@D)
	$(QCC) -V$(2) $(STD_QNX) $(WARN) $(OPT) $(INC) $$< -o $$@

$(B)/$(1)/gate0_tick: qnx/tools/gate0_tick.c
	@mkdir -p $$(@D)
	$(QCC) -V$(2) $(STD_QNX) $(WARN) $(OPT) $(INC) $$< -o $$@

$(B)/$(1)/test_core: tests/test_core.c $(CORE) $(HDRS)
	@mkdir -p $$(@D)
	$(QCC) -V$(2) $(STD_QNX) $(TWARN) $(OPT) $(INC) tests/test_core.c $(CORE) -lm -o $$@

$(B)/$(1)/libcheck.stamp: $(CORE) $(LIBS) $(MONO) $(HDRS)
	@mkdir -p $(B)/$(1)/obj
	for f in $(CORE) $(LIBS); do $(QCC) -V$(2) $(STD_QNX) $(WARN) $(OPT) $(INC) -c $$$$f \
	    -o $(B)/$(1)/obj/$$$$(basename $$$$f .c).o || exit 1; done
	for f in $(MONO); do $(QCC) -V$(2) $(STD_MONO) $(MWARN) $(OPT) $(MONO_INC) -c $$$$f \
	    -o $(B)/$(1)/obj/mono_$$$$(basename $$$$f .c).o || exit 1; done
	touch $$@

# The objects above, reused as-is by the Phase 3 daemons and mw-verify.
$(B)/$(1)/libmw.a: $(B)/$(1)/libcheck.stamp
	rm -f $$@
	$(3)-ar rcs $$@ $(B)/$(1)/obj/mw_*.o $(B)/$(1)/obj/mono_*.o

$(B)/$(1)/mw-verify: tools/mw-verify/mw_verify.c $(B)/$(1)/libmw.a $(HDRS)
	$(QCC) -V$(2) $(STD_QNX) $(DWARN) $(OPT) $(INC) tools/mw-verify/mw_verify.c $(B)/$(1)/libmw.a -lm -o $$@

# Neural forward pass on the target arch (Track B vectors: test_nn --vectors ml/vectors_<name>.json).
$(B)/$(1)/test_nn: tests/test_nn.c lib/mw_nn.c $(HDRS)
	@mkdir -p $$(@D)
	$(QCC) -V$(2) $(STD_QNX) $(TWARN) $(OPT) $(INC) tests/test_nn.c lib/mw_nn.c -lm -o $$@

$(B)/$(1)/obj/qx_mw_qnxd.o: qnx/common/mw_qnxd.c $(QNXD_HDRS)
	@mkdir -p $$(@D)
	$(QCC) -V$(2) $(STD_QNX) $(DWARN) $(OPT) $(QNXD_INC) -c $$< -o $$@

$(foreach d,$(QNXD),$(eval $(call QNXD_BIN,$(1),$(2),$(d))))

qnx-$(1): $(B)/$(1)/test_contracts $(B)/$(1)/gate0_tick $(B)/$(1)/test_core $(B)/$(1)/libcheck.stamp \
          $(addprefix $(B)/$(1)/,$(QNXD)) $(B)/$(1)/mw-verify $(B)/$(1)/test_nn
endef

# $(1) = arch directory, $(2) = qcc target, $(3) = daemon name
define QNXD_BIN
$(B)/$(1)/$(3): qnx/$(3)/$(3).c $(B)/$(1)/obj/qx_mw_qnxd.o $(B)/$(1)/libmw.a $(QNXD_HDRS)
	$(QCC) -V$(2) $(STD_QNX) $(DWARN) $(OPT) $(QNXD_INC) qnx/$(3)/$(3).c $(B)/$(1)/obj/qx_mw_qnxd.o \
	    $(B)/$(1)/libmw.a -lm -lsecpol $(if $(filter $(3),$(QNXD_NET)),-lsocket) \
	    $(if $(filter $(3),arbiterd),-lslog2) -o $$@
endef

$(eval $(call QNX_ARCH,x86_64,gcc_ntox86_64,ntox86_64))
$(eval $(call QNX_ARCH,aarch64le,gcc_ntoaarch64le,ntoaarch64))

# Step 7: the secpol policy (target-independent binary; mutable, see the file).
$(B)/secpol/mindwire_policy.bin: qnx/secpol/mindwire_policy.txt
	@mkdir -p $(dir $@)
	secpolcompile -m -o $@ $<

qnx: qnx-x86_64 qnx-aarch64le $(B)/secpol/mindwire_policy.bin

# Phase 5 (new target): QNX-only tools used by scripts/qnx_phase3_smoke.sh. mw-pubkey reads arbiterd's
# evidence public key over the read-only devctl MW_QDCMD_EVID_PUBKEY (0x45): a second channel for the
# key besides /tmp/mindwire/evidence.pub. Headers only, no libmw.a.
.PHONY: qnx-tools
define QNX_TOOLS
$(B)/$(1)/mw-pubkey: tools/mw-pubkey/mw_pubkey.c $(QNXD_HDRS)
	@mkdir -p $$(@D)
	$(QCC) -V$(2) $(STD_QNX) $(DWARN) $(OPT) $(QNXD_INC) tools/mw-pubkey/mw_pubkey.c -o $$@
endef
$(eval $(call QNX_TOOLS,x86_64,gcc_ntox86_64))
$(eval $(call QNX_TOOLS,aarch64le,gcc_ntoaarch64le))
qnx-tools: $(B)/x86_64/mw-pubkey $(B)/aarch64le/mw-pubkey

# Phase 5 item 2 (new targets): CBMC proofs of the unmodified core (proofs/, docs/PROOFS.md). Every CBMC run
# happens inside the mw-verify-tools image (tools/Containerfile, built once if missing); when make itself
# already runs inside that image (cbmc on PATH) the runner is called directly.
# The bind mount uses :z (shared label), never :Z: :Z relabels the tree private to the newest container,
# and a second container then cut off the first one mid-run (PROOFS.md, "Runs without a verdict").
# One CBMC container at a time; 5g leaves room for the QEMU target (1 GB) on the 7 GB dev host.
PODMAN    ?= podman
PROOF_IMG ?= mw-verify-tools
PROOF_MEM ?= 5g
K         ?= 2
ifeq ($(shell command -v cbmc 2>/dev/null),)
PROOF_RUN  = $(PODMAN) run --rm --memory=$(PROOF_MEM) -v "$(CURDIR)":/w:z -w /w $(PROOF_IMG)
PROOF_DEP  = proofs-image
else
PROOF_RUN  =
PROOF_DEP  =
endif
.PHONY: proofs proofs-image proofs-trace proofs-mutants proofs-selftest proofs-reverify proofs-ub
proofs-image:
	$(PODMAN) image exists $(PROOF_IMG) || $(PODMAN) build -t $(PROOF_IMG) -f tools/Containerfile .
proofs: $(PROOF_DEP)
	$(PROOF_RUN) proofs/run.sh all
proofs-trace: $(PROOF_DEP)
	$(PROOF_RUN) proofs/run.sh trace $(K) $(TRACE_OPTS)
proofs-mutants: $(PROOF_DEP)
	$(PROOF_RUN) proofs/run.sh mutants
# Fix pass (new targets): the runs that passed before the F1/F2 fixes, into evidence/phase5/fix/; then
# step_ub on its own (60 min cap). Never start both at once.
proofs-reverify: $(PROOF_DEP)
	$(PROOF_RUN) env MW_EV=evidence/phase5/fix proofs/run.sh reverify
proofs-ub: $(PROOF_DEP)
	$(PROOF_RUN) env MW_EV=evidence/phase5/fix MW_TIMEOUT=3600 proofs/run.sh step ub
# Phase 5 item 2 finding F2 (docs/PHASE5_NOTES.md): a slow handback gesture is absorbed by a stale gesture
# timer. Exit 0 = the defect reproduced. F2 is fixed (fix pass, core/mw_core.c purposeful_step()), so on
# today's core it prints NOT reproduced and exits 1; kept for the record. Regression test:
# tests/test_f2_handback.c, in host-test.
.PHONY: repro-handback-slow
$(B)/host/repro_handback_slow: tools/repro/handback_slow_gesture.c $(CORE) $(HDRS)
	@mkdir -p $(@D)
	$(CC_HOST) $(STD_PURE) $(TWARN) $(OPT) -Iinclude tools/repro/handback_slow_gesture.c $(CORE) -o $@
repro-handback-slow: $(B)/host/repro_handback_slow
	./$(B)/host/repro_handback_slow

# Phase 5 item 4 (new targets): host fault matrix (A: seeded worlds x 12 faults) and adversarial rescue proposals
# (B: crafted proposals through the IPC validator, the arbiter wrapper and the core), in-process on the
# unmodified lib/mw_sim. SYNTHETIC drivers (lib/mw_synth). Results: evidence/phase5/{fault_matrix,adversarial}.csv
# and *_summary.txt. FM_JOBS parallel worker processes; FM_ARGS for e.g. --worlds N / --seed S.
.PHONY: fault-matrix adversarial
FM_JOBS ?= 8
FM_ARGS ?=
$(B)/host/fault_matrix: tools/fault_matrix.c $(OBJS)
	$(CC_HOST) $(STD_PURE) $(TWARN) $(OPT) $(INC) $^ -lm -o $@
fault-matrix: $(B)/host/fault_matrix
	./$(B)/host/fault_matrix matrix --jobs $(FM_JOBS) $(FM_ARGS) --csv evidence/phase5/fault_matrix.csv \
	    --summary evidence/phase5/fault_matrix_summary.txt
# Phase 5 item 4 finding F3 (docs/PHASE5_NOTES.md): after a lane change is aborted mid-lane, the ego's centre crosses
# the lane line and the core approves the next lane change (to the shoulder) on the target lane's rear check alone,
# while a vehicle behind in the lane the ego still straddles would need far more than 3.7 m/s^2; the plant's traffic
# (lib/mw_plant.c IDM, |dd| < 1.6 m) brakes too late and hits the ego. Matrix world 148, freeze. Exit 0 = reproduced.
.PHONY: repro-lc-straddle
repro-lc-straddle: $(B)/host/fault_matrix
	./$(B)/host/fault_matrix trace 148 freeze 50 > $(B)/host/repro_lc_straddle.txt
	@tail -1 $(B)/host/repro_lc_straddle.txt
	@grep -q 'crash_into_vehicle 1 envelope breaches 0 X5b_approvals 1' $(B)/host/repro_lc_straddle.txt && \
	    echo "F3 REPRODUCED (trace: $(B)/host/repro_lc_straddle.txt)" || { echo "F3 NOT reproduced"; exit 1; }

adversarial: $(B)/host/fault_matrix
	./$(B)/host/fault_matrix adversarial --jobs $(FM_JOBS) $(FM_ARGS) --csv evidence/phase5/adversarial.csv \
	    --summary evidence/phase5/adversarial_summary.txt

# Phase 5 item 3 (new targets): libFuzzer + ASan + UBSan (clang 18 in the mw-verify-tools image) on mw_nj_parse,
# mw_nj_parse_evidence, the host replay loader, mw_nn_validate/forward and a core PROPERTY fuzzer (P1-P8, O1-O10,
# H1-H4 + J), and cppcheck's MISRA C:2012 addon on core/ (docs/MISRA_REPORT.md). One container, nice -n 15, at most
# two fuzz processes at a time (fuzz/run.sh). FZ_RUNS execs per target (default 20M), FZ_TIME cap in s (default 3600).
# Results: evidence/phase5/fuzz/ (fuzz_summary.txt), evidence/phase5/misra/.
.PHONY: fuzz fuzz-build fuzz-post misra
FUZZ_MEM ?= 3500m
FZ_RUNS  ?= 20000000
FZ_TIME  ?= 3600
ifeq ($(shell command -v clang 2>/dev/null),)
FUZZ_RUN  = nice -n 15 $(PODMAN) run --rm --memory=$(FUZZ_MEM) -v "$(CURDIR)":/w:z -w /w -e FZ_RUNS=$(FZ_RUNS) \
            -e FZ_TIME=$(FZ_TIME) $(PROOF_IMG) nice -n 15
FUZZ_DEP  = proofs-image
else
FUZZ_RUN  = env FZ_RUNS=$(FZ_RUNS) FZ_TIME=$(FZ_TIME) nice -n 15
FUZZ_DEP  =
endif
fuzz: $(FUZZ_DEP)
	$(FUZZ_RUN) sh fuzz/run.sh all
fuzz-build: $(FUZZ_DEP)
	$(FUZZ_RUN) sh fuzz/run.sh build
fuzz-post: $(FUZZ_DEP)
	$(FUZZ_RUN) sh fuzz/run.sh post
misra: $(FUZZ_DEP)
	$(FUZZ_RUN) sh scripts/misra_core.sh
# Re-run one saved input (crash file or corpus dir) through a target's ASan/UBSan build without libFuzzer
# (needs make fuzz-build first): make fuzz-repro T=core_props F=build/fuzz/artifacts/core_props/crash-...
.PHONY: fuzz-repro
fuzz-repro: $(FUZZ_DEP)
	$(FUZZ_RUN) ./$(B)/fuzz/bin/fz_$(T)_run $(F)
# Host gcc, no container and no libFuzzer: target T built with UBSan (trap mode) and run on F (file or dir;
# default: T's seeds from fuzz/make_seeds.py). make fuzz-host T=core_props F=build/fuzz/corpus/core_props
FZ_HOST_SRC_nj_parse    = lib/mw_ndjson.c lib/mw_sha512.c $(MONO)
FZ_HOST_SRC_nj_evidence = lib/mw_ndjson.c lib/mw_sha512.c $(MONO)
FZ_HOST_SRC_nn          = lib/mw_nn.c
FZ_HOST_SRC_replay      = $(LIBS) $(CORE) $(MONO)
FZ_HOST_SRC_core_props  = proofs/mw_proof.c $(CORE)
T ?= core_props
F ?= $(B)/fuzz/host_seeds/$(T)
.PHONY: fuzz-host
fuzz-host:
	@mkdir -p $(B)/fuzz/host
	$(CC_HOST) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fsanitize-trap=all $(INC) -Iproofs -Ifuzz \
	    fuzz/fuzz_$(T).c fuzz/standalone.c $(FZ_HOST_SRC_$(T)) -lm -o $(B)/fuzz/host/fz_$(T)
	@if [ "$(F)" = "$(B)/fuzz/host_seeds/$(T)" ]; then $(PY) fuzz/make_seeds.py $(B)/fuzz/host_seeds > /dev/null; \
	  mkdir -p $(B)/fuzz/host_seeds/nn && $(CC_HOST) -std=c11 -O1 $(INC) fuzz/gen_nn_seeds.c lib/mw_nn.c -lm \
	    -o $(B)/fuzz/host/gen_nn_seeds && ./$(B)/fuzz/host/gen_nn_seeds $(B)/fuzz/host_seeds/nn; fi
	./$(B)/fuzz/host/fz_$(T) $(F)

proofs-selftest:
	@mkdir -p $(B)/proofs
	$(CC_HOST) $(STD_PURE) $(TWARN) $(OPT) -Iinclude -Iproofs proofs/selftest.c proofs/mw_proof.c $(CORE) \
	    -o $(B)/proofs/selftest
	python3 proofs/check_constants.py
	for s in 1 2 3 4; do ./$(B)/proofs/selftest 3000000 $$s || exit 1; done

clean:
	rm -rf $(B)
