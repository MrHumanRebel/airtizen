// Finds Samsung TVs and installs a .wgt over the TV's own debug port (SDB), without Tizen Studio.
// The Linux and macOS twin of ../Core.cs: a change in one belongs in the other.
package main

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"encoding/xml"
	"errors"
	"fmt"
	"html"
	"io"
	"net"
	"net/http"
	"net/netip"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	sdbPort  = "26101"
	apiPort  = "8001"
	latest   = "https://api.github.com/repos/MrHumanRebel/airtizen/releases/latest"
	maxBytes = 256 << 20
)

// problem is an error in words meant for the user, with the TV's log.
type problem struct{ text, log string }

func (p problem) Error() string { return p.text }

// ---- the package ----

type pack struct {
	data              []byte
	id, name, version string
}

var appID = regexp.MustCompile(`^[A-Za-z0-9]{10}\.[A-Za-z0-9_.-]{1,64}$`)

func parsePack(data []byte) (*pack, error) {
	bad := problem{text: "This file is not a Samsung TV app (.wgt)."}
	archive, err := zip.NewReader(bytes.NewReader(data), int64(len(data)))
	if err != nil {
		return nil, bad
	}
	file, err := archive.Open("config.xml")
	if err != nil {
		return nil, bad
	}
	defer file.Close()
	var config struct {
		Version string `xml:"version,attr"`
		Name    string `xml:"name"`
		App     struct {
			ID string `xml:"id,attr"`
		} `xml:"application"`
	}
	// The id becomes part of a command line on the TV.
	if xml.NewDecoder(io.LimitReader(file, 1<<20)).Decode(&config) != nil || !appID.MatchString(config.App.ID) {
		return nil, bad
	}
	return &pack{data, config.App.ID, strings.TrimSpace(config.Name), config.Version}, nil
}

func get(client *http.Client, url string, timeout time.Duration, limit int64) ([]byte, error) {
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	request, err := http.NewRequestWithContext(ctx, "GET", url, nil)
	if err != nil {
		return nil, err
	}
	request.Header.Set("User-Agent", "AirTizen-Installer")
	response, err := client.Do(request)
	if err != nil {
		return nil, err
	}
	defer response.Body.Close()
	if response.StatusCode != 200 {
		return nil, errors.New(response.Status)
	}
	body, err := io.ReadAll(io.LimitReader(response.Body, limit+1))
	if err == nil && int64(len(body)) > limit {
		err = errors.New("too large")
	}
	return body, err
}

type release struct{ version, url, sha string }

func findRelease() (*release, error) {
	missing := problem{text: "AirTizen could not be found on GitHub. Check the internet connection, or choose a .wgt file."}
	body, err := get(http.DefaultClient, latest, 15*time.Second, 4<<20)
	if err != nil {
		return nil, missing
	}
	var found struct {
		Tag    string `json:"tag_name"`
		Assets []struct {
			Name   string `json:"name"`
			URL    string `json:"browser_download_url"`
			Digest string `json:"digest"`
		} `json:"assets"`
	}
	if json.Unmarshal(body, &found) == nil {
		for _, a := range found.Assets {
			if a.Name == "AirTizen.wgt" {
				return &release{strings.TrimPrefix(found.Tag, "v"), a.URL, strings.TrimPrefix(a.Digest, "sha256:")}, nil
			}
		}
	}
	return nil, missing
}

func (r *release) download() (*pack, error) {
	data, err := get(http.DefaultClient, r.url, 5*time.Minute, maxBytes)
	if err != nil {
		return nil, problem{text: "The download from GitHub failed. Check the internet connection."}
	}
	if sum := sha256.Sum256(data); !strings.EqualFold(hex.EncodeToString(sum[:]), r.sha) {
		return nil, problem{text: "The downloaded file is damaged. Try again."}
	}
	return parsePack(data)
}

// ---- finding TVs ----

type tvState string

const (
	off          tvState = "off"
	modeOff      tvState = "modeOff"
	otherMachine tvState = "otherComputer"
	needsRestart tvState = "needsRestart"
	ready        tvState = "ready"
)

type tvInfo struct {
	ip, id, name, model, localIP string
	state                        tvState
}

