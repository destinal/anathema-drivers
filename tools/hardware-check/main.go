// SPDX-License-Identifier: MIT
package main

import (
	"context"
	"crypto/rand"
	"embed"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

//go:embed ui/index.html
var markup string

//go:embed ui/art.js
var art string

//go:embed ui/lettering.js
var lettering string

//go:embed ui/planner.js
var planner string

//go:embed ui/planner.css
var plannerStyle string

//go:embed ui/app.js
var script string

//go:embed ui/style.css
var style string

//go:embed LICENSE GO-LICENSE X-SYS-LICENSE
var licenses embed.FS

func render(r report, static bool) string {
	r.Static = static
	data, _ := json.Marshal(r)
	var notices []string
	for _, name := range []string{"LICENSE", "GO-LICENSE", "X-SYS-LICENSE"} {
		v, _ := licenses.ReadFile(name)
		notices = append(notices, string(v))
	}
	terms, _ := json.Marshal(strings.Join(notices, "\n\n"))
	return strings.NewReplacer("<!--ART-->", art+"\n"+lettering, "<!--STYLE-->", style+"\n"+plannerStyle, "<!--SCRIPT-->", script+"\n"+planner, "<!--DATA-->", string(data), "<!--NOTICES-->", string(terms)).Replace(markup)
}

func readInput(in io.Reader) (inventory, error) {
	data, e := io.ReadAll(io.LimitReader(in, maxReport+1))
	if e != nil {
		return inventory{}, e
	}
	return parseReport(data)
}

func openFile(file string) (inventory, error) {
	if file == "" {
		return scan()
	}
	f, e := os.Open(file)
	if e != nil {
		return inventory{}, e
	}
	defer f.Close()
	return readInput(f)
}

func writeFile(path, data string) error {
	if path == "-" {
		_, e := io.WriteString(os.Stdout, data)
		return e
	}
	f, e := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if e != nil {
		return e
	}
	_, e = io.WriteString(f, data)
	err := f.Close()
	if e != nil {
		return e
	}
	return err
}

// Bind only to loopback. Each launch has a new unguessable path. This
// browser session has no filesystem API or persistent inventory cache.
func serve(c catalog, inv inventory, manual, offline bool, media *wizard) error {
	defer media.close()
	ln, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		return err
	}
	defer ln.Close()
	host := ln.Addr().String()
	base := "/" + rand.Text() + "/"
	url := "http://" + host + base
	var last atomic.Int64
	last.Store(time.Now().Unix())
	var dataLock, refreshLock sync.Mutex
	current := func() report {
		r := analyze(inv, c)
		r.Offline = offline
		return r
	}
	quit := make(chan struct{}, 1)
	mux := http.NewServeMux()
	if !offline {
		mux.HandleFunc("GET "+base+"media", media.api)
		mux.HandleFunc("POST "+base+"media", media.api)
	}
	mux.HandleFunc("GET "+base+"ping", func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(204) })
	mux.HandleFunc("POST "+base+"quit", func(w http.ResponseWriter, r *http.Request) {
		if !media.stop() {
			http.Error(w, "The USB writer is still working. Wait for it to finish.", 409)
			return
		}
		w.WriteHeader(204)
		select {
		case quit <- struct{}{}:
		default:
		}
	})
	handle := func(w http.ResponseWriter, r *http.Request) {
		action := strings.TrimPrefix(r.URL.Path, base)
		if action == "refresh" {
			if offline {
				http.Error(w, "Offline mode is on.", 403)
				return
			}
			if !refreshLock.TryLock() {
				http.Error(w, "A driver check is already running.", 409)
				return
			}
			defer refreshLock.Unlock()
			dataLock.Lock()
			old := c
			dataLock.Unlock()
			ctx, cancel := context.WithTimeout(r.Context(), 50*time.Second)
			defer cancel()
			fresh, e := updateCatalog(ctx, old)
			if e != nil {
				http.Error(w, "Could not reach a valid driver list on GitHub. Your current list is still in use.", 502)
				return
			}
			dataLock.Lock()
			c = fresh
		} else {
			dataLock.Lock()
		}
		defer dataLock.Unlock()
		var e error
		switch action {
		case "":
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
			io.WriteString(w, render(current(), false))
			return
		case "save":
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
			w.Header().Set("Content-Disposition", "attachment; filename=Anathema-Report.html")
			io.WriteString(w, render(current(), true))
			return
		case "scan", "open":
			var next inventory
			if action == "scan" {
				next, e = scan()
			} else {
				next, e = readInput(r.Body)
			}
			if e != nil {
				http.Error(w, e.Error(), 400)
				return
			}
			inv = next
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		json.NewEncoder(w).Encode(current())
	}
	mux.HandleFunc("GET "+base+"{$}", handle)
	mux.HandleFunc("GET "+base+"save", handle)
	for _, op := range []string{"refresh", "scan", "open"} {
		mux.HandleFunc("POST "+base+op, handle)
	}
	protected := http.NewCrossOriginProtection().Handler(mux)
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Host != host || !strings.HasPrefix(r.URL.Path, base) {
			http.NotFound(w, r)
			return
		}
		last.Store(time.Now().Unix())
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Header().Set("Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data:; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'")
		protected.ServeHTTP(w, r)
	})
	server := http.Server{Handler: handler, ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 15 * time.Second, WriteTimeout: 75 * time.Second, IdleTimeout: 45 * time.Second, MaxHeaderBytes: 16384}
	done := make(chan error, 1)
	go func() { done <- server.Serve(ln) }()
	if manual {
		fmt.Println(url)
	} else if e := launch(url); e != nil {
		alert("Open this address in your browser on this computer:\n\n" + url)
	}
	ticker := time.NewTicker(10 * time.Second)
	defer ticker.Stop()
	for {
		select {
		case err := <-done:
			return err
		case <-quit:
		case <-ticker.C:
			if time.Now().Unix()-last.Load() < 180 || !media.stop() {
				continue
			}
		}
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		return server.Shutdown(ctx)
	}
}

