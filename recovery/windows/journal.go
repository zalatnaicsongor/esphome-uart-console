package main

import (
	"compress/zlib"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"io"
	"sort"
	"sync"
	"time"
)

const maxChunk = 1 << 20
const workChunk = 64 << 10
const maxClients = 8
const maxBudgetMiB = 32
const sealSize = 64 << 10
const recordBytes = 32
const sealAge = 5 * time.Second
const recentWindow = 10 * time.Minute

// Reserve a MiB for bounded concurrent reader buffers, serial input/output
// and pipe buffers. The Go/zlib runtime's fixed working state is separate.
const memoryReserve = 1 << 20

var errRange = errors.New("requested bytes are no longer retained or wrong service instance")

type archiveState struct {
	ID                  string
	Oldest, Next        uint64
	Capacity            int // fixed journal budget incl. index and work buffers
	StoredBytes, Blocks int
}

// A block has a logical byte offset, decoded length and last arrival time.
// An encoded length less than logical length identifies zlib, otherwise raw.
type blockRecord struct {
	offset                  uint64
	lastMillis              int64
	start, size, logicalLen uint32
}

// A fixed scratch buffer: incompressible zlib output is discarded, never
// grown. Return success to zlib so the reusable writer finishes normally.
type boundedBuffer struct {
	b        []byte
	n        int
	overflow bool
}

func (w *boundedBuffer) Write(p []byte) (int, error) {
	n := copy(w.b[w.n:], p)
	w.n += n
	w.overflow = w.overflow || n != len(p)
	return len(p), nil
}

// Two circular-arena slices present one byte stream to zlib. Implementing
// ReadByte avoids zlib allocating another buffered reader for each range.
type spanReader struct{ a, b []byte }

func (r *spanReader) Read(p []byte) (int, error) {
	n := copy(p, r.a)
	r.a = r.a[n:]
	m := copy(p[n:], r.b)
	r.b = r.b[m:]
	if n+m == 0 && len(p) > 0 {
		return 0, io.EOF
	}
	return n + m, nil
}
func (r *spanReader) ReadByte() (byte, error) {
	if len(r.a) > 0 {
		b := r.a[0]
		r.a = r.a[1:]
		return b, nil
	}
	if len(r.b) > 0 {
		b := r.b[0]
		r.b = r.b[1:]
		return b, nil
	}
	return 0, io.EOF
}

type journal struct {
	sync.Mutex
	archiveState
	arena                   []byte
	index                   []blockRecord
	head, count, tail, used int
	blockSize, pending      int
	firstMillis, lastMillis int64
	partial, scratch        []byte
	encoded                 boundedBuffer
	encoder                 *zlib.Writer
	decoder                 io.ReadCloser
	source                  spanReader
}

func newJournal(n int) *journal {
	// 32 bytes per record, at most 1 MiB index. Even an all-zero stream
	// eventually hits this fixed metadata bound rather than heap growth.
	records := min(1<<20, n/16) / recordBytes
	return newJournalLayout(sealSize, n-records*recordBytes-2*sealSize, records)
}
func newJournalLayout(block, arena, records int) *journal {
	var id [16]byte
	if _, e := rand.Read(id[:]); e != nil {
		panic(e)
	}
	j := &journal{archiveState: archiveState{ID: hex.EncodeToString(id[:]), Capacity: arena + records*recordBytes + 2*block}, arena: make([]byte, arena), index: make([]blockRecord, records), blockSize: block, partial: make([]byte, block), scratch: make([]byte, block)}
	j.encoded.b = j.scratch
	j.encoder, _ = zlib.NewWriterLevel(&j.encoded, zlib.BestSpeed)
	return j
}
func (j *journal) state() archiveState {
	j.Lock()
	defer j.Unlock()
	a := j.archiveState
	a.StoredBytes = j.used + j.pending
	a.Blocks = j.count
	return a
}

