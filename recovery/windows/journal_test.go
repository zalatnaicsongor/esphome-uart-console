package main

import (
	"bytes"
	"fmt"
	"io"
	"math/rand"
	"testing"
	"time"
	"unsafe"
)

func assertRetained(t *testing.T, j *journal, all []byte) {
	t.Helper()
	a := j.state()
	if a.Next != uint64(len(all)) || a.Oldest > a.Next || j.used > len(j.arena) || j.count > len(j.index) {
		t.Fatal(a)
	}
	got := make([]byte, int(a.Next-a.Oldest))
	n, e := j.read(a.ID, a.Oldest, got)
	if e != nil || n != len(got) || !bytes.Equal(got, all[a.Oldest:]) {
		t.Fatal("retained byte mismatch", a, n, e)
	}
	if a.Oldest > 0 {
		if _, e = j.read(a.ID, a.Oldest-1, []byte{0}); e == nil {
			t.Fatal("overwritten range accepted")
		}
	}
}
func TestRingWrap(t *testing.T) {
	// Awkward arena sizes force wraps in compressed and raw representations.
	for cap := 67; cap < 100; cap++ {
		j := newJournalLayout(64, cap*4, 7)
		var all []byte
		rng := rand.New(rand.NewSource(int64(cap)))
		for i := 0; i < 100; i++ {
			b := bytes.Repeat([]byte{byte(i)}, i%97)
			if i%3 == 0 {
				rng.Read(b)
			}
			all = append(all, b...)
			j.append(b)
			assertRetained(t, j, all)
		}
	}
}
func TestJournalRestartAndRangeDrain(t *testing.T) {
	j := newJournalLayout(8, 24, 3)
	j.append([]byte("abcdefghijklmnopqrstuvwxyz01234567"))
	a := j.state()
	if a.Oldest != 8 || a.Next != 34 {
		t.Fatal(a)
	}
	r := newRelay(1 << 20)
	r.archive = j
	got, e := call(r, fmt.Sprintf("read %s 12 4", a.ID))
	if e != nil || got != "mnop" {
		t.Fatal(got, e)
	}
	if _, e = call(r, fmt.Sprintf("read %s 0 1", a.ID)); e == nil {
		t.Fatal("old data silently accepted")
	}
	if _, e = call(r, "read anything & whoami ; dir"); e == nil {
		t.Fatal("unrecognized command")
	}
	r.archive = newJournal(1 << 20)
	if s := r.archive.state(); s.ID == a.ID || s.Next != 0 || s.Oldest != 0 {
		t.Fatal(s)
	}
	if _, e = call(r, fmt.Sprintf("read %s 12 4", a.ID)); e == nil {
		t.Fatal("old stream accepted after restart")
	}
}
func TestCapAndCompression(t *testing.T) {
	const budget = 32 << 20
	if unsafe.Sizeof(blockRecord{}) != recordBytes {
		t.Fatal("index footprint changed")
	}
	j := newJournal(budget - memoryReserve)
	chunk := bytes.Repeat([]byte{3}, maxChunk)
	for i := 0; i < 40; i++ {
		j.append(chunk)
	}
	a := j.state()
	t.Logf("synthetic 40 MiB repetitive sample: retained %d bytes in %d stored bytes (%d blocks)", a.Next-a.Oldest, a.StoredBytes, a.Blocks)
	if a.Next != 40<<20 || a.Oldest != 0 || a.StoredBytes >= 1<<20 {
		t.Fatal(a)
	}
	if len(j.arena)+len(j.index)*recordBytes+len(j.partial)+len(j.scratch)+maxClients*workChunk+maxClients*(4096+8192)+8192 > budget {
		t.Fatal("serial-buffer budget exceeded")
	}
	var out bytes.Buffer
	if e := j.stream(&out, a.ID, 123, uint64(maxChunk)); e != nil || !bytes.Equal(out.Bytes(), chunk) {
		t.Fatal(e)
	}
}
func TestRawFallbackAndMetadataCap(t *testing.T) {
	j := newJournalLayout(sealSize, 3*sealSize+17, 4)
	rng := rand.New(rand.NewSource(2))
	var all []byte
	for i := 0; i < 18; i++ {
		b := make([]byte, sealSize)
		if i%2 == 0 {
			rng.Read(b)
		}
		j.append(b)
		all = append(all, b...)
		assertRetained(t, j, all)
		if i%2 == 0 && int(j.index[(j.head+j.count-1)%len(j.index)].size) != sealSize {
			t.Fatal("random block should use raw fallback")
		}
	}
	// Highly compressible output hits the *record cap* even with free arena.
	j = newJournalLayout(sealSize, 10*sealSize, 3)
	for i := 0; i < 9; i++ {
		j.append(make([]byte, sealSize))
	}
	a := j.state()
	if a.Blocks != 3 || a.Oldest != 6*sealSize || a.Next != 9*sealSize {
		t.Fatal(a)
	}
}
func TestMixedMidChunkReads(t *testing.T) {
	j := newJournalLayout(sealSize, 5*sealSize+13, 11)
	rng := rand.New(rand.NewSource(3))
	var all []byte
	for i := 0; i < 25; i++ {
		b := bytes.Repeat([]byte{byte(i)}, sealSize+11)
		if i%3 == 0 {
			rng.Read(b)
		}
		j.append(b)
		all = append(all, b...)
	}
	a := j.state()
	for i := 0; i < 200; i++ {
		off := a.Oldest + uint64(rng.Int63n(int64(a.Next-a.Oldest)))
		n := min(100000, int(a.Next-off))
		got := make([]byte, n)
		m, e := j.read(a.ID, off, got)
		if e != nil || m != n || !bytes.Equal(got, all[off:off+uint64(n)]) {
			t.Fatal(off, n, e)
		}
	}
}

