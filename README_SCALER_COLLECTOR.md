# ScalerCollector

Disable/stop the old auxiliary FileSink before switching the scaler service, not
the main DAQ FileSink. Do not switch during a run.

- Build and deploy both LogicFilter and ScalerCollector. Set
  `scaler-config-enable true` in LogicFilter's parameters (`false` by default
  to remain compatible with the existing FileSink).
- Keep the current topology `link LogicFilter scaler ScalerSink in` and start
  `./start_device.sh ScalerCollector --service-name ScalerSink` (plus the same
  host options as before). Configure `prefix` on `ScalerSink-0` to a directory
  for the output. The collector writes uncompressed `runNNNNNN.scl`; existing
  files are never overwritten. The Collector does not use FileSink's `ext` or
  `multipart` options.
- Read the output with `python3 utility/decode_scaler.py FILE --summary`. The
  setup and array mappings appear under `file_metadata`; lengths are detected
  from the file. Older FileSink formats remain readable.

The first valid SCLCONF is written once ahead of all accepted SCLDATA records.
Each worker must send the same layout/settings (the worker ID itself may differ)
before its own data. Arrival order is the order of the Collector callbacks plus
any already queued messages drained in PostRun; do not infer cross-worker time
ordering from this. Rejected messages are not saved. Sequence gaps are counted;
out-of-order/duplicate sequences from a worker are rejected. This is not a
lossless protocol: in particular it cannot detect an absent worker or lost
trailing records without a run-end manifest. There is no DAQ stop barrier,
compression, spill aggregation, or custom trailer in this version.

After a successful close of a nonempty `.scl` file, the Collector atomically
publishes a sidecar `runNNNNNN.scl.done` without replacing an existing marker.
Its ASCII contents are `SCLDONE 1 RUN BYTES` followed by a newline. The
Aggregator uses this marker to finalize at EOF in follow mode. The marker
attests to successful close, not delivery of every worker record or power-loss
durability. An empty file or a write/close error does not produce a marker.

## SCLCONF v1 (little endian)

48-byte header: magic `SCLCONF\0` (8 bytes), version and header size (uint16
each), record size (uint32), run (uint64), worker (uint32), channel, subgroup,
group, trigger array lengths (four uint32), reserved zero (uint32).
Payload: channel pairs (FEM, channel), subgroup pairs (group, subgroup), group
IDs, trigger IDs (all uint32); then five strings, each with a uint32 byte
length: trigger-signals, trigger-expression (including prescale/gate syntax),
trigger-width, spill-gate-bit, spill-gate-active-high. The files keep the worker
ID of the first config as provenance; it is not a restriction on the data workers.
SCLDATA v1 is unchanged.
