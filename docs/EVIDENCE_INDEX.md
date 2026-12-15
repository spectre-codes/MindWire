# Evidence index

Every number in `README.md` and `docs/DEVPOST.md` comes from one of these files. QEMU = QNX OS 8.0.0 on QEMU/KVM.

| Area | Files |
|---|---|
| Live QNX smoke, fix pass (Dec 15) | `evidence/phase3_20261215_013852.txt` (no policy), `evidence/phase3_20261215_014210_secpol.txt` (policy), `evidence/phase3_20261215_023917_secpol.txt` (freeze + slog2 head); each with `_telemetry.ndjson` + `_evidence.pub`; `evidence/phase5/fix/live_summary.txt`, `evidence/phase5/fix/f1_counts.txt` |
| Live QEMU matrix | `evidence/phase5/live_matrix_20261215_095736.txt`, `evidence/phase5/live_matrix_20261215_110202_secpol.txt` (+ `.ndjson.xz`, `.sha256`, `_evidence.pub`) |
| Host fault matrix, adversarial | `evidence/phase5/fault_matrix_summary.txt`, `fault_matrix_scan400_summary.txt`, `fault_matrix*.csv`, `adversarial_summary.txt`, `adversarial.csv` |
| CBMC | `evidence/phase5/cbmc_summary.txt`, `evidence/phase5/fix/cbmc_*.txt`, `docs/PROOFS.md` |
| Fuzzing | `evidence/phase5/fuzz/fuzz_summary.txt`, `coverage_*.txt`, `*.log` |
| MISRA | `evidence/phase5/misra/misra_summary.txt`, `misra_by_rule.txt`, `docs/MISRA_REPORT.md` |
| Kernel trace | `evidence/phase5/trace/trace_analysis.txt`, `trace_run.txt`, `*.kev.xz`, `SHA256SUMS` |
| F1/F2 fixes | `evidence/phase5/fix_f1_*.txt`, `fix_f2_*.txt`, `evidence/phase5/fix/` |
| Host tests, cockpit, recordings | `evidence/phase5/a6_host_test.log`, `a6_cockpit_selftest.txt`, `a6_gonogo_*.txt`, `a1_reset_hold_check.txt`, `a5_qnx_fixture_*.png`, `host/TRACK_C_CHECK.md` |
| Human-in-the-loop session (Dec 15) | `evidence/gonogo_20261215_204337.txt`, `evidence/phase5/drive1_segments.txt` (`scripts/drive_segments.py`), `recordings/drive1_20261215_203225.jsonl` + `.pub` |
| CI sample | `tests/sample/sample_capture.ndjson`, `tests/sample/sample_capture.pub` (`scripts/judge_check.sh`) |
| Repository hygiene | `evidence/phase5/b1_hygiene.txt` |
| Notes per phase | `docs/PHASE2_NOTES.md` … `docs/PHASE5_NOTES.md`, `docs/HANDOFF.md`, `docs/ARCHITECTURE.md` |