type overtakeWriter struct {
	j      *journal
	called int
}

func (w *overtakeWriter) Write(p []byte) (int, error) {
	w.called++
	if w.called == 1 {
		w.j.append(make([]byte, 2*workChunk))
	}
	return len(p), nil
}
func TestOvertakenWhileDraining(t *testing.T) {
	j := newJournalLayout(workChunk, 4*workChunk, 2)
	j.append(make([]byte, 2*workChunk))
	a := j.state()
	w := &overtakeWriter{j: j}
	if err := j.stream(w, a.ID, a.Oldest, uint64(2*workChunk)); err == nil || w.called != 1 {
		t.Fatal("silently mixed overwritten bytes into range")
	}
}
func BenchmarkCompression(b *testing.B) {
	for _, random := range []bool{false, true} {
		name := "boot-text"
		if random {
			name = "incompressible"
		}
		b.Run(name, func(b *testing.B) {
			j := newJournal(31 << 20)
			p := bytes.Repeat([]byte("net: link up, booting device\r\n"), sealSize/29+1)[:sealSize]
			if random {
				rand.New(rand.NewSource(1)).Read(p)
			}
			b.SetBytes(int64(len(p)))
			b.ReportAllocs()
			b.ResetTimer()
			for i := 0; i < b.N; i++ {
				j.append(p)
			}
		})
	}
}
func BenchmarkDrain(b *testing.B) {
	j := newJournal(31 << 20)
	p := bytes.Repeat([]byte("boot"), maxChunk/4)
	j.append(p)
	a := j.state()
	b.SetBytes(maxChunk)
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if e := j.stream(io.Discard, a.ID, 0, maxChunk); e != nil {
			b.Fatal(e)
		}
	}
}

func TestTimestampRotationAndCutoff(t *testing.T) {
	now := time.Now().Truncate(time.Millisecond)
	j := newJournalLayout(sealSize, 5*sealSize, 16)
	j.appendAt([]byte("ancient"), now.Add(-11*time.Minute).UnixMilli())
	j.appendAt([]byte("near"), now.Add(-10*time.Minute-2*time.Second).UnixMilli())
	// This is the same <=5s block, so include boundary approximation.
	j.appendAt([]byte("cut"), now.Add(-10*time.Minute+time.Second).UnixMilli())
	j.appendAt([]byte("recent"), now.Add(-time.Minute).UnixMilli())
	// Last partial is readable even though not compressed yet.
	a, off := j.recent(now.Add(-recentWindow))
	if off != 7 || a.Next != 20 {
		t.Fatal(a, off)
	}
	got := make([]byte, int(a.Next-off))
	n, e := j.read(a.ID, off, got)
	if e != nil || n != 13 || string(got) != "nearcutrecent" {
		t.Fatal(n, e, string(got))
	}
	if j.count != 2 || j.pending != 6 {
		t.Fatal(j.count, j.pending)
	}
	a, off = j.recent(now.Add(-30 * time.Second))
	if off != a.Next {
		t.Fatal("idle replay should be empty", off)
	}
	// Backwards clock adjustment preserves ordered metadata.
	j.appendAt([]byte("X"), now.Add(-2*time.Minute).UnixMilli())
	a, off = j.recent(now.Add(-61 * time.Second))
	if off != 14 || a.Next != 21 {
		t.Fatal(off, a)
	}
}
