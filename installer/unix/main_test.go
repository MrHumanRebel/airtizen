package main

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"math/rand"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"
)

const good = "app_id[Test123456.App] installing[9]\ninstalling[60]\ninstalling[100]\ninstall completed\nspend time for wascmd is [3]ms\n"

// fakeTV answers like a TV on 127.0.0.x.
type fakeTV struct {
	ip, api, reply, folder  string
	noSdb, plain, holdsOpen bool // plain: no capability service, as on old TVs
	dropFirst, silentFirst  int
	delay                   time.Duration
	stored                  []byte
	command                 string
	cleaned                 bool
	lock                    sync.Mutex
}

func (f *fakeTV) start(t testing.TB) *fakeTV {
	if f.reply == "" {
		f.reply = good
	}
	if f.folder == "" {
		f.folder = "/home/owner/share/tmp/sdk_tools"
	}
	serve := func(port string, handle func(net.Conn)) {
		l, err := net.Listen("tcp4", f.ip+":"+port)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { l.Close() })
		go func() {
			for {
				c, err := l.Accept()
				if err != nil {
					return
				}
				go func() { defer c.Close(); handle(c) }()
			}
		}()
	}
	if !f.noSdb {
		serve(sdbPort, f.debug)
	}
	if f.api != "" {
		serve(apiPort, func(c net.Conn) {
			if n, _ := c.Read(make([]byte, 4096)); n == 0 {
				return
			}
			if f.once(&f.silentFirst) {
				return
			}
			fmt.Fprintf(c, "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: %d\r\n\r\n%s", len(f.api), f.api)
		})
	}
	return f
}

// once counts down the times something goes wrong.
func (f *fakeTV) once(left *int) bool {
	f.lock.Lock()
	defer f.lock.Unlock()
	*left--
	return *left >= 0
}

func (f *fakeTV) debug(c net.Conn) {
	s := &sdb{c: c, patience: time.Minute}
	var sync []byte
	service, mine := "", uint32(100)
	for {
		m, err := s.receive()
		if err != nil {
			return
		}
		switch {
		case m.command == cnxn:
			if f.once(&f.dropFirst) {
				return
			}
			s.send(cnxn, 0x01000000, 4096, []byte("device::Fake::0"))
		case m.command == opn:
			service = strings.TrimRight(string(m.data), "\x00")
			mine++
			if service == "capability:" && f.plain {
				s.send(clse, 0, m.arg0, nil)
				continue
			}
			s.send(okay, mine, m.arg0, nil)
			if service == "capability:" {
				text := "secure_protocol:disabled\nsdk_toolpath:" + f.folder + "\n"
				s.send(wrte, mine, m.arg0, append(binary.LittleEndian.AppendUint16(nil, uint16(len(text))), text...))
				s.send(clse, mine, m.arg0, nil)
			}
			if strings.HasPrefix(service, "shell:0 vd_appinstall ") {
				f.command = service
				for line := range strings.Lines(f.reply) {
					time.Sleep(f.delay)
					s.send(wrte, mine, m.arg0, []byte(line))
				}
				if !f.holdsOpen {
					s.send(clse, mine, m.arg0, nil)
				}
			}
			if service == "shell:0 rmfile" {
				f.cleaned = true
				s.send(clse, mine, m.arg0, nil)
			}
		case m.command == wrte && service == "sync:":
			s.send(okay, mine, m.arg0, nil)
			sync = append(sync, m.data...)
			if len(sync) < 8 || string(sync[len(sync)-8:len(sync)-4]) != "DONE" {
				continue
			}
			size := func(at int) int { return int(binary.LittleEndian.Uint32(sync[at+4:])) }
			at := 8 + size(0)
			if !strings.HasPrefix(string(sync[8:at]), f.folder+"/") {
				why := "You cannot push files to this path"
				s.send(wrte, mine, m.arg0, syncPacket("FAIL", len(why), []byte(why)))
				sync = nil
				continue
			}
			f.stored = nil
			for ; string(sync[at:at+4]) == "DATA"; at += 8 + size(at) {
				f.stored = append(f.stored, sync[at+8:at+8+size(at)]...)
			}
			sync = nil
			s.send(wrte, mine, m.arg0, syncPacket("OKAY", 0, nil))
		}
	}
}