var virtual = regexp.MustCompile(`^(docker|br-|veth|virbr|vmnet|vboxnet|bridge|utun|tun|tap|awdl|llw|zt|wg)`)

func ownAddresses(all bool) (own []netip.Addr) {
	interfaces, _ := net.Interfaces()
	for _, i := range interfaces {
		if i.Flags&net.FlagUp == 0 || !all && (i.Flags&(net.FlagLoopback|net.FlagPointToPoint) != 0 || virtual.MatchString(i.Name)) {
			continue
		}
		addresses, _ := i.Addrs()
		for _, a := range addresses {
			if p, err := netip.ParsePrefix(a.String()); err == nil && p.Addr().Is4() && (all || !p.Addr().IsLinkLocalUnicast()) {
				own = append(own, p.Addr())
			}
		}
	}
	return
}

// shortcut: 254 addresses around each of this computer's own; a TV elsewhere in a larger network is added by its IP.
func neighbours() (list []string) {
	own := ownAddresses(false)
	seen := map[[3]byte]bool{}
	for _, a := range own {
		b := a.As4()
		if prefix := [3]byte(b[:3]); !seen[prefix] {
			seen[prefix] = true
			for i := 1; i < 255; i++ {
				if n := netip.AddrFrom4([4]byte{b[0], b[1], b[2], byte(i)}); !slices.Contains(own, n) {
					list = append(list, n.String())
				}
			}
		}
	}
	return
}

// normal accepts "192.168.000.016" as typed on some TVs, too. Empty when it is not an IPv4 address.
func normal(ip string) string {
	parts := strings.Split(strings.TrimSpace(ip), ".")
	if len(parts) != 4 {
		return ""
	}
	for i, p := range parts {
		n, err := strconv.ParseUint(p, 10, 8)
		if err != nil {
			return ""
		}
		parts[i] = strconv.FormatUint(n, 10)
	}
	return strings.Join(parts, ".")
}

func open(ip, port string) bool {
	c, err := net.DialTimeout("tcp4", net.JoinHostPort(ip, port), 2500*time.Millisecond)
	if err != nil {
		return false
	}
	c.Close()
	return true
}

var direct = &http.Client{Transport: &http.Transport{DisableKeepAlives: true}} // the TV is on this network: no proxy

// look returns nil when there is no TV at the address.
func look(ip string) *tvInfo {
	var sdb, api bool
	var both sync.WaitGroup
	both.Go(func() { sdb = open(ip, sdbPort) })
	both.Go(func() { api = open(ip, apiPort) })
	both.Wait()
	if !sdb && !api {
		return nil
	}
	tv := &tvInfo{ip: ip, id: ip, name: "Samsung TV"}
	if c, err := net.Dial("udp4", net.JoinHostPort(ip, apiPort)); err == nil { // picks the route, sends nothing
		tv.localIP = c.LocalAddr().(*net.UDPAddr).IP.String()
		c.Close()
	}
	var body []byte
	err := errors.New("")
	for attempt := 0; attempt < 3 && err != nil; attempt++ { // a TV that just woke up answers slowly
		body, err = get(direct, "http://"+net.JoinHostPort(ip, apiPort)+"/api/v2/", 5*time.Second, 1<<20)
	}
	var told struct {
		Device *struct{ ID, Name, ModelName, DeveloperMode, DeveloperIP, Type string } `json:"device"`
	}
	mode, computer := "", ""
	if err == nil && json.Unmarshal(body, &told) == nil && told.Device != nil {
		d := told.Device
		if !sdb && !strings.Contains(d.Type, "TV") { // a soundbar, a phone
			return nil
		}
		if d.Name != "" {
			tv.name = strings.TrimSpace(strings.Replace(html.UnescapeString(d.Name), "[TV]", "", 1))
		}
		if d.ID != "" {
			tv.id = d.ID
		}
		tv.model, mode, computer = d.ModelName, d.DeveloperMode, normal(d.DeveloperIP)
	} else if !sdb { // something else that listens on the same port
		return nil
	}
	known := computer != "" && computer != "0.0.0.0"
	// A computer on both cable and Wi-Fi has two addresses; the TV accepts only the one typed in.
	ours := known && (computer == tv.localIP || slices.Contains(ownAddresses(true), netip.MustParseAddr(computer)))
	if ours {
		tv.localIP = computer
	}
	switch {
	case mode == "0":
		tv.state = modeOff
	case known && !ours && !(sdb && accepts(tv)): // behind NAT (WSL, a VM) the TV sees another address of ours
		tv.state = otherMachine
	case sdb:
		tv.state = ready
	case mode == "1":
		tv.state = needsRestart
	default:
		tv.state = modeOff
	}
	return tv
}

