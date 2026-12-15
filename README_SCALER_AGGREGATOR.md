# Scaler spill Aggregator

Run from nestdaq-user-impl (standard Python and SQLite; no FairMQ or Redis):

```sh
python3 utility/aggregate_scaler.py /path/to/runNNNNNN.scl --db /path/to/trigger.sqlite --follow
```

Use one plain ScalerCollector file (SCLCONF + SCLDATA), not an old FileSink
.zst. The process polls every 0.5 s and only advances over complete records.
It reads only the trigger arrays into Python integers. It writes completed
spills, source progress, and its checkpoint in the same SQLite transaction.
Re-invoke with the same arguments and database to resume. Old checkpoints from
the fixed-window aggregator are not compatible; reprocess into a new database.
An updated Collector publishes a `runNNNNNN.scl.done` marker after successfully
closing a nonempty file. Follow mode checks the marker's run and final byte
size, reads all remaining records, drains the reorder buffer and exits. The
last unclosed spill is saved as partial. An old file or an abnormal stop
may have no marker: only after verifying it is closed, rerun without
`--follow` to finish it manually. Do not finalize a live file. For a different
run, start the command with that run's file; no automatic run discovery.

TF IDs use their low 24 bits and a default step of 4 HBFs (change with
`--tf-step`). The next contiguous TF is consumed immediately; if it hasn't
arrived, later TFs are persisted in `scaler_pending_tf` without a time limit
until it arrives. No spill is published across that gap during follow mode.
Finalizing at EOF processes the remaining records in order and reports real
gaps. This means a permanent gap can block publication until finalization.

Pass `--first-tf 0` for a replay known to start at TF 0 (e.g. run 437); don't
guess this value for live runs. If no first TF is supplied, follow mode uses
`--reorder-tfs` (default 128) only to infer the first TF at startup. Records
earlier than that inferred beginning may require a full offline reprocessing.
For a new database in offline mode without `--first-tf`, the start is not
inferred until EOF. TF wrap handling assumes adjacent arrivals are within
half a counter period. Duplicate TFs and arrivals before the committed start
are counted in `scaler_source.late_or_duplicate_tfs`.
Spill indices start at 1 within each source and are observed ON intervals,
not accelerator spill IDs. Gaps may hide intervals.

At least one valid ON HBF classifies the whole TF as ON. A fully valid OFF TF
closes the spill. An unknown TF cannot start or end a spill; counts from one
inside an open spill are kept and marked partial. Boundary TFs that mix ON and
OFF are counted whole and tracked separately. All totals refer to saved TFs,
not inferred zeroes. `published_at` is SQLite publication time, not a beam
timestamp.

SlowDash can query `scaler_spill` (accepted total and quality per spill) and
`scaler_spill_trigger` (per-ID before/after counts). Dashboard config is not
installed by this script. Live visibility also depends on the Collector's
stdio buffering; this change does not add a periodic Collector fflush.
