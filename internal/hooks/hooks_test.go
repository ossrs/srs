// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package hooks

import (
	"context"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"

	"srsx/internal/logger"
)

// A hook server that records each request's path and body, and answers each
// path with its reply, or {"code":0}.
type testHookServer struct {
	*httptest.Server

	lock     sync.Mutex
	requests []testHookRequest
	replies  map[string]testHookReply
}

type testHookRequest struct {
	path string
	body map[string]any
}

type testHookReply struct {
	status int
	body   string
}

func newTestHookServer(t *testing.T) *testHookServer {
	t.Helper()
	v := &testHookServer{replies: map[string]testHookReply{}}
	v.Server = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		var body map[string]any
		json.Unmarshal(b, &body)

		v.lock.Lock()
		v.requests = append(v.requests, testHookRequest{path: r.URL.Path, body: body})
		reply, ok := v.replies[r.URL.Path]
		v.lock.Unlock()

		if !ok {
			reply = testHookReply{body: `{"code":0}`}
		}
		if reply.status != 0 {
			w.WriteHeader(reply.status)
		}
		w.Write([]byte(reply.body))
	}))
	t.Cleanup(v.Close)
	return v
}

func (v *testHookServer) reply(path string, status int, body string) {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.replies[path] = testHookReply{status: status, body: body}
}

func (v *testHookServer) got() []testHookRequest {
	v.lock.Lock()
	defer v.lock.Unlock()
	return append([]testHookRequest(nil), v.requests...)
}

func (v *testHookServer) paths() string {
	var paths []string
	for _, r := range v.got() {
		paths = append(paths, r.path)
	}
	return strings.Join(paths, " ")
}

func (v *testHookServer) hooks() *Hooks {
	return New(v.URL+"/publish", v.URL+"/unpublish", v.URL+"/play", v.URL+"/stop")
}

func testRTMPClient(t *testing.T, typ, tcUrl, streamName string) *Client {
	t.Helper()
	ctx := logger.WithContext(context.Background())
	client, err := NewRTMPClient(ctx, "10.0.0.9:51000", typ, tcUrl, streamName)
	if err != nil {
		t.Fatalf("client: %+v", err)
	}
	return client
}

func testCheckBody(t *testing.T, body map[string]any, want map[string]any) {
	t.Helper()
	for key, value := range want {
		if body[key] != value {
			t.Errorf("%v %v = %v, want %v", body["action"], key, body[key], value)
		}
	}
}

// A player gets on_play, and its end on_stop, with the fields of an SRS hook:
// the client and its own stream, with the stream's query as the param.
func TestHooks_PlayerStartAndEnd(t *testing.T) {
	srv := newTestHookServer(t)
	client := testRTMPClient(t, "rtmp-play", "rtmp://127.0.0.1:1935/live", "livestream?token=abc")

	hooks := srv.hooks()
	if err := hooks.OnPlay(context.Background(), client); err != nil {
		t.Fatalf("on_play: %+v", err)
	}
	hooks.OnStop(context.Background(), client)
	hooks.OnStop(context.Background(), client)

	got := srv.got()
	if paths := srv.paths(); paths != "/play /stop" {
		t.Fatalf("hooks got %v, want /play /stop, once each", paths)
	}

	for i, action := range []string{"on_play", "on_stop"} {
		testCheckBody(t, got[i].body, map[string]any{
			"action": action, "client_id": client.ID, "type": "rtmp-play", "ip": "10.0.0.9",
			"vhost": "__defaultVhost__", "app": "live", "stream": "livestream",
			"tcUrl": "rtmp://127.0.0.1:1935/live", "param": "?token=abc", "stream_url": "/live/livestream",
		})
	}

	if client.ID == "" {
		t.Fatal("no client_id")
	}
}

// A publisher gets on_publish, and its end on_unpublish.
func TestHooks_PublisherStartAndEnd(t *testing.T) {
	srv := newTestHookServer(t)
	hooks := srv.hooks()

	client := testRTMPClient(t, "fmle-publish", "rtmp://127.0.0.1/live", "livestream")
	if err := hooks.OnPublish(context.Background(), client); err != nil {
		t.Fatalf("on_publish: %+v", err)
	}
	hooks.OnUnpublish(context.Background(), client)

	if paths := srv.paths(); paths != "/publish /unpublish" {
		t.Fatalf("hooks got %v, want /publish /unpublish", paths)
	}
	testCheckBody(t, srv.got()[0].body, map[string]any{"action": "on_publish", "type": "fmle-publish", "param": ""})
	testCheckBody(t, srv.got()[1].body, map[string]any{"action": "on_unpublish"})
}

// As SRS, a vhost parameter names the vhost, and without a stream query the
// tcUrl's is the param.
func TestHooks_RTMPClientTakesTheVhostAndTcUrlParam(t *testing.T) {
	client := testRTMPClient(t, "rtmp-play", "rtmp://127.0.0.1/live?vhost=a.com&token=x", "s1")
	if client.Vhost != "a.com" || client.App != "live" || client.Stream != "s1" || client.Param != "?vhost=a.com&token=x" || client.streamURL() != "a.com/live/s1" {
		t.Fatalf("client %+v, stream_url %v", client, client.streamURL())
	}
}

