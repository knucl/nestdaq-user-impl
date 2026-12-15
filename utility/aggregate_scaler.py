#!/usr/bin/env python3
"""Follow one plain ScalerCollector .scl file and write spill summaries to SQLite."""
import argparse
import json
import os
import re
import sqlite3
import struct
import sys
import time
from pathlib import Path

from decode_scaler import CONF, SCL, MAX_RECORD, read_config

MOD = 1 << 24
GATES = 0x0f

SCHEMA = """
CREATE TABLE IF NOT EXISTS scaler_source (
    source TEXT PRIMARY KEY, device INTEGER NOT NULL, inode INTEGER NOT NULL,
    byte_offset INTEGER NOT NULL, run INTEGER, config_json TEXT,
    state_json TEXT NOT NULL, finished INTEGER NOT NULL,
    late_or_duplicate_tfs INTEGER NOT NULL, updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS scaler_spill (
    source TEXT NOT NULL, run INTEGER NOT NULL, spill INTEGER NOT NULL,
    first_tf INTEGER NOT NULL, last_tf INTEGER NOT NULL, on_tfs INTEGER NOT NULL,
    accepted INTEGER NOT NULL, missing_tfs INTEGER NOT NULL,
    unknown_gate_tfs INTEGER NOT NULL, mixed_gate_tfs INTEGER NOT NULL,
    status_flags INTEGER NOT NULL, partial INTEGER NOT NULL,
    published_at INTEGER NOT NULL,
    PRIMARY KEY(source, spill)
);
CREATE TABLE IF NOT EXISTS scaler_spill_trigger (
    source TEXT NOT NULL, run INTEGER NOT NULL, spill INTEGER NOT NULL,
    trigger_id INTEGER NOT NULL, before_count INTEGER NOT NULL, after_count INTEGER NOT NULL,
    PRIMARY KEY(source, spill, trigger_id)
);
CREATE TABLE IF NOT EXISTS scaler_pending_tf (
    source TEXT NOT NULL, tf INTEGER NOT NULL, record TEXT NOT NULL,
    PRIMARY KEY(source, tf)
);
"""


def packet(stream):
    """A partial record leaves the cursor at its start for the next poll."""
    offset = stream.tell()
    prefix = stream.read(16)
    if len(prefix) < 16:
        stream.seek(offset)
        return None, bool(prefix)
    magic, version, header, size = struct.unpack('<8sHHI', prefix)
    if magic not in (CONF, SCL) or version != 1 or header != 48 or not header <= size <= MAX_RECORD:
        raise ValueError(f'invalid SCL record at byte {offset}')
    payload = stream.read(size - 16)
    if len(payload) != size - 16:
        stream.seek(offset)
        return None, True
    return (magic, prefix + payload), False


def end_marker(path, stream):
    marker_path = path.with_name(path.name + '.done')
    try:
        with marker_path.open('rb') as marker:
            raw = marker.read(129)
    except FileNotFoundError:
        return None
    m = re.fullmatch(rb'SCLDONE 1 ([0-9]{1,20}) ([0-9]{1,20})\n', raw)
    if not m:
        raise ValueError(f'invalid completion marker: {marker_path}')
    run, size = map(int, m.groups())
    if not 0 < size == os.fstat(stream.fileno()).st_size:
        raise ValueError(f'completion marker size does not match {path}')
    return run, size


