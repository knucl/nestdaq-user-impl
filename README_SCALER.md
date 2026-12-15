# LogicFilter TF scaler output (experimental)

This adds a dedicated `scaler` output to LogicFilter. It does not add a collector,
configuration JSON records, aggregation, a GUI, disk spooling, or retransmission.
Main TF/STF/TRGTIME formats and FileSink are unchanged. Default: disabled.

## Options (string properties, set before init task)

| Option | Default | Meaning |
|---|---|---|
| scaler-enable | false | Enable scaler production |
| scaler-chan-name | scaler | Dedicated output channel, exactly one socket |
| scaler-channel-mode | off | `off`, `selected` (explicit FE IDs), or `all` (all received FEs) |
| scaler-fe-ids | empty | Required in selected mode: `FEM ...` |
| scaler-fe-channels | empty | Optional channel-count overrides: `FEM:COUNT ...`, COUNT 1..256 |
| scaler-subgroup-enable | false | Count subgroup rising edges |
| scaler-group-enable | false | Count group rising edges |
| scaler-trigger-enable | true | Per-trigger pre/post-prescale and accepted-record counts |
| scaler-queue-mib | 16 | Queue byte limit, 1..4096 MiB, plus one in-flight record |
| scaler-send-timeout-ms | 10 | Finite sender timeout, 1..1000 ms |

For example, after exporting the correct Redis DB2 URL as `server`:

```bash
redis-cli -u "$server" HSET parameters:LogicFilter \
  scaler-enable true scaler-chan-name scaler \
  scaler-channel-mode selected \
  scaler-fe-ids '0xc0a80b65' \
  scaler-subgroup-enable true scaler-group-enable true \
  scaler-trigger-enable true
```

Channel counting is independent of trigger-signals. Selected FEs need not
participate in triggers; trigger FEs need not be selected. For example:

```bash
redis-cli -u "$server" HSET parameters:LogicFilter \
  scaler-channel-mode selected \
  scaler-fe-ids '0xc0a80b65 0xc0a80b68'
```

These are EXAMPLE addresses/counts. Check actual hardware and firmware. Supported
TDC decoding is the same four formats as existing Mark: TDC64H, TDC64L,
TDC64H_V3, TDC64L_V3. Defaults are 64 channels for H types (2/5), 128 for L
types (3/6). These are hardware conventions, not counts inferred from hits.
Override nonstandard boards with scaler-fe-channels, e.g. '0xc0a80b65:32'.
Unknown types require an explicit count override; unsupported decoding still
sets the UnsupportedType flag and cannot produce meaningful hit counts.

Use scaler-channel-mode all to count every received FE without specifying IDs.
The first TF establishes the layout from its FE types, sorted by numeric FEM ID
then channel (including zero-hit channels). The layout is fixed until the next
PreRun. In all mode an incomplete first TF is rejected; selected mode requires
all selected FEs in the first TF. Later missing FEs retain zero-filled positions
and set status bit 6 (SelectedFeMissing): do not interpret these as measured zero
hits. A new counted FE or changed counted FE type during a run is rejected.
Each worker discovers independently: all workers must receive the same complete
FE configuration for identical array layouts. The mapping is logged; there is
still no persisted configuration record/collector in this implementation.

Replace old scaler-channel-enable settings with scaler-channel-mode; the old
boolean option has been removed. Configuration examples are not applied by this
source change.

## Connection to existing FileSink

Add the following fragment using the existing topology script's endpoint/link
helpers; it is not a complete topology and must not reset the main topology:

```bash
endpoint LogicFilter scaler type push method bind
endpoint ScalerSink in type pull method connect autoSubChannel true
link LogicFilter scaler ScalerSink in
```

Start the existing FileSink executable under service-name `ScalerSink`, with
its own parameters and an output directory distinct from
the main FileSink. Adapt the actual launcher to pass `--service-name ScalerSink`.
Configure the parameter plugin for that service. Do not just run another FileSink
with the main sink's identity/output path. No topology or Redis writes are made
by building this code; the above configuration must be applied explicitly.
On this NestDAQ plugin, omit explicit --id: automatic ID allocation registers
the presence key required by topology discovery (normally ScalerSink-0).

Use default FileSink binary writing; a single scaler message is also a valid
one-part multipart input. FileSink adds its existing file header/trailer. Its
payload consists of arrival-order SCLDATA records; it does not sort TF IDs.

## Decoder

`python3 utility/decode_scaler.py INPUT --summary` prints metadata, record/worker
counts, status frequencies and per-worker sequence discontinuities. It does not
sort TF IDs or assume consecutive IDs across workers.

Use `--limit 100` for a quick prefix check; remaining data/trailer are not
validated. Without --summary, stdout is one JSON object per TF (JSONL): redirect
to a new file if desired. --limit 1 avoids dumping an entire large file.

The current wire format does not store array lengths/mappings. By default the
decoder returns a flat `counts` array; do not infer boundaries from values.
Supply `--channels N --subgroups N --groups N --triggers N` using the saved
layout logs to split arrays into channels/subgroups/groups/before/after. N is
the array length (for triggers, number of configured IDs, NOT hit count).
Omitted lengths become zero if any length is specified; the combined length
must match the record exactly. Identifying individual FE/ch or trigger IDs still
requires the saved configuration/logs. All workers must share the given layout.

