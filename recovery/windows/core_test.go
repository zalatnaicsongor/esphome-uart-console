package main

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"net"
	"strings"
	"testing"
	"time"
)

func eventually(t *testing.T, ok func() bool) {
	t.Helper()
	until := time.Now().Add(time.Second * 3)
	for time.Now().Before(until) {
		if ok() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatal("timed out")
}
func local(r *relay) net.Conn { c, s := net.Pipe(); go r.serveOne(s); return c }
func call(r *relay, mode string) (string, error) {
	c := local(r)
	defer c.Close()
	var out bytes.Buffer
	e := client(c, mode, strings.NewReader(""), &out)
	return out.String(), e
}
func attachTest(t *testing.T, r *relay, cmd byte) net.Conn {
	t.Helper()
	c := local(r)
	c.SetDeadline(time.Now().Add(4 * time.Second))
	c.Write([]byte{cmd})
	b := [1]byte{}
	if n, e := io.ReadFull(c, b[:]); n != 1 || e != nil || b[0] != 0 {
		t.Fatal(b, n, e)
	}
	return c
}
func expect(t *testing.T, r io.Reader, b []byte) {
	t.Helper()
	p := make([]byte, len(b))
	if _, e := io.ReadFull(r, p); e != nil || !bytes.Equal(p, b) {
		t.Fatalf("expected %x actual %x err %v", b, p, e)
	}
}
func board(t *testing.T, r *relay) (net.Conn, func()) {
	t.Helper()
	p, dev := net.Pipe()
	dev.SetDeadline(time.Now().Add(5 * time.Second))
	done := make(chan struct{})
	go func() { defer close(done); r.board(context.Background(), p) }()
	eventually(t, func() bool { return strings.Contains(string(r.status()), `"USBPresent":true`) })
	return dev, func() {
		dev.Close()
		select {
		case <-done:
		case <-time.After(time.Second * 2):
			t.Fatal("board did not close")
		}
	}
}
func TestRoundtripRecover(t *testing.T) {
	r := newRelay(1 << 20)
	d, unplug := board(t, r)
	boot := []byte("\x1b[32mboot\r\n\x1b[0m\x00\xff")
	d.Write(boot)
	eventually(t, func() bool { return r.archive.state().Next == uint64(len(boot)) })
	if h, e := call(r, "history"); e != nil || h != string(boot) {
		t.Fatal(h, e)
	}
	c := attachTest(t, r, 'A')
	expect(t, c, boot)
	if _, e := call(r, "attach"); e == nil {
		t.Fatal("allowed second writer")
	}
	raw := []byte{0, 255, 27, 91, 65, 13, 3, 17, 19, 4}
	go c.Write(raw)
	expect(t, d, raw)
	go d.Write(raw)
	expect(t, c, raw)
	unplug()
	if _, e := c.Write([]byte("STALE")); e == nil {
		t.Fatal("unplug did not revoke writer")
	}
	c.Close()
	if _, e := call(r, "attach"); e == nil {
		t.Fatal("writable while offline")
	}
	if h, e := call(r, "history"); e != nil || h != string(boot)+string(raw) {
		t.Fatal(h, e)
	}
	eventually(t, func() bool { return strings.Contains(string(r.status()), `"WriterPresent":false`) })
	d, unplug = board(t, r)
	defer unplug()
	c = attachTest(t, r, 'A')
	defer c.Close()

	go c.Write([]byte("NEW"))
	expect(t, d, []byte("NEW"))
}
func TestSlowClientNoCaptureLoss(t *testing.T) {
	r := newRelay(1 << 20)
	d, unplug := board(t, r)
	defer unplug()
	c := attachTest(t, r, 'A')
	defer c.Close()
	block := bytes.Repeat([]byte{42}, 4096)
	for i := 0; i < 130; i++ {
		if _, e := d.Write(block); e != nil {
			t.Fatal(e)
		}
	}
	eventually(t, func() bool { return strings.Contains(string(r.status()), `"WriterPresent":false`) })
	eventually(t, func() bool { return r.archive.state().Next == 130*4096 })
	a := r.archive.state()
	got := make([]byte, a.Next-a.Oldest)
	n, e := r.archive.read(a.ID, a.Oldest, got)
	if e != nil || n != len(got) || !bytes.Equal(got, bytes.Repeat([]byte{42}, len(got))) || a.Next != 130*4096 || a.Oldest != 0 {
		t.Fatal("lost capture")
	}
}
func TestServerEntryPoint(t *testing.T) {
	r := newRelay(1 << 20)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	l, e := net.Listen("tcp4", "127.0.0.1:0")
	if e != nil {
		t.Fatal(e)
	}
	done := make(chan error, 1)
	go func() { done <- r.serve(ctx, l) }()
	c, e := net.Dial("tcp", l.Addr().String())
	if e != nil {
		t.Fatal(e)
	}
	var out bytes.Buffer
	if e := client(c, "status", nil, &out); e != nil || !strings.Contains(out.String(), `"USBPresent":false`) {
		t.Fatal(e, out.String())
	}
	c.Close()
	cancel()
	if e := <-done; e != nil {
		t.Fatal(e)
	}
}
func TestAttachClientEntryPoint(t *testing.T) {
	r := newRelay(1 << 20)
	d, unplug := board(t, r)
	defer unplug()
	c := local(r)
	defer c.Close()
	in, send := io.Pipe()
	defer send.Close()
	outR, outW := io.Pipe()
	defer outR.Close()
	done := make(chan error, 1)
	go func() { done <- client(c, "attach", in, outW) }()
	eventually(t, func() bool { return strings.Contains(string(r.status()), `"WriterPresent":true`) })
	go func() { d.Write([]byte("rx\x1b[34m")) }()
	expect(t, outR, []byte("rx\x1b[34m"))
	go send.Write([]byte("\x03\r\x00"))
	expect(t, d, []byte("\x03\r\x00"))
	send.Close()
	select {
	case e := <-done:
		if e != nil {
			t.Fatal(e)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("client did not hang up")
	}
}

func TestRecentAttachSeam(t *testing.T) {
	r := newRelay(1 << 20)
	now := time.Now()
	r.archive.appendAt([]byte("old"), now.Add(-11*time.Minute).UnixMilli())
	r.archive.appendAt([]byte("recent"), now.Add(-time.Minute).UnixMilli())
	d, unplug := board(t, r)
	defer unplug()
	c := attachTest(t, r, 'A')
	defer c.Close()
	d.Write([]byte("-live"))
	eventually(t, func() bool { return r.archive.state().Next == 14 })
	go c.Write([]byte("KEY"))
	d.SetReadDeadline(time.Now().Add(25 * time.Millisecond))
	if n, e := d.Read(make([]byte, 3)); e == nil || n != 0 {
		t.Fatal("input forwarded before replay", n, e)
	}
	d.SetReadDeadline(time.Now().Add(3 * time.Second))
	expect(t, c, []byte("recent-live"))
	expect(t, d, []byte("KEY"))
}
func TestIdleAttachStartsLive(t *testing.T) {
	r := newRelay(1 << 20)
	r.archive.appendAt([]byte("old"), time.Now().Add(-11*time.Minute).UnixMilli())
	d, unplug := board(t, r)
	defer unplug()
	c := attachTest(t, r, 'A')
	defer c.Close()
	go d.Write([]byte("NEW"))
	expect(t, c, []byte("NEW"))
}

func TestTerminalDrainAndPartialWriteResume(t *testing.T) {
	r := newRelay(1 << 20)
	d, unplug := board(t, r)
	defer unplug()
	payload := bytes.Repeat([]byte("boot\r\n"), workChunk/3+10)
	r.archive.append(payload)
	c := attachTest(t, r, 'A')
	seen := workChunk + 7
	expect(t, c, payload[:seen])
	c.Close()
	eventually(t, func() bool { return strings.Contains(string(r.status()), `"WriterPresent":false`) })
	if c := terminalOffset(r); c != uint64(seen) {
		t.Fatal("cursor must count actual partial write", c, seen)
	}
	c = attachTest(t, r, 'A')
	expect(t, c, payload[seen:])
	c.Close()
	eventually(t, func() bool { return strings.Contains(string(r.status()), `"WriterPresent":false`) })
	// Archive still contains all bytes, and reading it cannot change the cursor.
	a := r.archive.state()
	got, e := call(r, fmt.Sprintf("read %s 0 %d", a.ID, len(payload)))
	if e != nil || got != string(payload) || terminalOffset(r) != uint64(len(payload)) {
		t.Fatal(e, terminalOffset(r))
	}
	c = attachTest(t, r, 'A')
	defer c.Close()
	go d.Write([]byte("live"))
	expect(t, c, []byte("live"))
}

func terminalOffset(r *relay) uint64 { r.mu.Lock(); defer r.mu.Unlock(); return r.terminalCursor }