// The client of a stream URL, as the HTTP, WebRTC and SRT servers make it.
func TestHooks_NewClientOfStreamURL(t *testing.T) {
	client, err := NewClient(context.Background(), "[::1]:9000", "flv-play", "a.com/live/sub/s1", "http://a.com/live/sub", "token=1")
	if err != nil {
		t.Fatalf("client: %+v", err)
	}

	if client.IP != "::1" || client.Vhost != "a.com" || client.App != "live/sub" || client.Stream != "s1" || client.Param != "?token=1" {
		t.Fatalf("client %+v", client)
	}

	if _, err := NewClient(context.Background(), "1.2.3.4", "flv-play", "a.com/s1", "", ""); err == nil {
		t.Fatal("a stream URL with no app passed, want an error")
	}
}

// Every start URL is called in order; the first that refuses refuses the
// client, and the URLs after it are not called.
func TestHooks_StartRefusedByAnyURL(t *testing.T) {
	srv := newTestHookServer(t)
	srv.reply("/b", http.StatusOK, `{"code":403}`)
	hooks := New("", "", srv.URL+"/a "+srv.URL+"/b "+srv.URL+"/c", srv.URL+"/stop")

	client := testRTMPClient(t, "rtmp-play", "rtmp://127.0.0.1/live", "livestream")
	err := hooks.OnPlay(context.Background(), client)
	if err == nil || !strings.Contains(err.Error(), "code 403") {
		t.Fatalf("on_play: %v, want refused with code 403", err)
	}

	if paths := srv.paths(); paths != "/a /b" {
		t.Fatalf("hooks got %v, want /a /b", paths)
	}
}

// The reply is taken as SRS takes it.
func TestHooks_Replies(t *testing.T) {
	for _, c := range []struct {
		name   string
		status int
		body   string
		ok     bool
	}{
		{"code 0", http.StatusOK, `{"code":0}`, true},
		{"code 0 with data", http.StatusOK, `{"code":0,"data":{"x":1}}`, true},
		{"number 0", http.StatusOK, "0", true},
		{"created", http.StatusCreated, `{"code":0}`, true},
		{"code 1", http.StatusOK, `{"code":1}`, false},
		{"number 1", http.StatusOK, "1", false},
		{"empty", http.StatusOK, "", false},
		{"not json", http.StatusOK, "ok", false},
		{"no code", http.StatusOK, `{"msg":"ok"}`, false},
		{"server error", http.StatusInternalServerError, `{"code":0}`, false},
		{"forbidden", http.StatusForbidden, "0", false},
	} {
		t.Run(c.name, func(t *testing.T) {
			srv := newTestHookServer(t)
			srv.reply("/play", c.status, c.body)

			err := srv.hooks().OnPlay(context.Background(), testRTMPClient(t, "rtmp-play", "rtmp://127.0.0.1/live", "livestream"))
			if (err == nil) != c.ok {
				t.Fatalf("on_play: %v, want ok %v", err, c.ok)
			}
		})
	}
}

// A hook server that is down refuses the client.
func TestHooks_UnreachableRefuses(t *testing.T) {
	srv := newTestHookServer(t)
	hooks := srv.hooks()
	srv.Close()

	if err := hooks.OnPlay(context.Background(), testRTMPClient(t, "rtmp-play", "rtmp://127.0.0.1/live", "livestream")); err == nil {
		t.Fatal("on_play with a closed hook server passed, want refused")
	}
}

// An end hook that fails does not stop the URLs after it, and runs after the
// client's context is canceled.
func TestHooks_EndFailureCallsTheNext(t *testing.T) {
	srv := newTestHookServer(t)
	srv.reply("/a", http.StatusInternalServerError, "")
	hooks := New("", "", "", srv.URL+"/a "+srv.URL+"/b")

	ctx, cancel := context.WithCancel(context.Background())
	client := testRTMPClient(t, "rtmp-play", "rtmp://127.0.0.1/live", "livestream")
	if err := hooks.OnPlay(ctx, client); err != nil {
		t.Fatalf("on_play: %+v", err)
	}

	cancel()
	hooks.OnStop(ctx, client)

	if paths := srv.paths(); paths != "/a /b" {
		t.Fatalf("hooks got %v, want /a /b", paths)
	}
}

// Without URLs the hooks send nothing and allow every client.
func TestHooks_NoURLs(t *testing.T) {
	hooks := New("", " ", "", "")
	client := testRTMPClient(t, "rtmp-play", "rtmp://127.0.0.1/live", "livestream")
	if err := hooks.OnPlay(context.Background(), client); err != nil {
		t.Fatalf("on_play: %+v", err)
	}
	hooks.OnStop(context.Background(), client)
	hooks.OnUnpublish(context.Background(), nil)
}
