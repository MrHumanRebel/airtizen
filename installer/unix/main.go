// AirTizen Installer for Linux and macOS: one program that shows its window in the default browser.
package main

import (
	"crypto/rand"
	_ "embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"os/exec"
	"runtime"
	"slices"
	"strings"
	"sync"
	"time"
)

//go:embed index.html
var page []byte

//go:embed icon.png
var icon []byte

type card struct {
	tv                    *tvInfo
	busy, done            bool
	percent               int
	message, failure, log string
}

type server struct {
	sync.Mutex
	addresses func() []string
	cards     []*card
	searching bool
	source    string // what the header says about the package
	chosen    *pack
	fetch     sync.Mutex // one download, also when two TVs start together
	latest    *release
	package_  *pack
	seen      time.Time // last sign of life from the page
}

// official is the newest release, downloaded when it is first needed.
func (s *server) official() (*pack, error) {
	s.fetch.Lock()
	defer s.fetch.Unlock()
	if s.package_ != nil {
		return s.package_, nil
	}
	var err error
	if s.latest == nil {
		if s.latest, err = findRelease(); err != nil {
			return nil, err
		}
	}
	s.package_, err = s.latest.download()
	return s.package_, err
}

func (s *server) findRelease() {
	text := ""
	s.fetch.Lock()
	r, err := findRelease()
	if err != nil {
		text = err.Error()
	} else {
		s.latest = r
		text = "Version " + r.version + ", from GitHub"
	}
	s.fetch.Unlock()
	s.Lock()
	defer s.Unlock()
	if s.chosen == nil {
		s.source = text
	}
}

func (s *server) found(tv *tvInfo) {
	s.Lock()
	defer s.Unlock()
	for _, c := range s.cards { // the same TV can answer on both cable and Wi-Fi
		if c.tv.ip == tv.ip || c.tv.id == tv.id {
			if !c.busy && (c.tv.state != ready || tv.state == ready) {
				c.tv = tv
			}
			return
		}
	}
	rank := func(t *tvInfo) string { // installable first, then by name
		if t.state == ready {
			return "0" + strings.ToLower(t.name)
		}
		return "1" + strings.ToLower(t.name)
	}
	at := slices.IndexFunc(s.cards, func(c *card) bool { return rank(c.tv) > rank(tv) })
	if at < 0 {
		at = len(s.cards)
	}
	s.cards = slices.Insert(s.cards, at, &card{tv: tv})
}

func (s *server) search() {
	s.Lock()
	if s.searching {
		s.Unlock()
		return
	}
	s.searching = true
	s.cards = slices.DeleteFunc(s.cards, func(c *card) bool { return !c.busy })
	s.Unlock()
	scan(s.addresses(), s.found)
	s.Lock()
	s.searching = false
	s.Unlock()
}

// recheck notices a TV that comes back after its restart.
func (s *server) recheck() {
	s.Lock()
	waiting := slices.DeleteFunc(slices.Clone(s.cards), func(c *card) bool { return c.busy || c.tv.state == ready })
	s.Unlock()
	var all sync.WaitGroup
	for _, c := range waiting {
		all.Go(func() {
			tv := look(c.tv.ip)
			s.Lock()
			defer s.Unlock()
			if tv == nil {
				gone := *c.tv
				gone.state = off
				tv = &gone
			}
			c.tv = tv
		})
	}
	all.Wait()
}

func (s *server) install(id string) {
	s.Lock()
	at := slices.IndexFunc(s.cards, func(c *card) bool { return c.tv.id == id })
	if at < 0 || s.cards[at].busy || s.cards[at].tv.state != ready {
		s.Unlock()
		return
	}
	c, p, tv := s.cards[at], s.chosen, s.cards[at].tv
	*c = card{tv: tv, busy: true, message: "Getting the app…"}
	s.Unlock()
	go func() {
		var err error
		if p == nil {
			p, err = s.official()
		}
		if err == nil {
			err = install(tv, p, func(text string, percent int) {
				s.Lock()
				c.message, c.percent = text, percent
				s.Unlock()
			})
		}
		s.Lock()
		defer s.Unlock()
		c.busy = false
		if err != nil {
			told := problem{}
			errors.As(err, &told)
			c.message, c.failure, c.log = "", err.Error(), told.log
			return
		}
		c.done, c.message = true, p.name+" "+p.version+" is installed. Open it from Apps on the TV."
	}()
}