func api(id, name, model, mode, computer, kind string) string {
	return fmt.Sprintf(`{"device":{"id":%q,"name":%q,"modelName":%q,"developerMode":%q,"developerIP":%q,"type":%q}}`, id, name, model, mode, computer, kind)
}

func wgt(id string, size int) []byte {
	var out bytes.Buffer
	z := zip.NewWriter(&out)
	w, _ := z.Create("config.xml")
	io.WriteString(w, `<widget xmlns="http://www.w3.org/ns/widgets" xmlns:tizen="http://tizen.org/ns/widgets" version="1.2.3"><tizen:application id="`+id+`"/><name>Test</name></widget>`)
	w, _ = z.CreateHeader(&zip.FileHeader{Name: "noise", Method: zip.Store})
	noise := make([]byte, size)
	rand.New(rand.NewSource(1)).Read(noise)
	w.Write(noise)
	z.Close()
	return out.Bytes()
}

func network(t testing.TB) (living, old, refuses *fakeTV) {
	const tv = "Samsung SmartTV"
	living = (&fakeTV{ip: "127.0.0.11", api: api("a", "[TV] Living room &amp; bar", "QE65Q80", "1", "127.0.0.1", tv), dropFirst: 2, silentFirst: 2}).start(t)
	old = (&fakeTV{ip: "127.0.0.12", plain: true, folder: "/opt/usr/apps/tmp", holdsOpen: true}).start(t)
	refuses = (&fakeTV{ip: "127.0.0.13", api: api("c", "Kitchen", "UE43", "1", "127.000.000.001", tv), reply: "installing[10]\napp_id[x] install failed[118012]\ncmd_ret:0\n"}).start(t)
	(&fakeTV{ip: "127.0.0.14", noSdb: true, api: api("d", "Bedroom", "UE50RU7100", "0", "", tv)}).start(t)
	(&fakeTV{ip: "127.0.0.15", dropFirst: 1 << 30, api: api("e", "Office", "UE32", "1", "10.9.8.7", tv)}).start(t)
	(&fakeTV{ip: "127.0.0.16", noSdb: true, api: api("f", "Garage", "UE40", "1", "127.0.0.1", tv)}).start(t)
	(&fakeTV{ip: "127.0.0.17", noSdb: true, api: api("g", "Soundbar", "HW", "", "", "Samsung Speaker")}).start(t)
	(&fakeTV{ip: "127.0.0.18", noSdb: true, api: "<html>router</html>"}).start(t)
	(&fakeTV{ip: "127.0.0.19", api: api("h", "Behind NAT", "UE55", "1", "10.9.8.7", tv)}).start(t)
	return
}

func fakes() (list []string) {
	for i := 10; i < 50; i++ {
		list = append(list, fmt.Sprintf("127.0.0.%d", i))
	}
	return
}

func TestDiscoveryAndInstall(t *testing.T) {
	living, old, _ := network(t)
	by := map[string]*tvInfo{}
	var lock sync.Mutex
	scan(fakes(), func(tv *tvInfo) { lock.Lock(); by[tv.ip[8:]] = tv; lock.Unlock() })
	want := map[string]tvState{"11": ready, "12": ready, "13": ready, "14": modeOff, "15": otherMachine, "16": needsRestart, "19": ready}
	if len(by) != len(want) {
		t.Fatalf("found %d TVs, want %d", len(by), len(want))
	}
	for k, state := range want {
		if by[k] == nil || by[k].state != state {
			t.Errorf("%s: %+v, want %s", k, by[k], state)
		}
	}
	if by["11"].name != "Living room & bar" || by["11"].model != "QE65Q80" {
		t.Errorf("name: %+v", by["11"])
	}

	p, err := parsePack(wgt("Test123456.App", 300000))
	if err != nil || p.name != "Test" || p.version != "1.2.3" {
		t.Fatal(p, err)
	}
	living.lock.Lock()
	living.dropFirst = 2
	living.lock.Unlock()
	var both sync.WaitGroup
	last := 0
	both.Go(func() {
		if err := install(by["11"], p, func(_ string, n int) { last = n }); err != nil {
			t.Error(err)
		}
	})
	both.Go(func() {
		if err := install(by["12"], p, func(string, int) {}); err != nil {
			t.Error(err)
		}
	})
	both.Wait()
	if !bytes.Equal(living.stored, p.data) || last != 100 || !living.cleaned {
		t.Error("the file did not arrive intact, or was not cleaned up")
	}
	if living.command != "shell:0 vd_appinstall Test123456.App /home/owner/share/tmp/sdk_tools/airtizen-install.wgt" {
		t.Error(living.command)
	}
	if !bytes.Equal(old.stored, p.data) || !strings.HasSuffix(old.command, "/opt/usr/apps/tmp/airtizen-install.wgt") {
		t.Error("Tizen 2.4 folder", old.command)
	}
	err = install(by["13"], p, func(string, int) {})
	if err == nil || !strings.Contains(err.Error(), "different key") || !strings.Contains(err.(problem).log, "118012") {
		t.Error("a failure was not reported:", err)
	}
	if err = install(by["16"], p, func(string, int) {}); err == nil || !strings.Contains(err.Error(), "127.0.0.1") {
		t.Error(err)
	}
}