func accepts(tv *tvInfo) bool {
	c, err := dialSdb(tv)
	if err == nil {
		c.close()
	}
	return err == nil
}

func scan(addresses []string, found func(*tvInfo)) {
	gate := make(chan struct{}, 128) // two sockets each; macOS allows few open files
	var all sync.WaitGroup
	for _, ip := range addresses {
		all.Go(func() {
			gate <- struct{}{}
			tv := look(ip)
			<-gate
			if tv != nil {
				found(tv)
			}
		})
	}
	all.Wait()
}

// ---- SDB, the ADB wire format, one stream at a time ----

const (
	cnxn = 0x4E584E43
	auth = 0x48545541
	opn  = 0x4E45504F
	okay = 0x59414B4F
	wrte = 0x45545257
	clse = 0x45534C43
)

type sdb struct {
	c             net.Conn
	patience      time.Duration
	chunk         int
	local, remote uint32
	inbox         [][]byte
	closed        bool
}

type frame struct {
	command, arg0, arg1 uint32
	data                []byte
}

func dialSdb(tv *tvInfo) (*sdb, error) {
	dialer := net.Dialer{Timeout: 8 * time.Second}
	if ip := net.ParseIP(tv.localIP); ip != nil {
		dialer.LocalAddr = &net.TCPAddr{IP: ip}
	}
	c, err := dialer.Dial("tcp4", net.JoinHostPort(tv.ip, sdbPort))
	if err != nil {
		return nil, err
	}
	s := &sdb{c: c, patience: 10 * time.Second, closed: true}
	err = s.send(cnxn, 0x01000000, 4096, []byte("host::\x00"))
	var f frame
	if err == nil {
		f, err = s.receive()
	}
	if err == nil && f.command == auth {
		err = problem{text: "This TV asks for a pairing key, which this installer does not support."}
	} else if err == nil && f.command != cnxn {
		err = errors.New("unexpected answer")
	}
	if err != nil {
		c.Close()
		return nil, err
	}
	s.chunk = int(max(256, min(4096, f.arg1)))
	return s, nil
}

func (s *sdb) close() { s.c.Close() }

func (s *sdb) send(command, a, b uint32, data []byte) error {
	sum := uint32(0)
	for _, x := range data {
		sum += uint32(x)
	}
	out := make([]byte, 0, 24+len(data))
	for _, v := range []uint32{command, a, b, uint32(len(data)), sum, ^command} {
		out = binary.LittleEndian.AppendUint32(out, v)
	}
	s.c.SetWriteDeadline(time.Now().Add(s.patience))
	_, err := s.c.Write(append(out, data...))
	return err
}

func (s *sdb) receive() (f frame, err error) {
	s.c.SetReadDeadline(time.Now().Add(s.patience))
	head := make([]byte, 24)
	if _, err = io.ReadFull(s.c, head); err != nil {
		return
	}
	at := func(i int) uint32 { return binary.LittleEndian.Uint32(head[i:]) }
	if at(20) != ^at(0) || at(12) > 1<<20 {
		return f, errors.New("damaged frame")
	}
	f = frame{at(0), at(4), at(8), make([]byte, at(12))}
	_, err = io.ReadFull(s.c, f.data)
	return
}

// pump takes one frame; true when it was the OKAY for this stream.
func (s *sdb) pump() (bool, error) {
	f, err := s.receive()
	if err != nil || f.arg1 != s.local { // left over from the previous stream
		return false, err
	}
	switch f.command {
	case okay:
		s.remote = f.arg0
		return true, nil
	case wrte:
		s.inbox = append(s.inbox, f.data)
		err = s.send(okay, s.local, f.arg0, nil)
	case clse:
		s.closed = true
	}
	return false, err
}