Supports plain SCLDATA, FileSink v0/v1 wrappers, NestDAQ individually compressed
zstd frames and whole-file zstd. Python third-party packages are not required;
compressed input loads the system libzstd. Truncation, incompatible version,
run/length mismatch or corrupt compression causes nonzero exit, without scanning
past corruption or silently skipping bytes. Limit: one record at most 64 MiB.

## Scaler record v1

All fields are serialized explicitly, little endian. No struct-memory dump.

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 8 | ASCII `SCLDATA` followed by NUL |
| 8 | 2 | version=1 |
| 10 | 2 | headerBytes=48 |
| 12 | 4 | recordBytes, including header |
| 16 | 8 | runNumber |
| 24 | 8 | workerSequence, reset to 0 at each PreRun |
| 32 | 4 | workerId, numeric suffix of device ID |
| 36 | 4 | input TF ID |
| 40 | 4 | accepted trigger record count (not sum of ID counts) |
| 44 | 2 | statusFlags |
| 46 | 1 | gateMask, low four bits |
| 47 | 1 | gateValidMask, low four bits |
| 48 | variable | uint32 arrays below |

Arrays: channels, subgroups, groups, triggers-before, triggers-after. Disabled
arrays are omitted. Lengths are fixed per init task; index mappings are logged
at initialization (channel mapping at the first TF). Keep those logs and the actual settings for test decoding.
This stage intentionally has NO JSON/config record and NO configId.

Channel order: numeric FEM ID then channel; duplicate physical registrations
count once. Unused channels of selected FEs are also counted and zero-hit channels
retain their slots. Non-selected FEs have no channel counts. Subgroups: group ID then subgroup ID.
Groups/triggers: ascending ID.
Physical hits are counted before delay/window expansion/boundary suppression.
Subgroups and groups count rising edges; bin 0 is compared with OFF and the
state resets at each HBF. Adjacent 64-bit words are treated continuously.
Trigger counts retain the existing trigger boundary/gate/prescale semantics.
Before means after gate selection, before prescale. Prescale phase is worker-local.
All counters are TF-local uint32, saturating at UINT32_MAX without overflow flags.
When trigger counting is disabled, the header's accepted count is unused (0).

Exactly the existing `bsize_min` block range is decoded/countable. Differing block
counts set bit 0; excess blocks are NOT counted. Existing index-based trigger
alignment is unchanged and does not prove that HBF numbers match between FEs.

Status bits:

| Bit | Meaning |
|---:|---|
| 0 | FE block counts differ |
| 6 | A counted FE is missing from this TF; its channel positions remain zero-filled |
| 1 | spill gate conflict |
| 2 | HBD1 ID not within TF ID..TF ID+3 (24-bit modular) |
| 3 | unsupported counted TDC format |
| 4 | received channel outside the channel range of a selected FE |
| 5 | input TF_INCOMPLETE flag |

Gate states use HBD1 from modern type 5/6 only, with `spill-gate-bit` and polarity.
Bit 0 is the HBF whose 24-bit counter equals the low 24 bits of TF ID; bit 3 is
TF ID+3. This mapping must be validated for the input source. Out-of-range IDs
are flagged and gate validity is withheld, rather than guessing block positions.
A bit is valid only when all represented FEs supply agreeing evidence. Unknown
and conflict are treated as ON in gateMask but remain invalid in gateValidMask.
The TF is classified ON if gateMask!=0. Counts include ON and OFF parts of a TF;
they cannot later be split by the gate mask. No per-HBF count records are emitted.

## Backpressure/lifecycle limitations

Only the sender thread accesses the dedicated scaler socket during a run.
TDC decoding remains on the normal LogicFilter thread; no duplicate hit pass.
Record generation/encoding/queueing adds processing cost, even though sending is
separate. The queue uses try-lock: full queue, queue-lock contention, or a stopped
sender drops that record immediately. Send failures/exceptions are counted,
not retried; warnings report losses. This DOES NOT guarantee complete saving.

At PostRun the sender drains for up to 1 second, then discards queued leftovers
and reports them. An in-flight send can take one further configured timeout,
plus scheduling/transport overhead. Memory is bounded by queued bytes plus the
current producer/in-flight buffers. Worker sequence is assigned before enqueue,
so dropped records cause detectable gaps. Crashes can still lose RAM contents.

The run number travels inside every scaler record so later collectors can
separate delayed runs. Existing FileSink still separates runs via its own
PreRun/PostRun lifecycle; it does NOT route messages by the inner runNumber.

## Tests (no hardware)

From the source directory, build standalone test executables outside the repo:

```bash
g++ -std=c++17 -O1 -pthread -I. tests/test_logicfilter_scaler.cxx \
  ScalerCodec.cxx ScalerOutput.cxx -o /tmp/test_logicfilter_scaler
/tmp/test_logicfilter_scaler
```

Production linking requires ScalerCodec.cxx, ScalerOutput.cxx, and Threads::Threads;
CMakeLists.txt adds these to LogicFilter only. Runtime FairMQ send/stop behavior
and end-to-end FileSink reading still require an explicitly authorized DAQ test.
