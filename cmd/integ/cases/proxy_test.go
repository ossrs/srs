// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"bytes"
	"context"
	"encoding/json"
	"flag"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/flv"
	"srs-integ/internal/mock"
	"srs-integ/internal/server"
)

// The proxy cases run the Go proxy, srs-proxy, between the clients and SRS
// origins. They take the proxy binary from -integ.proxy, or bin/srs-proxy of
// this repository, which make integ builds.
var flagProxy = flag.String("integ.proxy", "", "the srs-proxy binary of the proxy cases; default bin/srs-proxy of this repository")

// proxyBinary is the srs-proxy binary of the proxy cases. Windows runs only
// the Windows code of SRS, so its runner builds no proxy and the cases skip
// there.
func proxyBinary(t *testing.T) string {
	t.Helper()
	bin := *flagProxy
	if bin == "" {
		_, file, _, _ := runtime.Caller(0)
		bin = filepath.Join(filepath.Dir(file), "..", "..", "..", "bin", "srs-proxy")
	}

	if _, err := os.Stat(bin); err != nil {
		if runtime.GOOS == "windows" {
			t.Skip("the proxy cases run with the srs-proxy binary, which the Windows runner does not build")
		}
		t.Fatalf("no srs-proxy at %v: build it with make bin/srs-proxy, or set -integ.proxy", bin)
	}
	return bin
}

// proxyListeners are the Go proxy's listeners, each on a port of its own: it
// starts them all.
var proxyListeners = []string{"PROXY_RTMP_SERVER", "PROXY_HTTP_API", "PROXY_HTTP_SERVER", "PROXY_WEBRTC_SERVER", "PROXY_SRT_SERVER", "PROXY_SYSTEM_API"}

// proxyServer is a running srs-proxy, with each listener on a port of its own.
type proxyServer struct {
	ports map[string]int
}

// startProxy starts the proxy bin, with the memory load balancer unless env
// says another, and stops it when the group ends; its log is shown when the
// group fails.
func startProxy(t *testing.T, bin, name string, env map[string]string) *proxyServer {
	t.Helper()
	p := &proxyServer{ports: map[string]int{}}

	// The proxy serves its static files from a dir that must exist, by
	// default ./trunk/research of the repository.
	vars := append(os.Environ(), "PROXY_LOAD_BALANCER_TYPE=memory", "PROXY_STATIC_FILES="+t.TempDir())
	for _, k := range proxyListeners {
		p.ports[k] = server.ReservePort(t)
		vars = append(vars, k+"="+strconv.Itoa(p.ports[k]))
	}
	for k, v := range env {
		vars = append(vars, k+"="+v)
	}

	logPath := filepath.Join(t.TempDir(), name+".log")
	log, err := os.Create(logPath)
	if err != nil {
		t.Fatal(err)
	}

	cmd := exec.Command(bin)
	cmd.Env, cmd.Stdout, cmd.Stderr = vars, log, log
	if err := cmd.Start(); err != nil {
		log.Close()
		t.Fatalf("start the proxy %v: %v", bin, err)
	}

	done := make(chan struct{})
	go func() {
		cmd.Wait()
		close(done)
	}()

	t.Cleanup(func() {
		cmd.Process.Kill()
		<-done
		log.Close()
		if t.Failed() {
			proxyLogTo(t, name, logPath)
		}
	})

	// The proxy starts every listener before its system API.
	url := "http://" + srtLocal(p.ports["PROXY_SYSTEM_API"]) + "/api/v1/versions"
	deadline := time.Now().Add(5 * time.Second)
	for {
		select {
		case <-done:
			proxyLogTo(t, name, logPath)
			t.Fatalf("the proxy %v exited", name)
		default:
		}

		if res, err := httpClient.Get(url); err == nil {
			res.Body.Close()
			if res.StatusCode == http.StatusOK {
				return p
			}
		}
		if time.Now().After(deadline) {
			t.Fatalf("the proxy %v did not answer %v in 5s", name, url)
		}
		time.Sleep(20 * time.Millisecond)
	}
}