// acknowledged waits for the OKAY; false when the TV closed the stream instead.
func (s *sdb) acknowledged() (bool, error) {
	for !s.closed {
		if ok, err := s.pump(); ok || err != nil {
			return ok, err
		}
	}
	return false, nil
}

// start returns false when the TV does not offer the service.
func (s *sdb) start(service string) (bool, error) {
	s.local++
	s.inbox, s.closed = nil, false
	if err := s.send(opn, s.local, 0, []byte(service+"\x00")); err != nil {
		return false, err
	}
	return s.acknowledged()
}

func (s *sdb) stop() {
	if !s.closed {
		s.send(clse, s.local, s.remote, nil)
	}
	s.closed = true
}

func (s *sdb) write(data []byte) (bool, error) {
	for part := range slices.Chunk(data, s.chunk) {
		if err := s.send(wrte, s.local, s.remote, part); err != nil {
			return false, err
		}
		if ok, err := s.acknowledged(); !ok || err != nil {
			return false, err
		}
	}
	return true, nil
}

// read returns nil at the end of the stream.
func (s *sdb) read() ([]byte, error) {
	for len(s.inbox) == 0 && !s.closed {
		if _, err := s.pump(); err != nil {
			return nil, err
		}
	}
	if len(s.inbox) == 0 {
		return nil, nil
	}
	part := s.inbox[0]
	s.inbox = s.inbox[1:]
	return part, nil
}

func (s *sdb) readAll() (all []byte, err error) {
	for {
		part, err := s.read()
		if part == nil || err != nil {
			return all, err
		}
		all = append(all, part...)
	}
}

// ---- installing ----

// install puts the package on the TV. Progress runs from 0 to 100.
func install(tv *tvInfo, p *pack, progress func(string, int)) error {
	log := p.id + " " + p.version + "\n"
	fail := func(err error) error {
		var told problem
		if errors.As(err, &told) {
			return problem{told.text, log + told.log}
		}
		return problem{"The connection to the TV was lost. Keep the TV on, close Tizen Studio if it is running, and try again.", log + err.Error()}
	}
	progress("Connecting…", 0)
	var s *sdb
	var err error
	for attempt := 1; ; attempt++ { // the TV often drops the first connection after another one closed
		if s, err = dialSdb(tv); err == nil {
			break
		}
		if told := (problem{}); errors.As(err, &told) {
			return fail(err)
		}
		if attempt == 3 {
			return fail(problem{"The TV refused this computer. Check that Developer mode on the TV has the address " + tv.localIP +
				", restart the TV, and close Tizen Studio if it is running.", err.Error()})
		}
		time.Sleep(500 * time.Millisecond)
	}
	defer s.close()
	path, err := push(s, p.data, &log, func(percent int) { progress("Copying to the TV…", percent/2) })
	if err != nil {
		return fail(err)
	}
	progress("Installing…", 50)
	output, err := run(s, "0 vd_appinstall "+p.id+" "+path, func(percent int) { progress("Installing…", 50+percent/2) })
	log += output
	if err != nil {
		return fail(err)
	}
	s.patience = 5 * time.Second
	if ok, _ := s.start("shell:0 rmfile"); ok { // Samsung's own tool removes the copied file the same way
		s.readAll()
	}
	if text := verdict(output); text != "" {
		return fail(problem{text: text})
	}
	return nil
}

var toolPath = regexp.MustCompile(`sdk_toolpath:(/[\w./-]+)`)

func push(s *sdb, data []byte, log *string, progress func(int)) (string, error) {
	folders := []string{"/home/owner/share/tmp/sdk_tools", "/opt/usr/apps/tmp"} // Tizen 3.0 and later, 2.4
	ok, err := s.start("capability:")
	if err != nil {
		return "", err
	}
	if ok {
		told, err := s.readAll()
		if err != nil {
			return "", err
		}
		if m := toolPath.FindSubmatch(told); m != nil {
			own := strings.TrimSuffix(string(m[1]), "/")
			folders = append([]string{own}, slices.DeleteFunc(folders, func(f string) bool { return f == own })...)
		}
	}
	for _, folder := range folders {
		path := folder + "/airtizen-install.wgt"
		answer, err := store(s, data, path, progress)
		if err != nil {
			return "", err
		}
		if answer == "" {
			return path, nil
		}
		*log += path + ": " + answer + "\n"
	}
	return "", problem{text: "The TV did not accept the file. Restart the TV and try again."}
}

