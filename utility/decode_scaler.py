#!/usr/bin/env python3
"""Read FileSink/SCLDATA v1, including individually zstd-compressed messages.

No third-party Python packages required; compressed input uses libzstd.
Outputs arrival-order JSONL, or a summary with --summary.
"""
import argparse
import ctypes as ct
import ctypes.util
import json
import struct
import sys
from collections import Counter

SCL = b'SCLDATA\0'
CONF = b'SCLCONF\0'
HEAD = (b'FILESNK\0', b'@FS-HEAD')
TAIL = (b'FILETRL\0', b'@FS-TRAI')
ZSTD = b'\x28\xb5\x2f\xfd'
MAX_RECORD = 64 * 1024 * 1024
STATUS = ('BlockCountMismatch', 'GateConflict', 'HbfLayoutInvalid',
          'UnsupportedType', 'ChannelOutsideLayout', 'InputIncomplete',
          'SelectedFeMissing')


def exact(stream, n):
    data = stream.read(n)
    if len(data) != n:
        raise ValueError(f'truncated input: expected {n} bytes, got {len(data)}')
    return data


class Zstd:
    class Buffer(ct.Structure):
        _fields_ = [('src', ct.c_void_p), ('size', ct.c_size_t), ('pos', ct.c_size_t)]

    def __init__(self):
        path = ctypes.util.find_library('zstd')
        if not path:
            raise ValueError('compressed input requires libzstd')
        self.lib = ct.CDLL(path)
        for name, args, result in (
            ('ZSTD_createDStream', [], ct.c_void_p),
            ('ZSTD_freeDStream', [ct.c_void_p], ct.c_size_t),
            ('ZSTD_initDStream', [ct.c_void_p], ct.c_size_t),
            ('ZSTD_decompressStream', [ct.c_void_p, ct.POINTER(self.Buffer), ct.POINTER(self.Buffer)], ct.c_size_t),
            ('ZSTD_isError', [ct.c_size_t], ct.c_uint),
            ('ZSTD_getErrorName', [ct.c_size_t], ct.c_char_p),
        ):
            f = getattr(self.lib, name); f.argtypes = args; f.restype = result

    def check(self, value):
        if self.lib.ZSTD_isError(value):
            raise ValueError(self.lib.ZSTD_getErrorName(value).decode())
        return value

    def frame(self, stream):
        ctx = self.lib.ZSTD_createDStream()
        if not ctx:
            raise MemoryError('ZSTD_createDStream')
        try:
            self.check(self.lib.ZSTD_initDStream(ctx))
            while True:
                data = stream.read(65536)
                if not data:
                    raise ValueError('truncated zstd frame')
                source = ct.create_string_buffer(data)
                inp = self.Buffer(ct.cast(source, ct.c_void_p), len(data), 0)
                while True:
                    target = ct.create_string_buffer(65536)
                    out = self.Buffer(ct.cast(target, ct.c_void_p), len(target), 0)
                    remaining = self.check(self.lib.ZSTD_decompressStream(ctx, ct.byref(out), ct.byref(inp)))
                    if out.pos:
                        yield target.raw[:out.pos]
                    if remaining == 0:
                        stream.seek(-(len(data) - inp.pos), 1)
                        return
                    if inp.pos == inp.size and out.pos < out.size:
                        break
        finally:
            self.lib.ZSTD_freeDStream(ctx)


def normalized(stream):
    """Yield uncompressed bytes, preserving plain FileSink wrappers."""
    decoder = None
    while True:
        pos = stream.tell()
        magic = stream.read(8)
        if not magic:
            return
        if magic[:4] == ZSTD:
            stream.seek(pos)
            if decoder is None:
                decoder = Zstd()
            yield from decoder.frame(stream)
        elif magic in HEAD + TAIL or magic in (SCL, CONF):
            prefix = magic + exact(stream, 8)
            n = (struct.unpack_from('<I', prefix, 12)[0] if magic in (SCL, CONF) else
                 struct.unpack_from('<Q' if magic.startswith(b'@') else '<I', prefix, 8)[0])
            if n < 16 or n > MAX_RECORD:
                raise ValueError(f'invalid record size {n} at physical offset {pos}')
            yield prefix
            yield exact(stream, n - 16)
        else:
            raise ValueError(f'unknown magic {magic!r} at physical offset {pos}')


class ChunkReader:
    def __init__(self, chunks):
        self.chunks = iter(chunks); self.pending = b''

    def read(self, n):
        parts = []
        while n:
            if not self.pending:
                self.pending = next(self.chunks, b'')
                if not self.pending:
                    break
            take = min(n, len(self.pending))
            parts.append(self.pending[:take]); self.pending = self.pending[take:]; n -= take
        return b''.join(parts)


def read_config(data):
    run, worker, nc, ns, ng, nt, reserved = struct.unpack_from('<Q6I', data, 16)
    if reserved or 48 + 4 * (nc + ns + ng + 2 * nt) > MAX_RECORD:
        raise ValueError('invalid SCLCONF array lengths')
    reader = ChunkReader((data[48:],))
    config = dict(kind='config', run=run, first_worker=worker)
    for name, count, cols in (('channels', nc, 2), ('subgroups', ns, 2),
                              ('groups', ng, 1), ('triggers', nt, 1)):
        values = list(struct.iter_unpack('<' + cols * 'I', exact(reader, 4 * cols * count)))
        if any(a >= b for a, b in zip(values, values[1:])):
            raise ValueError('unordered/duplicate SCLCONF mapping')
        if name == 'channels' and any(ch >= 256 for _, ch in values):
            raise ValueError('invalid SCLCONF channel number')
        config[name] = values if cols == 2 else [v[0] for v in values]
    for name in ('trigger_signals', 'trigger_expression', 'trigger_width',
                 'spill_gate_bit', 'spill_gate_active_high'):
        n, = struct.unpack('<I', exact(reader, 4))
        config[name] = exact(reader, n).decode()
    if reader.read(1):
        raise ValueError('extra bytes in SCLCONF')
    return config, (nc, ns, ng, nt)