func TestInput(t *testing.T) {
	if _, err := parsePack(wgt("Test123456.App;reboot", 10)); err == nil {
		t.Error("accepted a bad id")
	}
	if _, err := parsePack(make([]byte, 50)); err == nil {
		t.Error("accepted a file that is no package")
	}
	if verdict("") == "" || verdict("cmd_ret:0") == "" {
		t.Error("silence is not success")
	}
	if normal("192.168.000.016") != "192.168.0.16" || normal("300.1.1.1") != "" || normal("tv") != "" {
		t.Error("addresses")
	}
}

func TestPage(t *testing.T) {
	network(t)
	s := &server{addresses: func() []string { return fakes() }}
	web := httptest.NewServer(s.handler("secret"))
	defer web.Close()
	if r, _ := http.Get(web.URL + "/state"); r.StatusCode != 404 {
		t.Error("served without the secret")
	}
	call := func(path string, body []byte) (answer string) {
		r, err := http.Post(web.URL+"/secret/"+path, "application/x-www-form-urlencoded", bytes.NewReader(body))
		if err != nil {
			t.Fatal(err)
		}
		json.NewDecoder(r.Body).Decode(&answer)
		return
	}
	if call("file?name=x.wgt", []byte("nonsense")) == "" || call("file?name=x.wgt", wgt("Test123456.App", 1000)) != "" {
		t.Error("file")
	}
	if call("add", []byte("ip=tv")) == "" || call("add", []byte("ip=127.0.0.40")) == "" {
		t.Error("add")
	}
	s.search()
	if len(s.cards) != 7 || s.cards[0].tv.state != ready || s.cards[6].tv.state == ready {
		t.Error("order")
	}
	call("install", []byte("id=c"))
	call("install", []byte("id=a"))
	busy := func() bool {
		s.Lock()
		defer s.Unlock()
		return slices.ContainsFunc(s.cards, func(c *card) bool { return c.busy })
	}
	for i := 0; busy() && i < 100; i++ {
		time.Sleep(100 * time.Millisecond)
	}
	s.Lock()
	defer s.Unlock()
	for _, c := range s.cards {
		if c.tv.id == "a" && !c.done || c.tv.id == "c" && c.failure == "" {
			t.Errorf("%+v", c)
		}
	}
}

// Shows the page with the fake TVs until the file named by AIRTIZEN_DEMO is gone; for looking at it.
func TestDemo(t *testing.T) {
	flag := os.Getenv("AIRTIZEN_DEMO")
	if flag == "" {
		t.Skip()
	}
	living, _, _ := network(t)
	living.delay = 700 * time.Millisecond
	s := &server{addresses: func() []string { return nil }, source: "Version 3.1.0, from GitHub"}
	s.chosen, _ = parsePack(wgt("Test123456.App", 300000))
	web := httptest.NewServer(s.handler("secret"))
	os.WriteFile(flag, []byte(web.URL+"/secret/"), 0o600)
	s.addresses = fakes
	for {
		time.Sleep(200 * time.Millisecond)
		if _, err := os.Stat(flag); err != nil {
			return
		}
	}
}