// Seal a bounded partial block when it fills or ages out on arrival.
func (j *journal) seal() {
	raw := j.partial[:j.pending]
	j.encoded.n = 0
	j.encoded.overflow = false
	j.encoder.Reset(&j.encoded)
	_, e := j.encoder.Write(raw)
	closeErr := j.encoder.Close()
	data := raw
	if e == nil && closeErr == nil && !j.encoded.overflow && j.encoded.n < j.pending {
		data = j.scratch[:j.encoded.n]
	}
	for j.used+len(data) > len(j.arena) || j.count == len(j.index) {
		rec := j.record(0)
		j.used -= int(rec.size)
		j.head = (j.head + 1) % len(j.index)
		j.count--
		j.Oldest += uint64(rec.logicalLen)
	}
	n := copy(j.arena[j.tail:], data)
	copy(j.arena, data[n:])
	j.index[(j.head+j.count)%len(j.index)] = blockRecord{
		offset: j.Next - uint64(j.pending), lastMillis: j.lastMillis, start: uint32(j.tail),
		size: uint32(len(data)), logicalLen: uint32(j.pending),
	}
	j.tail = (j.tail + len(data)) % len(j.arena)
	j.used += len(data)
	j.count++
	j.pending = 0
}
func (j *journal) record(i int) blockRecord { return j.index[(j.head+i)%len(j.index)] }
func (j *journal) append(p []byte)          { j.appendAt(p, time.Now().UnixMilli()) }
func (j *journal) appendAt(p []byte, now int64) {
	j.Lock()
	defer j.Unlock()
	if len(p) == 0 {
		return
	}
	// Keep timestamp ordering even across a backwards adjustment of the host clock.
	now = max(now, j.lastMillis)
	if j.pending > 0 && now-j.firstMillis >= sealAge.Milliseconds() {
		j.seal()
	}
	for len(p) > 0 {
		if j.pending == 0 {
			j.firstMillis = now
		}
		j.lastMillis = now
		n := copy(j.partial[j.pending:], p)
		j.pending += n
		j.Next += uint64(n)
		p = p[n:]
		if j.pending == j.blockSize {
			j.seal()
		}
	}
}
func (j *journal) recent(cutoff time.Time) (archiveState, uint64) {
	j.Lock()
	defer j.Unlock()
	t := cutoff.UnixMilli()
	i := sort.Search(j.count, func(i int) bool { return j.record(i).lastMillis >= t })
	if i < j.count {
		return j.archiveState, j.record(i).offset
	}
	if j.pending > 0 && j.lastMillis >= t {
		return j.archiveState, j.Next - uint64(j.pending)
	}
	return j.archiveState, j.Next
}

// Decode exactly one independent block into the shared bounded scratch.
// No separate decompressed history, and no copies of the entire ring.
func (j *journal) decode(rec blockRecord) error {
	start, n := int(rec.start), int(rec.size)
	first := min(n, len(j.arena)-start)
	a, b := j.arena[start:start+first], j.arena[:n-first]
	if n == int(rec.logicalLen) {
		copy(j.scratch, a)
		copy(j.scratch[first:], b)
		return nil
	}
	j.source = spanReader{a, b}
	var e error
	if j.decoder == nil {
		j.decoder, e = zlib.NewReader(&j.source)
	} else {
		e = j.decoder.(zlib.Resetter).Reset(&j.source, nil)
	}
	if e != nil {
		return e
	}
	if _, e = io.ReadFull(j.decoder, j.scratch[:rec.logicalLen]); e != nil {
		return e
	}
	// Force checksum validation (and reject unexpected extra output).
	var extra [1]byte
	if n, e := j.decoder.Read(extra[:]); n != 0 || e != io.EOF {
		return errors.New("invalid encoded block length/checksum")
	}
	return j.decoder.Close()
}
func (j *journal) read(id string, off uint64, b []byte) (int, error) {
	j.Lock()
	defer j.Unlock()
	if id != j.ID || off < j.Oldest || off > j.Next {
		return 0, errRange
	}
	n := int(min(uint64(len(b)), j.Next-off))
	done := 0
	for done < n {
		i := sort.Search(j.count, func(i int) bool { r := j.record(i); return r.offset+uint64(r.logicalLen) > off })
		if i == j.count {
			skip := int(off - (j.Next - uint64(j.pending)))
			done += copy(b[done:n], j.partial[skip:j.pending])
			break
		}
		rec := j.record(i)
		if e := j.decode(rec); e != nil {
			return done, e
		}
		skip := int(off - rec.offset)
		m := copy(b[done:n], j.scratch[skip:rec.logicalLen])
		off += uint64(m)
		done += m
	}
	return done, nil
}
func (j *journal) rangeOK(id string, off, n uint64) bool {
	j.Lock()
	defer j.Unlock()
	return id == j.ID && off >= j.Oldest && off <= j.Next && n <= j.Next-off
}

// Stream a range without copying a whole history. If overtaken, terminate:
// client checks length, never silently mixes an overwritten range.
func (j *journal) stream(w io.Writer, id string, off, n uint64) error {
	var b [workChunk]byte
	for n > 0 {
		want := int(min(n, uint64(len(b))))
		m, e := j.read(id, off, b[:want])
		if e != nil {
			return e
		}
		if m != want {
			return io.ErrUnexpectedEOF
		}
		wrote, e := w.Write(b[:m])
		if e != nil {
			return e
		}
		if wrote != m {
			return io.ErrShortWrite
		}
		off += uint64(m)
		n -= uint64(m)
	}
	return nil
}
