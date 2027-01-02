// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io"
	"math/rand"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/flv"
	"srs-integ/internal/media"
	"srs-integ/internal/mock"
	"srs-integ/internal/report"
	"srs-integ/internal/rtmp"
	"srs-integ/internal/server"
)

// badPeers are destinations that never work, each in its own way, so the
// forwards to them stay in the states a good destination passes through fast.
type badPeers struct {
	// hung takes a connection and never answers the handshake, closer closes
	// it at once, stuck takes the publish and then stops reading, and nothing
	// listens on down.
	hung, closer, stuck net.Listener
	dest                *rtmp.Server

	down string

	mu      sync.Mutex
	conns   []net.Conn
	nnStuck int
}

func newBadPeers(t testing.TB) *badPeers {
	t.Helper()
	p := &badPeers{down: server.DownAddr(t)}
	var err error
	if p.dest, err = rtmp.NewServer(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(p.dest.Close)
	serve := func(fn func(conn net.Conn)) net.Listener {
		ln, err := net.Listen("tcp", "127.0.0.1:0")
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { ln.Close() })
		go func() {
			for {
				conn, err := ln.Accept()
				if err != nil {
					return
				}
				p.mu.Lock()
				p.conns = append(p.conns, conn)
				p.mu.Unlock()
				go fn(conn)
			}
		}()
		return ln
	}
	p.hung = serve(func(conn net.Conn) {})
	p.closer = serve(func(conn net.Conn) { conn.Close() })
	p.stuck = serve(func(conn net.Conn) {
		conn.(*net.TCPConn).SetReadBuffer(4096)
		to, err := net.Dial("tcp", p.dest.Addr())
		if err != nil {
			conn.Close()
			return
		}
		defer to.Close()
		go io.Copy(conn, to)
		// The handshake and the commands of a publish take 4kB, the rest is media.
		io.CopyN(to, conn, 20000)
		p.mu.Lock()
		p.nnStuck++
		p.mu.Unlock()
		time.Sleep(time.Minute)
	})
	t.Cleanup(func() {
		p.mu.Lock()
		defer p.mu.Unlock()
		for _, conn := range p.conns {
			conn.Close()
		}
	})
	return p
}

func (p *badPeers) stuckCount() int {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.nnStuck
}

// urls is a URL of each bad destination for a stream: hung, closed, refused,
// stuck and down.
func (p *badPeers) urls(stream string) []string {
	p.dest.Script(stream+"-refused", refusedBadName.send)
	return []string{
		"rtmp://" + p.hung.Addr().String() + "/live/" + stream + "-hung",
		"rtmp://" + p.closer.Addr().String() + "/live/" + stream + "-closer",
		"rtmp://" + p.dest.Addr() + "/live/" + stream + "-refused",
		"rtmp://" + p.stuck.Addr().String() + "/live/" + stream + "-stuck",
		"rtmp://" + p.down + "/live/" + stream + "-down",
	}
}

// publishPaced publishes tags at their own pace, and returns when all are sent.
func publishPaced(pub *rtmp.Client, tags []*media.FLVTag) error {
	start := time.Now()
	for _, tag := range tags {
		if d := time.Until(start.Add(time.Duration(tag.Timestamp) * time.Millisecond)); d > 0 {
			time.Sleep(d)
		}
		if err := pub.WriteTag(tag); err != nil {
			return err
		}
	}
	return nil
}