func (s *server) state() any {
	type view struct {
		ID, Name, Model, IP, LocalIP, State, Message, Failure, Log string
		Busy, Done                                                 bool
		Percent                                                    int
	}
	s.Lock()
	defer s.Unlock()
	s.seen = time.Now()
	list := []view{}
	for _, c := range s.cards {
		list = append(list, view{c.tv.id, c.tv.name, c.tv.model, c.tv.ip, c.tv.localIP, string(c.tv.state), c.message, c.failure, c.log, c.busy, c.done, c.percent})
	}
	return map[string]any{"source": s.source, "searching": s.searching, "tvs": list}
}

// handler serves the page under a secret path, so no other website or user of this computer can use it.
func (s *server) handler(secret string) http.Handler {
	mux := http.NewServeMux()
	answer := func(w http.ResponseWriter, value any) {
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		json.NewEncoder(w).Encode(value)
	}
	mux.HandleFunc("GET /{$}", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Header().Set("Content-Security-Policy", "default-src 'none'; img-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'")
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Write(page)
	})
	mux.HandleFunc("GET /icon.png", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "image/png")
		w.Write(icon)
	})
	mux.HandleFunc("GET /state", func(w http.ResponseWriter, r *http.Request) { answer(w, s.state()) })
	mux.HandleFunc("POST /search", func(w http.ResponseWriter, r *http.Request) { go s.search(); answer(w, "") })
	mux.HandleFunc("POST /install", func(w http.ResponseWriter, r *http.Request) { s.install(r.FormValue("id")); answer(w, "") })
	mux.HandleFunc("POST /add", func(w http.ResponseWriter, r *http.Request) {
		ip := normal(r.FormValue("ip"))
		if ip == "" {
			answer(w, "An address looks like 192.168.1.40. The TV shows it under Settings, Network, Network Status.")
			return
		}
		tv := look(ip)
		if tv == nil {
			answer(w, "No TV answered at "+ip+".")
			return
		}
		s.found(tv)
		answer(w, "")
	})
	mux.HandleFunc("POST /file", func(w http.ResponseWriter, r *http.Request) {
		data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, maxBytes))
		if err != nil {
			answer(w, "The file could not be read.")
			return
		}
		p, err := parsePack(data)
		if err != nil {
			answer(w, err.Error())
			return
		}
		s.Lock()
		s.chosen, s.source = p, label(p, r.URL.Query().Get("name"))
		s.Unlock()
		answer(w, "")
	})
	return http.StripPrefix("/"+secret, mux)
}

func (s *server) finished() bool {
	s.Lock()
	defer s.Unlock()
	busy := slices.ContainsFunc(s.cards, func(c *card) bool { return c.busy })
	return !busy && time.Since(s.seen) > 3*time.Minute // browsers slow a hidden tab down to one request a minute
}

func main() {
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	secret := rand.Text()
	s := &server{addresses: neighbours, source: "Looking for the latest version…", seen: time.Now()}
	go http.Serve(listener, s.handler(secret))
	go s.findRelease()
	go s.search()
	url := "http://" + listener.Addr().String() + "/" + secret + "/"
	fmt.Println("AirTizen Installer is open in your browser. If it is not, open this address:\n" + url)
	opener := "xdg-open"
	if runtime.GOOS == "darwin" {
		opener = "open"
	}
	exec.Command(opener, url).Start()
	for !s.finished() {
		time.Sleep(4 * time.Second)
		s.recheck()
	}
}