func syncPacket(id string, number int, data []byte) []byte {
	return append(binary.LittleEndian.AppendUint32([]byte(id), uint32(number)), data...)
}

// store returns "" when the TV stored the file, otherwise its answer.
func store(s *sdb, data []byte, path string, progress func(int)) (string, error) {
	ok, err := s.start("sync:")
	if err != nil {
		return "", err
	}
	if !ok {
		return "no file service", nil
	}
	ok, err = s.write(syncPacket("SEND", len(path), []byte(path)))
	sent := 0
	for block := range slices.Chunk(data, 64<<10) {
		if !ok || err != nil {
			break
		}
		ok, err = s.write(syncPacket("DATA", len(block), block))
		sent += len(block)
		progress(100 * sent / len(data))
	}
	if ok && err == nil { // DONE carries the file time where the others carry a length
		_, err = s.write(syncPacket("DONE", int(time.Now().Unix()), nil))
	}
	var answer []byte
	for err == nil && len(answer) < 8 {
		var part []byte
		if part, err = s.read(); part == nil {
			break
		}
		answer = append(answer, part...)
	}
	if err != nil {
		return "", err
	}
	s.stop()
	if bytes.HasPrefix(answer, []byte("OKAY")) {
		return "", nil
	}
	if len(answer) > 8 {
		return string(answer[8:]), nil
	}
	return "refused", nil
}

var (
	step     = regexp.MustCompile(`installing\[(\d{1,3})\]`)
	finished = regexp.MustCompile(`install completed|install failed\[.*\n|spend time`)
)

func run(s *sdb, command string, progress func(int)) (string, error) {
	ok, err := s.start("shell:" + command)
	if !ok || err != nil {
		return "", err
	}
	s.patience = 3 * time.Minute // old TVs are silent for a long time while they unpack
	output := ""
	for {
		part, err := s.read()
		if err != nil && !finished.MatchString(output) {
			return output, err
		}
		if part == nil || err != nil {
			s.stop()
			return output, nil
		}
		output += string(part)
		if steps := step.FindAllStringSubmatch(output, -1); steps != nil {
			percent, _ := strconv.Atoi(steps[len(steps)-1][1])
			progress(min(100, percent))
		}
		if finished.MatchString(output) { // some TVs leave the stream open after the result
			s.patience = 3 * time.Second
		}
	}
}

// verdict is empty when the TV confirmed the install. It ends with "cmd_ret:0" either way.
func verdict(output string) string {
	has := func(pattern string) bool { return regexp.MustCompile("(?i)" + pattern).MatchString(output) }
	switch {
	case has(`failed\[116\]`):
		return "The TV has no room for the app. Delete an app on the TV and try again."
	case !has(`install failed|val\[fail\]`):
		if has(`install completed|installing\[100\]`) {
			return ""
		}
		return "The TV did not confirm the install. Look for the app on the TV, or try again."
	case has("not valid yet|is expired"):
		return "The TV says the app's certificate is out of date. Check the date and time on the TV."
	case has(`\[118012\]|different certificate|not match|\[118, -22\]|\[118022\]`):
		return "The TV already has a copy signed with a different key. Delete the app in the TV's Apps settings, then install again."
	case has(`\[118, -4\]|\[118, -19\]|\[118019\]`):
		return "This TV's software cannot run the app."
	case has("certificate"):
		return "This TV did not accept the app's certificate."
	}
	return "The TV rejected the app. This file is probably signed with a different key than the copy on the TV. Use the AirTizen from GitHub, or delete the copy on the TV first."
}

func label(p *pack, file string) string {
	return fmt.Sprintf("%s %s, from %s", p.name, p.version, file)
}