// TestTimer_Forward_StableStates changes, unpublishes and kicks while the
// forwards are in every state.
func TestTimer_Forward_StableStates(t *testing.T) {
	t.Parallel()
	d := forwardDest1(t)
	srs := forwardChangeServer(t)
	bad := newBadPeers(t)

	// Stuck removes a forward blocked in a send, since its destination stopped
	// reading, by a list, by the end of the stream, by a kick, and by both.
	for _, how := range []string{"Post", "Unpublish", "Kick", "PostAndKick"} {
		check.Case(t, "Stuck"+how, check.Timer, func(c *check.C) {
			stream := streamName(c)
			stuck, good := bad.urls(stream)[3], rtmpURL(d, "live/"+stream+"-good")
			scriptForwards(srs, stream, stuck)
			pub := publishOnly(c, rtmpURL(srs, "live/"+stream), rtmp.FMLE)
			h := waitHook(c, srs, "on_publish", stream)
			id := h.Field("stream_id")
			waitForwards(c, srs, id, []string{stuck}, "forwarding", check.Scaled(time.Second))
			c.Must(writeTags(pub, readTags(c, media.H264HighAAC, 0, 200*time.Millisecond)), "publish")
			n := bad.stuckCount()
			// More than a socket buffers, so the forwarder blocks.
			for i := range 100 {
				data := make([]byte, 200000)
				copy(data, []byte{0x17, 1, 0, 0, 0, 0, 3, 0x0d, 0x37, 0x65})
				c.Must(pub.WriteTag(&media.FLVTag{Type: rtmp.MsgVideo, Timestamp: uint32(1000 + i), Data: data}), "publish")
			}
			c.Check(until(forwardWait(), func() bool { return bad.stuckCount() > n }), "the destination never stopped reading")
			time.Sleep(check.Scaled(800 * time.Millisecond))

			start := time.Now()
			switch how {
			case "Post":
				c.CheckEqual(codeOf(forwardChange(c, srs, id, good)), 0, "the code")
				c.Check(time.Since(start) < check.Scaled(500*time.Millisecond), "the change took %v", time.Since(start))
				waitForwards(c, srs, id, []string{good}, "forwarding", forwardWait())
				return
			case "Unpublish":
				pub.Close()
			case "Kick":
				checkKicked(c, apiKick(c, srs, h.Field("client_id")))
			case "PostAndKick":
				done := make(chan int, 1)
				go func() { code, _ := postForwards(srs, id, []string{good}); done <- code }()
				checkKicked(c, apiKick(c, srs, h.Field("client_id")))
				code := <-done
				c.Check(code == 0 || code == 2048, "the code %d, want 0 or 2048", code)
			}
			waitHook(c, srs, "on_unpublish", stream)
			c.Check(until(check.Scaled(time.Second), func() bool { return len(forwardsOf(c, srs, id)) == 0 }), "forwards left %v", forwardsOf(c, srs, id))
			c.Check(time.Since(start) < check.Scaled(1500*time.Millisecond), "it took %v", time.Since(start))
		})
	}

	// KickInEveryState kicks during lists of good and bad destinations.
	for i := range 4 {
		check.Case(t, fmt.Sprintf("KickInEveryState%d", i), check.Timer, func(c *check.C) {
			stream, rnd := streamName(c), rand.New(rand.NewSource(int64(i)))
			all := append(forwardTargets(d, stream, 4), bad.urls(stream)...)
			scriptForwards(srs, stream)
			for round := range 10 {
				clientID, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
				code, err := postForwards(srs, streamID, all)
				c.CheckNoError(err, "post")
				c.CheckEqual(code, 0, "the code of the whole list")
				time.Sleep(time.Duration(rnd.Intn(60)) * time.Millisecond)
				var lists [][]string
				for range 12 {
					lists = append(lists, someOf(rnd, all))
				}
				wait := postAtOnce(c, srs, rnd, streamID, lists, 10*time.Millisecond)
				time.Sleep(time.Duration(rnd.Intn(10)) * time.Millisecond)
				checkKicked(c, apiKick(c, srs, clientID))
				for _, code := range wait() {
					c.Check(code == 0 || code == 2048, "round %d: the code %d", round, code)
				}
				waitHookCountOf(c, srs, mock.Match{Action: "on_unpublish", Stream: stream}, round+1)
				c.Check(len(forwardsOf(c, srs, streamID)) == 0, "round %d: forwards left", round)
				c.Check(srs.Alive(), "SRS is not alive: %v", srs.LogTail())
			}
			waitOnlyAt(c, d, all[:4], nil)
		})
	}

	// SelfAndLoop forwards a stream to itself, and two streams to each other:
	// SRS refuses the publish of a stream that has a publisher, and nothing
	// stops the streams. Then each list and kick still works.
	check.Case(t, "SelfAndLoop", check.Timer, func(c *check.C) {
		a, b := streamName(c)+"-a", streamName(c)+"-b"
		ua, ub := rtmpURL(srs, "live/"+a), rtmpURL(srs, "live/"+b)
		// b gives a back, so the forward of a makes a loop.
		scriptForwards(srs, b, ua)
		_, idA := publishForwarded(c, srs, "live/"+a, media.H264HighAAC, nil)
		c.CheckEqual(codeOf(forwardChange(c, srs, idA, ua, ub)), 0, "the code of a list with itself")
		h := waitHook(c, srs, "on_publish", b)
		idB := h.Field("stream_id")
		playForwarded(c, srs, "live/"+b)
		c.Check(until(forwardWait(), func() bool {
			self, back := forwardOf(forwardsOf(c, srs, idA), ua), forwardOf(forwardsOf(c, srs, idB), ua)
			return self != nil && back != nil && num(c, self, "err") != 0 && num(c, back, "err") != 0
		}), "the forwards to a live stream show no error: %v %v", forwardsOf(c, srs, idA), forwardsOf(c, srs, idB))

		for range 10 {
			// b is not live between two forwards of a.
			code := codeOf(forwardChange(c, srs, idB, ua, ub))
			c.Check(code == 0 || code == 2048, "the code of b is %d, want 0 or 2048", code)
			c.CheckEqual(codeOf(forwardChange(c, srs, idA, ua)), 0, "the code of a")
			c.CheckEqual(codeOf(forwardChange(c, srs, idA, ua, ub)), 0, "the code of a")
		}
		playForwarded(c, srs, "live/"+a)
		c.CheckEqual(codeOf(forwardChange(c, srs, idA)), 0, "the code of the empty list")
		c.Check(until(forwardWait(), func() bool {
			fwds, _ := apiList(c, srs, "forwards", "?count=1000")
			return !slices.ContainsFunc(fwds, func(f map[string]any) bool { return f["name"] == a || f["name"] == b })
		}), "forwards of the loop left")
		playForwarded(c, srs, "live/"+a)
	})

	// ClientLeaves closes the connection of the API client in the middle of
	// the body, and right after the request: SRS applies all of a list or
	// nothing, and the next list works.
	check.Case(t, "ClientLeaves", check.Timer, func(c *check.C) {
		stream := streamName(c)
		all := forwardTargets(d, stream, 3)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		changeTo(c, srs, streamID, all[0])
		list := append([]string{all[1]}, bad.urls(stream)...)
		body, err := json.Marshal(map[string]any{"urls": list})
		c.Must(err, "encode")
		send := func(part string) net.Conn {
			conn, err := net.Dial("tcp", srs.Addr(server.HTTPAPI))
			c.Must(err, "dial")
			fmt.Fprintf(conn, "POST /api/v1/forwards/?stream=%s HTTP/1.1\r\nHost: srs\r\nContent-Length: %d\r\n\r\n%s", streamID, len(body), part)
			return conn
		}
		for i := range 30 {
			send(string(body[:len(body)*i/30])).Close()
		}
		time.Sleep(check.Scaled(100 * time.Millisecond))
		waitForwards(c, srs, streamID, all[:1], "forwarding", forwardWait())

		for range 30 {
			conn := send(string(body))
			conn.(*net.TCPConn).SetLinger(0)
			conn.Close()
			code, err := postForwards(srs, streamID, all[2:])
			c.CheckNoError(err, "post")
			c.CheckEqual(code, 0, "the code")
		}

		// A body that comes slowly holds no lock: other lists are taken meanwhile.
		slow := send(string(body[:10]))
		defer slow.Close()
		changeTo(c, srs, streamID, all[0])
		slow.Write(body[10:])
		slow.SetReadDeadline(time.Now().Add(check.Scaled(time.Second)))
		res, err := http.ReadResponse(bufio.NewReader(slow), nil)
		c.Must(err, "read the answer")
		b, err := io.ReadAll(res.Body)
		c.Must(err, "read the answer")
		c.Check(strings.Contains(string(b), `"code":0`), "the answer %s", b)
		c.CheckEqual(len(forwardsOf(c, srs, streamID)), len(list), "the forwards of the slow body")
		changeTo(c, srs, streamID, all...)
	})
}

