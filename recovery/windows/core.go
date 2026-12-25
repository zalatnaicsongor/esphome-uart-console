package main

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"sync"
	"time"
)

type port interface{ io.ReadWriteCloser }
type device struct {
	port
	failed bool
}
type session struct {
	net.Conn
	wake, stop chan struct{}
	closed     bool
}
type relay struct {
	mu                      sync.Mutex
	archive                 *journal
	dev                     *device
	client                  *session
	generation, writerDrops uint64
	terminalCursor          uint64
	state, lastWriterEnd    string
}

func newRelay(n int) *relay { return &relay{archive: newJournal(n), state: "waiting for USB"} }
func (r *relay) status() []byte {
	r.mu.Lock()
	defer r.mu.Unlock()
	archive := r.archive.state()
	lost := max(r.terminalCursor, archive.Oldest) - r.terminalCursor
	b, _ := json.Marshal(struct {
		State                               string `json:"state"`
		USBPresent, WriterPresent           bool
		Generation, RXBytes, WriterDrops    uint64
		TerminalCursor, TerminalOverwritten uint64
		LastWriterEnd                       string
		Archive                             archiveState
	}{
		State: r.state, USBPresent: r.dev != nil, WriterPresent: r.client != nil,
		Generation: r.generation, RXBytes: archive.Next, WriterDrops: r.writerDrops,
		LastWriterEnd: r.lastWriterEnd, Archive: archive,
		TerminalCursor: r.terminalCursor, TerminalOverwritten: lost,
	})
	return append(b, '\n')
}
func (r *relay) detach(s *session, reason string) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.client == s {
		r.dropLocked(reason)
	}
}
func (r *relay) dropLocked(reason string) {
	if s := r.client; s != nil && !s.closed {
		s.closed = true
		r.writerDrops++
		r.lastWriterEnd = reason
		close(s.stop)
		s.Close()
	}
}

// Keep ownership reserved during a closing writer's final pipe write.
func (r *relay) finish(s *session) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.client == s {
		r.client = nil
	}
}
func (r *relay) advanceTerminal(s *session, off uint64) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.client == s {
		r.terminalCursor = max(r.terminalCursor, off)
	}
}
func (r *relay) publish(d *device, p []byte) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if d != r.dev {
		return
	}
	r.archive.append(p)
	if s := r.client; s != nil {
		select {
		case s.wake <- struct{}{}:
		default:
		}
	}
}
func (r *relay) attach(c net.Conn) (*session, *device, archiveState, uint64, byte) {
	r.mu.Lock()
	defer r.mu.Unlock()
	a, off := r.archive.recent(time.Now().Add(-recentWindow))
	if r.dev == nil || r.dev.failed {
		return nil, nil, a, 0, 2
	}
	if r.client != nil {
		return nil, nil, a, 0, 1
	}
	s := &session{Conn: c, wake: make(chan struct{}, 1), stop: make(chan struct{})}
	r.client = s
	return s, r.dev, a, max(off, r.terminalCursor), 0
}

// A session owns only its original COM generation. Never retry a failed or
// partial serial write; never hand stale input to a newly attached bridge.
func (r *relay) input(s *session, d *device, p []byte) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	if s != r.client || s.closed || d != r.dev || d.failed {
		return false
	}
	n, e := d.Write(p)
	if e != nil || n != len(p) {
		d.failed = true
		r.dropLocked("USB write failed or incomplete; input not retried")
		return false
	}
	return true
}
func (r *relay) board(ctx context.Context, p port) {
	d := &device{port: p}
	r.mu.Lock()
	r.dev = d
	r.generation++
	r.state = "connected"
	r.mu.Unlock()
	defer func() {
		r.mu.Lock()
		r.dev = nil
		r.dropLocked("USB disconnected")
		r.state = "waiting for USB"
		p.Close()
		r.mu.Unlock()
	}()
	b := make([]byte, 4096)
	for ctx.Err() == nil {
		n, e := p.Read(b)
		if n > 0 {
			r.publish(d, b[:n])
		}
		if e != nil {
			return
		}
		r.mu.Lock()
		failed := d.failed
		r.mu.Unlock()
		if failed {
			return
		}
	}
}
func (r *relay) capture(ctx context.Context, open func() (port, error)) {
	for ctx.Err() == nil {
		p, e := open()
		if e == nil {
			r.board(ctx, p)
		} else {
			r.mu.Lock()
			r.state = e.Error()
			r.mu.Unlock()
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(time.Second):
		}
	}
}