func run() error {
	input := flag.String("input", "", "open an existing text report")
	txt := flag.String("text", "", "save a text report, or - for stdout")
	html := flag.String("html", "", "save an offline interactive report")
	manual := flag.Bool("serve", false, "print a local URL instead of opening the browser")
	offline := flag.Bool("offline", false, "disable automatic checks and USB downloads")
	update := flag.Bool("refresh", false, "check GitHub before scanning")
	policy := flag.String("build-policy", "", "read installer metadata at this commit from a local data directory")
	regen := flag.String("build-catalog", "", "read git archive from stdin for the specified commit")
	day := flag.String("date", "", "UTC date for --build-catalog")
	flag.Parse()
	if *policy != "" {
		if flag.NArg() != 1 {
			return errors.New("expected one installer metadata directory")
		}
		return policyFromDir(*policy, flag.Arg(0))
	}
	if *regen != "" {
		c, e := parseArchive(os.Stdin, *regen, *day)
		if e != nil {
			return e
		}
		return json.NewEncoder(os.Stdout).Encode(c)
	}
	if flag.NArg() > 0 {
		if *input != "" || flag.NArg() > 1 {
			return errors.New("open one text report at a time")
		}
		*input = flag.Arg(0)
	}
	c, e := loadCatalog()
	if e != nil {
		return e
	}
	if *update && *offline {
		return errors.New("choose --offline or --refresh")
	}
	if *update {
		ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
		defer cancel()
		c, e = updateCatalog(ctx, c)
		if e != nil {
			return e
		}
	}
	inv, e := openFile(*input)
	if e != nil {
		return e
	}
	if *txt != "" || *html != "" {
		r := analyze(inv, c)
		if *txt != "" {
			if e := writeFile(*txt, r.Text); e != nil {
				return e
			}
		}
		if *html != "" {
			return writeFile(*html, render(r, true))
		}
		return nil
	}
	return serve(c, inv, *manual, *offline, newWizard(&officialWriter{}))
}
func main() {
	if err := run(); err != nil {
		alert(err.Error())
		os.Exit(1)
	}
}
