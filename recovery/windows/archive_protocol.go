package main

import (
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"net"
	"strconv"
	"strings"
)

// A fixed-size range request; SSH_ORIGINAL_COMMAND is never evaluated by a shell.
func request(mode string) ([]byte, error) {
	op, ok := map[string]byte{"attach": 'A', "history": 'H', "status": 'S'}[mode]
	if ok {
		return []byte{op}, nil
	}
	p := strings.Fields(mode)
	if len(p) != 4 || p[0] != "read" || len(p[1]) != 32 {
		return nil, errors.New("allowed: attach | history | status | read STREAM OFFSET COUNT")
	}
	if _, e := hex.DecodeString(p[1]); e != nil {
		return nil, e
	}
	off, e := strconv.ParseUint(p[2], 10, 64)
	if e != nil {
		return nil, e
	}
	n, e := strconv.ParseUint(p[3], 10, 32)
	if e != nil || n == 0 || n > maxChunk {
		return nil, errors.New("bad count")
	}
	a := make([]byte, 45)
	a[0] = 'R'
	copy(a[1:], p[1])
	binary.BigEndian.PutUint64(a[33:], off)
	binary.BigEndian.PutUint32(a[41:], uint32(n))
	return a, nil
}
func (j *journal) reply(c net.Conn) {
	var q [44]byte
	if _, e := io.ReadFull(c, q[:]); e != nil {
		return
	}
	id := string(q[:32])
	off := binary.BigEndian.Uint64(q[32:])
	n := uint64(binary.BigEndian.Uint32(q[40:]))
	if n == 0 || n > maxChunk || !j.rangeOK(id, off, n) {
		c.Write([]byte{4})
		return
	}
	if _, e := c.Write([]byte{0}); e == nil {
		j.stream(c, id, off, n)
	}
}