// proxyLogTo shows the last lines of a proxy's log.
func proxyLogTo(t *testing.T, name, path string) {
	b, err := os.ReadFile(path)
	if err != nil {
		t.Logf("the proxy %v log: %v", name, err)
		return
	}

	lines := strings.Split(strings.TrimRight(string(b), "\n"), "\n")
	if len(lines) > 40 {
		lines = lines[len(lines)-40:]
	}
	t.Logf("the proxy %v log, last %v lines:\n%v", name, len(lines), strings.Join(lines, "\n"))
}

// registrar is what register reports a failure to: a group or a case.
type registrar interface {
	Helper()
	Fatalf(format string, args ...any)
}

// register registers an origin with the proxy as id, as its heartbeat does:
// its RTMP, API, HTTP server and SRT ports on 127.0.0.1, those it listens
// on.
func (p *proxyServer) register(t registrar, origin *server.Server, id string) {
	t.Helper()
	ports := map[string]int{}
	for name, l := range map[string]server.Listener{"rtmp": server.RTMP, "api": server.HTTPAPI, "http": server.HTTPServer, "srt": server.SRT, "rtc": server.RTCUDP} {
		if port := origin.Ports[l]; port != 0 {
			ports[name] = port
		}
	}
	p.registerPorts(t, id, origin.PID(), ports)
}

// registerPorts registers an origin of a pid with the proxy as id, with its
// ports on 127.0.0.1 by the heartbeat's name for them, such as rtmp.
func (p *proxyServer) registerPorts(t registrar, id string, pid int, ports map[string]int) {
	t.Helper()
	v := map[string]any{"ip": "127.0.0.1", "server": id, "service": id, "pid": strconv.Itoa(pid), "device_id": id}
	for name, port := range ports {
		v[name] = []string{strconv.Itoa(port)}
	}

	body, err := json.Marshal(v)
	if err != nil {
		t.Fatalf("register %v: %v", id, err)
	}

	url := "http://" + srtLocal(p.ports["PROXY_SYSTEM_API"]) + "/api/v1/srs/register"
	res, err := httpClient.Post(url, "application/json", bytes.NewReader(body))
	if err != nil {
		t.Fatalf("register %v: %v", id, err)
	}
	defer res.Body.Close()

	var reply struct {
		Code int `json:"code"`
	}
	if err := json.NewDecoder(res.Body).Decode(&reply); err != nil || res.StatusCode != http.StatusOK || reply.Code != 0 {
		t.Fatalf("register %v: status %v, code %v, err %v", id, res.StatusCode, reply.Code, err)
	}
}

// proxyOriginOf is the origin that got a hook of a stream, such as the
// on_play of a player through the proxy, and the other one.
func proxyOriginOf(c *check.C, action, stream string, a, b *server.Server) (*server.Server, *server.Server) {
	c.Helper()
	deadline := time.Now().Add(check.Scaled(time.Second))
	for time.Now().Before(deadline) {
		if len(a.Hooks.Requests(mock.Match{Action: action, Stream: stream})) > 0 {
			return a, b
		}
		if len(b.Hooks.Requests(mock.Match{Action: action, Stream: stream})) > 0 {
			return b, a
		}
		time.Sleep(5 * time.Millisecond)
	}
	c.Fatalf("no origin got the %v of %v", action, stream)
	return nil, nil
}

// rtmpURL is the rtmp:// URL of a path on the proxy's RTMP listener.
func (p *proxyServer) rtmpURL(path string) string {
	return "rtmp://" + srtLocal(p.ports["PROXY_RTMP_SERVER"]) + "/" + path
}

// flvURL is the http:// URL of a path on the proxy's HTTP stream listener.
func (p *proxyServer) flvURL(path string) string {
	return "http://" + srtLocal(p.ports["PROXY_HTTP_SERVER"]) + "/" + path
}

// proxyFlvPlayer sends an HTTP-FLV request for a path on the proxy and
// returns the player, closed when the case ends.
func proxyFlvPlayer(c *check.C, proxy *proxyServer, path string) *flv.HTTPPlayer {
	c.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	p, err := flv.DialHTTP(ctx, proxy.flvURL(path), nil)
	c.Must(err, "dial the HTTP-FLV player")
	c.Cleanup(func() { p.Close() })
	return p
}