// TestTimer_Forward_StableMedia changes the forwards while the stream is
// recorded and played: none of them misses a frame.
func TestTimer_Forward_StableMedia(t *testing.T) {
	t.Parallel()
	d := forwardDest1(t)
	bad := newBadPeers(t)
	cfg := forwardServerConfig()
	cfg.ForwardBackend = true
	cfg.Listeners = append(slices.Clone(cfg.Listeners), server.HTTPServer)
	cfg = server.WithDVR(server.WithForward(cfg, server.Forward{}), server.DVR{Path: "./dvr/[stream].[timestamp].flv"})
	srs := server.Group(t, cfg)

	check.Case(t, "NoFrameLost", check.Timer, func(c *check.C) {
		stream, rnd := streamName(c), rand.New(rand.NewSource(1))
		kept := "rtmp://" + bad.dest.Addr() + "/live/" + stream + "-kept"
		scriptForwards(srs, stream, kept)
		pub := publishOnly(c, rtmpURL(srs, "live/"+stream), rtmp.FMLE)
		id := waitHook(c, srs, "on_publish", stream).Field("stream_id")
		waitForwards(c, srs, id, []string{kept}, "forwarding", check.Scaled(time.Second))
		player := playerOf(c, rtmpURL(srs, "live/"+stream))
		waitHook(c, srs, "on_play", stream)

		tags := readTags(c, media.H264HighAAC, 0, 5*time.Second)
		want := publishedOf(c, tags)
		sent := make(chan error, 1)
		go func() { sent <- publishPaced(pub, tags) }()

		all, changes := append(forwardTargets(d, stream, 4), bad.urls(stream)...), 0
		var err error
		for done := false; !done; changes++ {
			code, perr := postForwards(srs, id, append([]string{kept}, someOf(rnd, all)...))
			c.CheckNoError(perr, "post")
			c.CheckEqual(code, 0, "the code")
			select {
			case err = <-sent:
				done = true
			case <-time.After(20 * time.Millisecond):
			}
		}
		c.Must(err, "publish")
		c.Logf("%d changes", changes)

		var a flv.Analyzer
		c.Must(readUntil(player, &a, report.Until{VideoFrames: want.Video.Frames, AudioFrames: want.Audio.Frames}, check.Scaled(2*time.Second)), "play")
		checkPlayed(c, &a.Report, "h264", "aac")
		c.CheckEqual(a.Report.Video.Frames, want.Video.Frames, "the video frames of the player")

		var k flv.Analyzer
		c.Check(until(forwardWait(), func() bool {
			k = flv.Analyzer{}
			for _, tag := range bad.dest.Publications(stream + "-kept")[0].Tags() {
				c.Must(k.Add(tag), "analyze the kept forward")
			}
			return k.Report.Video != nil && k.Report.Video.Frames == want.Video.Frames && k.Report.Audio.Frames == want.Audio.Frames
		}), "the kept forward got %v, want %v", &k.Report, want)
		c.CheckEqual(len(bad.dest.Publications(stream+"-kept")), 1, "the publishes of the kept forward")

		pub.Close()
		r, _ := analyzeDvrFLV(c, dvrFiles(c, srs, stream, 1)[0])
		checkDvrMedia(c, r, want, "h264", "aac")
	})
}