class SpillBuilder:
    def __init__(self, state, step, reorder_tfs, emit, db, source, offline):
        self.state, self.step, self.emit = state, step, emit
        self.window = reorder_tfs * step
        self.db, self.source, self.offline = db, source, offline

    def add(self, record):
        s = self.state
        raw = record[0] % MOD
        hi = s['highest']
        tf = raw if hi is None else hi + (raw - hi + MOD//2) % MOD - MOD//2
        if ((s['last'] is not None and tf <= s['last'])
                or (s['first_tf'] is not None and tf < s['first_tf'])):
            s['late'] += 1
            return
        added = self.db.execute('INSERT OR IGNORE INTO scaler_pending_tf VALUES (?,?,?)',
                                (self.source, tf, json.dumps(record)))
        if not added.rowcount:
            s['late'] += 1
            return
        s['highest'] = tf if hi is None else max(hi, tf)
        self.drain()

    def drain(self, final=False):
        s = self.state
        while True:
            row = self.db.execute(
                'SELECT tf,record FROM scaler_pending_tf WHERE source=? ORDER BY tf LIMIT 1',
                (self.source,)).fetchone()
            if row is None:
                break
            tf, record = row
            if not final:
                if s['last'] is None:
                    # Only infer the starting point from a span in follow mode.
                    if self.offline or tf > s['highest'] - self.window:
                        break
                elif tf != s['last'] + self.step:
                    break
            self.consume(tf, json.loads(record))
            self.db.execute('DELETE FROM scaler_pending_tf WHERE source=? AND tf=?',
                            (self.source, tf))
        if final and s['active'] is not None:
            self.close(partial=True)

    def close(self, partial=False):
        s = self.state
        active = s['active']
        active['partial'] |= int(partial)
        self.emit(s['spill'], active)
        s['active'] = None

    def consume(self, tf, record):
        s = self.state
        _, accepted, flags, gate, valid, before, after = record
        delta = self.step if s['last'] is None else tf - s['last']
        missing = max(0, delta // self.step - 1)
        jump = delta != self.step
        s['last'] = tf
        active = s['active']
        if active is not None and jump:
            active['missing'] += missing
            active['partial'] = 1

        # Valid ON evidence is sufficient. Unknown alone cannot start or end a
        # spill; while a spill is open, keep the TF's counts and mark uncertainty.
        known_on = bool(gate & valid)
        known_off = valid == GATES and not gate
        if known_off:
            if active is not None:
                self.close()
            s['previous'] = 'off'
            return
        if active is None:
            if not known_on:
                s['previous'] = 'unknown'
                return
            s['spill'] += 1
            active = s['active'] = dict(
                first=tf, last=tf, n=0, accepted=0, missing=missing,
                unknown=0, mixed=0, flags=0, partial=int(jump or s['previous'] != 'off'),
                before=[0]*len(before), after=[0]*len(after),
            )
        active['last'] = tf
        active['n'] += 1
        active['accepted'] += accepted
        active['unknown'] += int(valid != GATES)
        active['mixed'] += int(known_on and bool(valid & ~gate))
        active['flags'] |= flags
        active['partial'] |= int(valid != GATES or bool(flags))
        for i, (a, b) in enumerate(zip(before, after)):
            active['before'][i] += a
            active['after'][i] += b
        s['previous'] = 'on' if known_on else 'unknown'


def poll(db, path, step, reorder_tfs, batch, finish=False, first_tf=None, auto_finish=False):
    source = str(path)
    with path.open('rb') as stream, db:
        db.execute('BEGIN IMMEDIATE')
        marker = end_marker(path, stream) if auto_finish else None
        finishing = finish or marker is not None
        stat = os.fstat(stream.fileno())
        row = db.execute('SELECT * FROM scaler_source WHERE source=?', (source,)).fetchone()
        config, offset = None, 0
        state = dict(version=2, step=step, reorder=reorder_tfs, first_tf=first_tf,
                     highest=first_tf, last=None if first_tf is None else first_tf - step,
                     previous=None, spill=0, active=None, late=0)
        if row:
            if (row['device'], row['inode']) != (stat.st_dev, stat.st_ino) or stat.st_size < row['byte_offset']:
                raise ValueError('input replaced/truncated; use a new database or source path')
            offset = row['byte_offset']
            config = json.loads(row['config_json']) if row['config_json'] else None
            state = json.loads(row['state_json'])
            if state.get('version') != 2:
                raise ValueError('old reorder checkpoint; use a new database to reprocess this source')
            if (state['step'], state['reorder'], state['first_tf']) != (step, reorder_tfs, first_tf):
                raise ValueError('cannot change TF step/start settings for a checkpointed source')
            if marker is not None and config is not None and config['run'] != marker[0]:
                raise ValueError('completion marker run does not match SCLCONF')
            if row['finished']:
                if stat.st_size != offset:
                    raise ValueError('input grew after finalization; use a new database to reprocess')
                return 0, True

        def emit(spill, a):
            run = config['run']
            db.execute('INSERT INTO scaler_spill VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)', (
                source, run, spill, a['first'], a['last'], a['n'], a['accepted'], a['missing'],
                a['unknown'], a['mixed'], a['flags'], a['partial'], int(time.time())))
            db.executemany('INSERT INTO scaler_spill_trigger VALUES (?,?,?,?,?,?)', (
                (source, run, spill, trig, pre, post)
                for trig, pre, post in zip(config['triggers'], a['before'], a['after'])))

        builder = SpillBuilder(state, step, reorder_tfs, emit, db, source, finishing)
        def count_layout(cfg):
            return len(cfg['triggers']), sum(len(cfg[k]) for k in ('channels', 'subgroups', 'groups'))

        nt, counters = count_layout(config) if config is not None else (0, 0)
        stream.seek(offset)
        count = 0
        done = False
        for _ in range(batch):
            item, partial = packet(stream)
            if item is None:
                if finishing:
                    if partial or config is None:
                        raise ValueError('missing configuration or truncated input at end of run')
                    if marker is not None and (stream.tell() != marker[1]
                                               or os.fstat(stream.fileno()).st_size != marker[1]):
                        raise ValueError('input changed after completion marker')
                    builder.drain(final=True)
                    done = True
                break
            magic, data = item
            count += 1
            if magic == CONF:
                if config is not None:
                    raise ValueError('duplicate SCLCONF')
                config, sizes = read_config(data)
                if marker is not None and config['run'] != marker[0]:
                    raise ValueError('completion marker run does not match SCLCONF')
                if not sizes[3]:
                    raise ValueError('SCLCONF has no trigger counters')
                nt, counters = count_layout(config)
                continue
            if config is None:
                raise ValueError('SCLDATA without preceding SCLCONF')
            if len(data) != 48 + 4*(counters + 2*nt):
                raise ValueError('SCLDATA length does not match SCLCONF')
            run, _, _, tf, accepted, flags, gate, valid = struct.unpack_from('<QQIIIHBB', data, 16)
            if run != config['run'] or (gate | valid) & ~GATES:
                raise ValueError('SCLDATA run mismatch or invalid gate bits')
            prepost = struct.unpack_from(f'<{2*nt}I', data, 48+4*counters)
            builder.add((tf, accepted, flags, gate, valid, prepost[:nt], prepost[nt:]))

        if count or done:
            db.execute('INSERT OR REPLACE INTO scaler_source VALUES (?,?,?,?,?,?,?,?,?,?)', (
                source, stat.st_dev, stat.st_ino, stream.tell(),
                None if config is None else config['run'], None if config is None else json.dumps(config),
                json.dumps(state), int(done), state['late'], int(time.time())))
        return count, done


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input', type=Path, help='one uncompressed .scl file')
    parser.add_argument('--db', type=Path, required=True)
    parser.add_argument('--follow', action='store_true',
                        help='poll a growing file; finalize at EOF only when a valid .scl.done appears')
    parser.add_argument('--interval', type=float, default=0.5)
    parser.add_argument('--tf-step', type=int, default=4)
    parser.add_argument('--first-tf', type=int, help='known first TF ID (low 24 bits); start without a wait')
    parser.add_argument('--reorder-tfs', type=int, default=128,
                        help='initial span to infer the first TF in follow mode when --first-tf is absent')
    parser.add_argument('--batch', type=int, default=4096)
    args = parser.parse_args()
    if not (args.interval > 0 and args.tf_step > 0 and args.batch > 0
            and args.reorder_tfs > 0 and args.reorder_tfs * args.tf_step < MOD//2
            and (args.first_tf is None or 0 <= args.first_tf < MOD)):
        parser.error('invalid poll interval, TF step, batch or reorder window')
    path = args.input.resolve()
    if path == args.db.resolve() or (path.exists() and args.db.exists() and path.samefile(args.db)):
        parser.error('database and input must be distinct files')
    try:
        with sqlite3.connect(args.db, timeout=5) as db:
            db.row_factory = sqlite3.Row
            db.execute('PRAGMA journal_mode=WAL')
            db.executescript(SCHEMA)
            while True:
                count, done = poll(db, path, args.tf_step, args.reorder_tfs, args.batch,
                                   not args.follow, args.first_tf, auto_finish=args.follow)
                if done:
                    return 0
                if args.follow and count < args.batch:
                    time.sleep(args.interval)
    except KeyboardInterrupt:
        return 0
    except (OSError, sqlite3.Error, ValueError) as error:
        print(f'aggregate error: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
