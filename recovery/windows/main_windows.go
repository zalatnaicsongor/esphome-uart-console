package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/netip"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/Microsoft/go-winio"
	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/svc"
)

const serviceName = "W1700KUart"
const pipeName = `\\.\pipe\W1700K-UART-v1`

type settings struct {
	InstanceID  string
	OperatorSID string
	MemoryMiB   int
	JumpIPv4    string
}

func loadSettings() (settings, error) {
	var s settings
	exe, e := os.Executable()
	if e != nil {
		return s, e
	}
	raw, e := os.ReadFile(filepath.Join(filepath.Dir(exe), "relay.json"))
	if e != nil {
		return s, e
	}
	if e = json.Unmarshal(raw, &s); e != nil {
		return s, e
	}
	sid, e := windows.StringToSid(s.OperatorSID)
	if e != nil || sid.String() != s.OperatorSID || !strings.HasPrefix(s.OperatorSID, "S-1-5-21-") {
		return s, errors.New("invalid operator account SID")
	}
	if !strings.HasPrefix(strings.ToUpper(s.InstanceID), `USB\`) || s.MemoryMiB < 2 || s.MemoryMiB > maxBudgetMiB {
		return s, errors.New("invalid USB instance ID or history size")
	}
	ip, e := netip.ParseAddr(s.JumpIPv4)
	if e != nil || !ip.Is4() || !ip.IsPrivate() {
		return s, errors.New("invalid private jump IPv4")
	}
	return s, nil
}

type service struct{ s settings }

func (v service) Execute(_ []string, ctl <-chan svc.ChangeRequest, changes chan<- svc.Status) (bool, uint32) {
	changes <- svc.Status{State: svc.StartPending}
	// Data/read-attributes/synchronize, not GENERIC_WRITE (= also create pipe instance).
	sddl := "O:LSD:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)(A;;0x0012008b;;;" + v.s.OperatorSID + ")"
	l, e := winio.ListenPipe(pipeName, &winio.PipeConfig{SecurityDescriptor: sddl, InputBufferSize: 4096, OutputBufferSize: 8192})
	if e != nil {
		return true, 2
	}
	defer l.Close()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	r := newRelay((v.s.MemoryMiB << 20) - memoryReserve)
	captureDone := make(chan struct{})
	serveDone := make(chan error, 1)
	go func() {
		defer close(captureDone)
		r.capture(ctx, func() (port, error) { return openBoard(v.s.InstanceID) })
	}()
	go func() { serveDone <- r.serve(ctx, l) }()
	running := svc.Status{State: svc.Running, Accepts: svc.AcceptStop | svc.AcceptShutdown}
	changes <- running
loop:
	for {
		select {
		case e := <-serveDone:
			if e != nil {
				return true, 3
			}
			break loop
		case req := <-ctl:
			switch req.Cmd {
			case svc.Interrogate:
				changes <- running
			case svc.Stop, svc.Shutdown:
				break loop
			}
		}
	}
	changes <- svc.Status{State: svc.StopPending}
	cancel()
	<-captureDone
	return false, 0
}
func run() error {
	if len(os.Args) < 2 {
		return errors.New("usage: uart-relay service | ssh | attach | history | status")
	}
	cmd := strings.Join(os.Args[1:], " ")
	if cmd == "service" {
		s, e := loadSettings()
		if e != nil {
			return e
		}
		return svc.Run(serviceName, service{s})
	}
	if cmd == "ssh" {
		cfg, e := loadSettings()
		if e != nil {
			return e
		}
		fields := strings.Fields(os.Getenv("SSH_CONNECTION"))
		if len(fields) != 4 || fields[0] != cfg.JumpIPv4 {
			return errors.New("console is restricted to the configured private IPv4 SSH gateway")
		}
		cmd = os.Getenv("SSH_ORIGINAL_COMMAND")
	}
	if _, e := request(cmd); e != nil {
		return e
	}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	// Anonymous impersonation; server cannot impersonate the invoking SSH user.
	const access = windows.GENERIC_READ | windows.FILE_WRITE_DATA
	c, e := winio.DialPipeAccess(ctx, pipeName, access)
	if e != nil {
		return fmt.Errorf("local recovery service: %w", e)
	}
	defer c.Close()
	// A different unprivileged process must not impersonate a stopped service.
	handle, ok := c.(interface{ Fd() uintptr })
	if !ok {
		return errors.New("cannot establish local service identity")
	}
	desc, e := windows.GetSecurityInfo(windows.Handle(handle.Fd()), windows.SE_KERNEL_OBJECT, windows.OWNER_SECURITY_INFORMATION)
	if e != nil {
		desc, e = windows.GetSecurityInfo(windows.Handle(handle.Fd()), windows.SE_FILE_OBJECT, windows.OWNER_SECURITY_INFORMATION)
	}
	if e != nil {
		return e
	}
	owner, _, e := desc.Owner()
	if e != nil || owner.String() != "S-1-5-19" {
		return errors.New("local pipe is not owned by LocalService")
	}
	return client(c, cmd, os.Stdin, os.Stdout)
}
func main() {
	if e := run(); e != nil {
		fmt.Fprintln(os.Stderr, e)
		os.Exit(1)
	}
}
