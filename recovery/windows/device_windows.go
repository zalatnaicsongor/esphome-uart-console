package main

import (
	"errors"
	"fmt"
	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/registry"
	"regexp"
	"strings"
	"unsafe"
)

var portsClass = windows.GUID{Data1: 0x4d36e978, Data2: 0xe325, Data3: 0x11ce, Data4: [8]byte{0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}}
var comName = regexp.MustCompile(`^COM[1-9][0-9]{0,3}$`)

// Match only a PRESENT device with the explicitly commissioned instance ID,
// not any device with the same VID/PID or a recycled COM number.
func portName(id string) (string, error) {
	devices, e := windows.SetupDiGetClassDevsEx(&portsClass, "", 0, windows.DIGCF_PRESENT, 0, "")
	if e != nil {
		return "", e
	}
	defer devices.Close()
	for i := 0; ; i++ {
		info, e := devices.EnumDeviceInfo(i)
		if errors.Is(e, windows.ERROR_NO_MORE_ITEMS) {
			return "", errors.New("selected USB bridge is not present")
		}
		if e != nil {
			return "", e
		}
		instance, e := devices.DeviceInstanceID(info)
		if e != nil || !strings.EqualFold(instance, id) {
			continue
		}
		h, e := devices.OpenDevRegKey(info, windows.DICS_FLAG_GLOBAL, 0, windows.DIREG_DEV, windows.KEY_QUERY_VALUE)
		if e != nil {
			return "", e
		}
		k := registry.Key(h)
		name, _, e := k.GetStringValue("PortName")
		k.Close()
		if e != nil {
			return "", e
		}
		if !comName.MatchString(name) {
			return "", errors.New("selected device has no valid COM port")
		}
		return name, nil
	}
}

type serial struct{ h windows.Handle }

func openBoard(id string) (port, error) {
	name, e := portName(id)
	if e != nil {
		return nil, e
	}
	path, e := windows.UTF16PtrFromString(`\\.\` + name)
	if e != nil {
		return nil, e
	}
	h, e := windows.CreateFile(path, windows.GENERIC_READ|windows.GENERIC_WRITE, 0, nil, windows.OPEN_EXISTING, 0, 0)
	if e != nil {
		return nil, fmt.Errorf("open %s: %w", name, e)
	}
	good := false
	defer func() {
		if !good {
			windows.CloseHandle(h)
		}
	}()
	// No DTR/RTS toggling sequence; DTR=on signals a USB session, RTS=off.
	var d windows.DCB
	d.DCBlength = uint32(unsafe.Sizeof(d))
	if e = windows.GetCommState(h, &d); e != nil {
		return nil, e
	}
	d.BaudRate = 115200
	d.Flags = 1 | (1 << 4)
	d.ByteSize = 8
	d.Parity = 0
	d.StopBits = 0
	if d.XonChar == d.XoffChar {
		d.XonChar = 0x11
		d.XoffChar = 0x13
	}
	if e = windows.SetCommState(h, &d); e != nil {
		return nil, e
	}
	t := windows.CommTimeouts{ReadIntervalTimeout: ^uint32(0), ReadTotalTimeoutMultiplier: ^uint32(0), ReadTotalTimeoutConstant: 25, WriteTotalTimeoutConstant: 500}
	if e = windows.SetCommTimeouts(h, &t); e != nil {
		return nil, e
	}
	if again, e := portName(id); e != nil || again != name {
		return nil, errors.New("device changed during open")
	}
	good = true
	return &serial{h}, nil
}
func (s *serial) Read(p []byte) (int, error) {
	var n uint32
	e := windows.ReadFile(s.h, p, &n, nil)
	return int(n), e
}
func (s *serial) Write(p []byte) (int, error) {
	var n uint32
	e := windows.WriteFile(s.h, p, &n, nil)
	return int(n), e
}
func (s *serial) Close() error { return windows.CloseHandle(s.h) }