// TestTimer_Forward_StableConfig changes the forwards of a server with a
// config file, which has two vhosts, and is reloaded.
func TestTimer_Forward_StableConfig(t *testing.T) {
	t.Parallel()
	d := forwardDest1(t)

	// TwoVhosts has the same app and stream on two vhosts: each list changes
	// only its own.
	check.Case(t, "TwoVhosts", check.Timer, func(c *check.C) {
		cfg := forwardServerConfig()
		cfg.ForwardBackend = true
		cfg.Vhost = "}\nvhost other.example {"
		srs := server.Group(c, server.WithForward(cfg, server.Forward{}))
		stream := streamName(c)
		all := forwardTargets(d, stream, 4)
		scriptForwards(srs, stream)
		_, id1 := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		pub2 := publishOnly(c, rtmpURL(srs, "live/"+stream+"?vhost=other.example"), rtmp.FMLE)
		h2 := waitHookCountOf(c, srs, mock.Match{Action: "on_publish", Stream: stream}, 2)[1]
		id2 := h2.Field("stream_id")
		c.CheckEqual(h2.Field("vhost"), "other.example", "the vhost of the second publish")
		c.Check(id1 != id2, "both streams have the id %v", id1)
		streamFile(c, pub2, media.Path(c, media.H264HighAAC), publishLead)
		changeTo(c, srs, id1, all[0], all[1])
		changeTo(c, srs, id2, all[2])
		waitForwards(c, srs, id1, all[:2], "forwarding", forwardWait())
		changeTo(c, srs, id1)
		waitForwards(c, srs, id2, all[2:3], "forwarding", forwardWait())
		changeTo(c, srs, id1, all[3])
		pub2.Close()
		c.Check(until(forwardWait(), func() bool { return len(forwardsOf(c, srs, id2)) == 0 }), "forwards of the closed stream left")
		waitForwards(c, srs, id1, all[3:], "forwarding", forwardWait())
	})

	// Reload removes the backend, turns forward off and sets it again while
	// lists are on their way: a list is refused when there is no backend, and
	// the running forwards go on until the stream ends.
	check.Case(t, "Reload", check.Timer, func(c *check.C) {
		cfg := forwardServerConfig()
		cfg.Vhost = "forward { enabled on; }"
		srs := server.Group(c, server.WithRawAPI(cfg, server.RawAPI{AllowReload: true}))
		file := filepath.Join(srs.Dir, "srs.conf")
		old, err := os.ReadFile(file)
		c.Must(err, "read the config")
		backend := "backend " + srs.Hooks.URL("/api/v1/forward") + ";"
		to := func(forward string) {
			c.Helper()
			text := strings.Replace(string(old), cfg.Vhost, forward, 1)
			c.Must(os.WriteFile(file, []byte(text), 0o644), "write the config")
			st := reload(c, srs, reloadFetch(c, srs).Rid)
			c.CheckEqual(st.Err, 0, "the error of the reload "+st.Msg)
		}
		on, off, none := "forward { enabled on; "+backend+" }", "forward { enabled off; "+backend+" }", ""

		to(on)
		stream := streamName(c)
		all := forwardTargets(d, stream, 3)
		scriptForwards(srs, stream, all[0])
		clientID, id := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, all[:1])
		for _, conf := range []string{none, off} {
			to(conf)
			c.CheckEqual(codeOf(forwardChange(c, srs, id, all[1])), 1100, "the code with the config "+conf)
			waitForwards(c, srs, id, all[:1], "forwarding", forwardWait())
			to(on)
			changeTo(c, srs, id, all[:2]...)
			changeTo(c, srs, id, all[0])
		}

		// Lists all the time across the reloads.
		stop, done := make(chan struct{}), make(chan struct{})
		go func() {
			defer close(done)
			rnd := rand.New(rand.NewSource(4))
			for {
				select {
				case <-stop:
					return
				case <-time.After(10 * time.Millisecond):
				}
				code, err := postForwards(srs, id, someOf(rnd, all))
				c.CheckNoError(err, "post")
				c.Check(code == 0 || code == 1100, "the code %d", code)
			}
		}()
		for _, conf := range []string{none, on} {
			to(conf)
		}
		close(stop)
		<-done
		changeTo(c, srs, id, all...)

		checkKicked(c, apiKick(c, srs, clientID))
		waitHook(c, srs, "on_unpublish", stream)
		waitOnlyAt(c, d, all, nil)
		c.Check(len(forwardsOf(c, srs, id)) == 0, "forwards left")
		c.Check(srs.Alive(), "SRS is not alive: %v", srs.LogTail())
	})
}
