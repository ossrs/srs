// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

// Package hooks calls the HTTP hooks of the proxy's clients, as SRS calls its
// http_hooks: on_publish and on_play before a client starts, which may refuse
// it, and on_unpublish and on_stop after it ends, with the same body and reply
// as SRS.
package hooks

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"path"
	"strings"
	"sync"
	"time"

	"srsx/internal/env"
	"srsx/internal/errors"
	"srsx/internal/logger"
	"srsx/internal/utils"
)

// How long a hook may take, as SRS waits for its own hooks.
const hookTimeout = 5 * time.Second

// A hook response is read up to this size.
const hookResponseLimit = 64 * 1024

// The default vhost of SRS, which a stream URL names when the client gives
// none.
const defaultVhost = "__defaultVhost__"

type Hooks struct {
	onPublish   []string
	onUnpublish []string
	onPlay      []string
	onStop      []string

	client *http.Client
}

// The hooks of the URLs, separated by spaces. A hook without URLs allows every
// client.
func New(onPublish, onUnpublish, onPlay, onStop string) *Hooks {
	return &Hooks{
		onPublish:   strings.Fields(onPublish),
		onUnpublish: strings.Fields(onUnpublish),
		onPlay:      strings.Fields(onPlay),
		onStop:      strings.Fields(onStop),
		client:      &http.Client{Timeout: hookTimeout},
	}
}

// The hooks of the PROXY_HOOKS_ON_* env.
func NewFromEnv(environment env.ProxyEnvironment) *Hooks {
	return New(environment.HooksOnPublish(), environment.HooksOnUnpublish(),
		environment.HooksOnPlay(), environment.HooksOnStop())
}

// A client of the proxy, as its hooks report it.
type Client struct {
	// The client's context ID.
	ID string
	IP string
	// The kind of client, as SRS names it, such as fmle-publish, rtmp-play,
	// flv-play, ts-play, hls-play, rtc-publish, rtc-play, srt-publish or
	// srt-play. A type that ends with -publish is a publisher.
	Type   string
	Vhost  string
	App    string
	Stream string
	TcUrl  string
	// The query of the client's URL, with its leading ?, or empty.
	Param string

	ended sync.Once
}

// A client of a stream URL, such as __defaultVhost__/live/livestream or
// a.com/live/livestream, with the query of its URL, which has no leading ?.
func NewClient(ctx context.Context, ip, typ, streamURL, tcUrl, query string) (*Client, error) {
	vhost, appStream, ok := strings.Cut(streamURL, "/")
	if !ok || vhost == "" {
		vhost, appStream = defaultVhost, strings.TrimPrefix(streamURL, "/")
	}

	app, stream := path.Dir(appStream), path.Base(appStream)
	if app == "." || app == "/" || stream == "." || stream == "/" {
		return nil, errors.Errorf("no app or stream in %v", streamURL)
	}

	param := ""
	if query != "" {
		param = "?" + query
	}

	return &Client{
		ID: logger.ContextID(ctx), IP: remoteIP(ip), Type: typ,
		Vhost: vhost, App: app, Stream: stream, TcUrl: tcUrl, Param: param,
	}, nil
}

// A client of an RTMP tcUrl and stream name. Like SRS, a vhost in the query
// names the vhost, and the stream's query is the param, else the tcUrl's.
func NewRTMPClient(ctx context.Context, ip, typ, tcUrl, streamName string) (*Client, error) {
	streamURL, err := utils.BuildRTMPStreamURL(tcUrl, streamName)
	if err != nil {
		return nil, errors.Wrapf(err, "stream %v/%v", tcUrl, streamName)
	}

	_, query, _ := strings.Cut(streamName, "?")
	if query == "" {
		_, query, _ = strings.Cut(tcUrl, "?")
	}

	return NewClient(ctx, ip, typ, streamURL, tcUrl, query)
}

// The IP of a host:port address, or the address when it has no port.
func remoteIP(addr string) string {
	if host, _, err := net.SplitHostPort(addr); err == nil {
		return host
	}
	return addr
}

func (v *Client) IsPublisher() bool {
	return strings.HasSuffix(v.Type, "-publish")
}