def records(stream, lengths=None, metadata=None):
    reader = ChunkReader(normalized(stream))
    file_run = None
    has_config = has_data = False
    while True:
        magic = reader.read(8)
        if not magic:
            return
        prefix = magic + exact(reader, 8)
        if magic in HEAD + TAIL:
            n = struct.unpack_from('<Q' if magic.startswith(b'@') else '<I', prefix, 8)[0]
            if n < 304 or n > MAX_RECORD:
                raise ValueError(f'invalid FileSink wrapper length {n}')
            wrapper = prefix + exact(reader, n - 16)
            run, start, stop = struct.unpack_from('<Qqq', wrapper, 24)
            if magic in HEAD:
                file_run = run
            elif file_run is not None and run != file_run:
                raise ValueError('FileSink trailer run mismatch')
            if metadata is not None:
                metadata.append(dict(kind='header' if magic in HEAD else 'trailer',
                                     run=run, start=start, stop=stop))
            continue
        if magic == CONF:
            version, hbytes, n = struct.unpack_from('<HHI', prefix, 8)
            if has_config or has_data or version != 1 or hbytes != 48 or not 48 <= n <= MAX_RECORD:
                raise ValueError('unexpected or invalid SCLCONF header')
            config, layout = read_config(prefix + exact(reader, n - 16))
            if file_run is not None and config['run'] != file_run:
                raise ValueError('SCLCONF run differs from file run')
            if lengths is not None and tuple(lengths) != layout:
                raise ValueError('provided array lengths do not match SCLCONF')
            file_run, lengths, has_config = config['run'], layout, True
            if metadata is not None:
                metadata.append(config)
            continue
        if magic != SCL:
            raise ValueError(f'unknown decompressed magic {magic!r}')
        version, hbytes, n = struct.unpack_from('<HHI', prefix, 8)
        if version != 1 or hbytes < 48 or n < hbytes or n > MAX_RECORD or (n-hbytes) % 4:
            raise ValueError(f'invalid SCLDATA header: version={version} header={hbytes} bytes={n}')
        data = prefix + exact(reader, n - 16)
        has_data = True
        run, seq, worker, tf, accepted, flags, gate, valid = struct.unpack_from('<QQIIIHBB', data, 16)
        if file_run is not None and run != file_run:
            raise ValueError(f'SCLDATA run {run} differs from file run {file_run}')
        values = list(struct.unpack_from(f'<{(n-hbytes)//4}I', data, hbytes))
        result = dict(run=run, worker=worker, sequence=seq, tf_id=tf, accepted=accepted,
                      status=flags, status_names=[name for bit,name in enumerate(STATUS) if flags & (1 << bit)],
                      gate_mask=gate, gate_valid_mask=valid, record_bytes=n)
        if flags & ~((1 << len(STATUS))-1):
            result['unknown_status_bits'] = flags & ~((1 << len(STATUS))-1)
        if lengths is None:
            result['counts'] = values
        else:
            nc, ns, ng, nt = lengths
            if len(values) != nc + ns + ng + 2*nt:
                raise ValueError(f'array lengths mismatch: record has {len(values)} uint32 values, '
                                 f'layout requires {nc+ns+ng+2*nt}')
            offset = 0
            for name, count in zip(('channels','subgroups','groups','before','after'), (nc,ns,ng,nt,nt)):
                result[name] = values[offset:offset+count]; offset += count
        yield result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input', help='ScalerCollector .scl, ScalerSink .dat or NestDAQ .zst file')
    for name in ('channels','subgroups','groups','triggers'):
        parser.add_argument('--'+name, type=int, help='array length (trigger IDs, not trigger hits)')
    parser.add_argument('--limit', type=int, help='read only first N records; remainder is NOT validated')
    parser.add_argument('--summary', action='store_true', help='output summary instead of every TF')
    args = parser.parse_args()
    lengths = [getattr(args,n) for n in ('channels','subgroups','groups','triggers')]
    if any(n is not None for n in lengths):
        lengths = [0 if n is None else n for n in lengths]
        if any(n < 0 for n in lengths): parser.error('array lengths must be nonnegative')
    else:
        lengths = None
    if args.limit is not None and args.limit < 1: parser.error('--limit must be positive')
    total = accepted = 0; workers = Counter(); flags = Counter(); sizes = Counter(); metadata = []
    first = {}; last = {}; sequence_errors = 0
    try:
        with open(args.input, 'rb') as stream:
            iterator = records(stream, lengths, metadata)
            try:
                for r in iterator:
                    total += 1; accepted += r['accepted']; worker = r['worker']
                    workers[worker] += 1; flags[r['status']] += 1; sizes[r['record_bytes']] += 1
                    if worker in last and r['sequence'] != last[worker]+1: sequence_errors += 1
                    first.setdefault(worker, r['sequence']); last[worker] = r['sequence']
                    if not args.summary: print(json.dumps(r, separators=(',',':')))
                    if args.limit and total >= args.limit: break
            finally:
                iterator.close()
        if args.summary:
            print(json.dumps(dict(records=total, accepted=accepted, workers=workers,
                                  status_counts=flags, record_sizes=sizes,
                                  first_sequence=first, last_sequence=last,
                                  sequence_discontinuities=sequence_errors, file_metadata=metadata,
                                  limited=args.limit is not None), indent=2))
    except (OSError, ValueError) as error:
        print(f'decode error after {total} records: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