// Each session owns a fixed work buffer; the sole retained source is the RAM
// journal. No per-session history copies or increasingly large output queues.
func (r *relay) output(s *session, id string, off, catchupEnd uint64, ready chan struct{}) string {
	var b [workChunk]byte
	for {
		if ready != nil && off >= catchupEnd {
			close(ready)
			ready = nil
		}

		select {
		case <-s.stop:
			return "session closed"
		default:
		}
		n, e := r.archive.read(id, off, b[:])
		if e != nil {
			return fmt.Sprintf("writer fell behind retained journal at offset %d", off)
		}
		if n == 0 {
			select {
			case <-s.stop:
				return "session closed"
			case <-s.wake:
				continue
			}
		}
		s.SetWriteDeadline(time.Now().Add(2 * time.Second))
		m, e := s.Write(b[:n])
		off += uint64(m)
		if m > 0 {
			r.advanceTerminal(s, off)
		}
		if e != nil || m != n {
			return fmt.Sprintf("live output stalled at offset %d; drain retained journal to recover", off)
		}
	}
}
func (r *relay) serveOne(c net.Conn) {
	defer c.Close()
	c.SetDeadline(time.Now().Add(5 * time.Second))
	var cmd [1]byte
	if _, e := io.ReadFull(c, cmd[:]); e != nil {
		return
	}
	switch cmd[0] {
	case 'S':
		if _, e := c.Write([]byte{0}); e == nil {
			c.Write(r.status())
		}
		return
	case 'R':
		r.archive.reply(c)
		return
	case 'H':
		a, recent := r.archive.recent(time.Now().Add(-recentWindow))
		off := max(recent, a.Next-min(a.Next, 256<<10))
		n := a.Next - off
		var header [9]byte
		binary.BigEndian.PutUint64(header[1:], n)
		if _, e := c.Write(header[:]); e == nil {
			r.archive.stream(c, a.ID, off, n)
		}
		return
	case 'A':
	default:
		c.Write([]byte{3})
		return
	}
	s, d, a, off, ack := r.attach(c)
	if ack != 0 {
		c.Write([]byte{ack})
		return
	}
	if _, e := c.Write([]byte{0}); e != nil {
		r.detach(s, "client disconnected")
		r.finish(s)
		return
	}
	c.SetDeadline(time.Time{})
	done := make(chan struct{})
	ready := make(chan struct{})
	go func() { defer close(done); r.detach(s, r.output(s, a.ID, off, a.Next, ready)) }()
	defer func() { r.detach(s, "client disconnected"); <-done; r.finish(s) }()
	b := make([]byte, 1024)
	for {
		n, e := c.Read(b)
		if n > 0 {
			select {
			case <-ready:
			case <-s.stop:
				return
			}
			if !r.input(s, d, b[:n]) {
				return
			}
		}
		if e != nil {
			return
		}
	}
}
func (r *relay) serve(ctx context.Context, l net.Listener) error {
	done := make(chan struct{})
	defer close(done)
	go func() {
		select {
		case <-ctx.Done():
			l.Close()
		case <-done:
		}
	}()
	limit := make(chan struct{}, maxClients)
	for {
		c, e := l.Accept()
		if e != nil {
			if ctx.Err() != nil {
				return nil
			}
			return e
		}
		select {
		case limit <- struct{}{}:
			go func() { defer func() { <-limit }(); r.serveOne(c) }()
		default:
			c.Close()
		}
	}
}

// No parsing or wrapping terminal bytes, except the private local pipe handshake.
func client(c net.Conn, mode string, in io.Reader, out io.Writer) error {
	frame, e := request(mode)
	if e != nil {
		return e
	}
	op := frame[0]
	if _, e := c.Write(frame); e != nil {
		return e
	}
	var a [1]byte
	if _, e := io.ReadFull(c, a[:]); e != nil {
		return e
	}
	switch a[0] {
	case 0:
	case 1:
		return errors.New("a console writer is already attached")
	case 2:
		return errors.New("USB bridge is offline; status and history are still available")
	case 4:
		return errRange
	default:
		return fmt.Errorf("local service rejected request (%d)", a[0])
	}
	if op == 'R' {
		_, e = io.CopyN(out, c, int64(binary.BigEndian.Uint32(frame[41:])))
		return e
	}
	if op == 'H' {
		var h [8]byte
		if _, e = io.ReadFull(c, h[:]); e != nil {
			return e
		}
		_, e = io.CopyN(out, c, int64(binary.BigEndian.Uint64(h[:])))
		return e
	}
	if op == 'A' {
		done := make(chan struct{})
		go func() { io.Copy(c, in); close(done); c.Close() }()
		_, e = io.Copy(out, c)
		select {
		case <-done:
			if e == nil || errors.Is(e, net.ErrClosed) || errors.Is(e, io.ErrClosedPipe) {
				return nil
			}
		default:
			if e == nil {
				e = errors.New("console closed; inspect status and drain retained journal")
			}
		}
		return e
	}
	_, e = io.Copy(out, c)
	return e
}