// The stream URL of SRS: the app and the stream, after the vhost when it is not
// the default one.
func (v *Client) streamURL() string {
	sid := "/" + v.App + "/" + v.Stream
	if v.Vhost != defaultVhost {
		sid = v.Vhost + sid
	}
	return sid
}

// Calls on_publish before a publisher starts: an error refuses it.
func (v *Hooks) OnPublish(ctx context.Context, client *Client) error {
	return v.start(ctx, "on_publish", v.onPublish, client)
}

// Calls on_unpublish after a publisher ends, once. A nil client gets none.
func (v *Hooks) OnUnpublish(ctx context.Context, client *Client) {
	v.end(ctx, "on_unpublish", v.onUnpublish, client)
}

// Calls on_play before a player starts: an error refuses it.
func (v *Hooks) OnPlay(ctx context.Context, client *Client) error {
	return v.start(ctx, "on_play", v.onPlay, client)
}

// Calls on_stop after a player ends, once. A nil client gets none.
func (v *Hooks) OnStop(ctx context.Context, client *Client) {
	v.end(ctx, "on_stop", v.onStop, client)
}

func (v *Hooks) start(ctx context.Context, action string, urls []string, client *Client) error {
	for _, url := range urls {
		if err := v.post(ctx, url, action, client); err != nil {
			return errors.Wrapf(err, "%v %v", action, url)
		}
	}
	return nil
}

func (v *Hooks) end(ctx context.Context, action string, urls []string, client *Client) {
	if client == nil {
		return
	}

	// The end may come after the client's context is canceled.
	ctx = context.WithoutCancel(ctx)
	client.ended.Do(func() {
		for _, url := range urls {
			if err := v.post(ctx, url, action, client); err != nil {
				logger.Warn(ctx, "Hook %v %v ignored, %+v", action, url, err)
			}
		}
	})
}

type hookRequest struct {
	Action    string `json:"action"`
	ClientID  string `json:"client_id"`
	Type      string `json:"type"`
	IP        string `json:"ip"`
	Vhost     string `json:"vhost"`
	App       string `json:"app"`
	Stream    string `json:"stream"`
	TcUrl     string `json:"tcUrl"`
	Param     string `json:"param"`
	StreamURL string `json:"stream_url"`
}

// Posts the hook, and accepts the reply as SRS does: HTTP 200 or 201, with the
// body 0 or a JSON object whose code is 0.
func (v *Hooks) post(ctx context.Context, url, action string, client *Client) error {
	body, err := json.Marshal(&hookRequest{
		Action: action, ClientID: client.ID, Type: client.Type, IP: client.IP,
		Vhost: client.Vhost, App: client.App, Stream: client.Stream,
		TcUrl: client.TcUrl, Param: client.Param, StreamURL: client.streamURL(),
	})
	if err != nil {
		return errors.Wrapf(err, "marshal")
	}

	r, err := http.NewRequestWithContext(ctx, http.MethodPost, url, bytes.NewReader(body))
	if err != nil {
		return errors.Wrapf(err, "new request")
	}
	r.Header.Set("Content-Type", "application/json")

	res, err := v.client.Do(r)
	if err != nil {
		return errors.Wrapf(err, "post")
	}
	defer res.Body.Close()

	b, err := io.ReadAll(io.LimitReader(res.Body, hookResponseLimit))
	if err != nil {
		return errors.Wrapf(err, "read response")
	}

	if res.StatusCode != http.StatusOK && res.StatusCode != http.StatusCreated {
		return errors.Errorf("status %v, response %v", res.StatusCode, string(b))
	}
	return checkResponse(b)
}

func checkResponse(b []byte) error {
	reply := strings.TrimSpace(string(b))
	if reply == "0" {
		return nil
	}

	var obj struct {
		Code *int64 `json:"code"`
	}
	if reply == "" || reply[0] != '{' || json.Unmarshal([]byte(reply), &obj) != nil {
		return errors.Errorf("response %q, want 0 or a JSON object with code 0", reply)
	}

	if obj.Code == nil {
		return errors.Errorf("response %q has no code", reply)
	}
	if *obj.Code != 0 {
		return errors.Errorf("response code %v, %v", *obj.Code, reply)
	}
	return nil
}
