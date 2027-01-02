// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"math/rand"
	"net"
	"net/http"
	"slices"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/media"
	"srs-integ/internal/mock"
	"srs-integ/internal/report"
	"srs-integ/internal/rtmp"
	"srs-integ/internal/server"
	"srs-integ/internal/srt"
)

// postForwards posts a list from a goroutine of a case, and returns the code of
// the answer.
func postForwards(srs *server.Server, streamID string, urls []string) (int, error) {
	body, err := json.Marshal(map[string]any{"urls": append([]string{}, urls...)})
	if err != nil {
		return 0, err
	}
	res, err := httpClient.Post(srs.APIURL("/api/v1/forwards/?stream="+streamID), "application/json", strings.NewReader(string(body)))
	if err != nil {
		return 0, err
	}
	defer res.Body.Close()
	b, err := io.ReadAll(res.Body)
	if err != nil {
		return 0, err
	}
	code := codeOf(apiReply{body: b})
	if code < 0 {
		return 0, fmt.Errorf("answer %q, want a code", b)
	}
	return code, nil
}

// postAtOnce posts the lists at the same time, each after a random delay up to
// spread, and returns the codes once all are answered.
func postAtOnce(c *check.C, srs *server.Server, rnd *rand.Rand, streamID string, lists [][]string, spread time.Duration) (wait func() []int) {
	codes := make([]int, len(lists))
	var wg sync.WaitGroup
	for i, urls := range lists {
		delay := time.Duration(rnd.Int63n(int64(spread) + 1))
		wg.Add(1)
		go func() {
			defer wg.Done()
			time.Sleep(delay)
			code, err := postForwards(srs, streamID, urls)
			c.CheckNoError(err, "post a list")
			codes[i] = code
		}()
	}
	return func() []int { wg.Wait(); return codes }
}

// someOf is each URL or not, at random.
func someOf(rnd *rand.Rand, urls []string) []string {
	var some []string
	for _, u := range urls {
		if rnd.Intn(2) == 0 {
			some = append(some, u)
		}
	}
	return some
}

// forwardTargets is n paths on a destination for the forwards of a stream.
func forwardTargets(d *server.Server, stream string, n int) []string {
	var urls []string
	for i := range n {
		urls = append(urls, rtmpURL(d, fmt.Sprintf("live/%s-%d", stream, i)))
	}
	return urls
}

// waitOnlyAt waits until a destination has the streams of want published, and
// no other of all.
func waitOnlyAt(c *check.C, d *server.Server, all, want []string) {
	c.Helper()
	var wrong []string
	c.Check(until(forwardWait(), func() bool {
		wrong = nil
		for _, u := range all {
			path := strings.TrimPrefix(u, rtmpURL(d, ""))
			if published, _ := streamState(c, d, path); published != slices.Contains(want, u) {
				wrong = append(wrong, path)
			}
		}
		return len(wrong) == 0
	}), "the destination is wrong about %v, want only %v published", wrong, want)
}

// TestTimer_Forward_ChangeCallback checks the change together with on_forward:
// the callback gives the list of each publish, and the API changes it until
// the publisher leaves.
func TestTimer_Forward_ChangeCallback(t *testing.T) {
	t.Parallel()
	d1, d2 := forwardDest1(t), forwardDest2(t)
	srs := forwardChangeServer(t)

	// kick deletes the publisher and waits until the stream is unpublished.
	kick := func(c *check.C, stream, clientID string, n int) {
		c.Helper()
		checkKicked(c, apiKick(c, srs, clientID))
		waitHookCountOf(c, srs, mock.Match{Action: "on_unpublish", Stream: stream}, n)
	}

	// RepublishUsesCallback changes the list while the backend keeps its own:
	// SRS doesn't store the changed list, so the next publish has the
	// backend's again.
	check.Case(t, "RepublishUsesCallback", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		clientID, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		changeTo(c, srs, streamID, b)
		waitHook(c, d1, "on_unpublish", stream+"-a")

		kick(c, stream, clientID, 1)
		waitHook(c, d2, "on_unpublish", stream+"-b")
		publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		playForwarded(c, d1, "live/"+stream+"-a")
		c.CheckEqual(len(publishesOf(d2, stream+"-b")), 1, "publishes of the url only the API gave")
	})

	// EachPublishHasBoth publishes three times: each time the callback gives
	// another list, and the API changes it to one more.
	check.Case(t, "EachPublishHasBoth", check.Timer, func(c *check.C) {
		stream := streamName(c)
		all := forwardTargets(d1, stream, 4)
		for i := range 3 {
			scriptForwards(srs, stream, all[i])
			clientID, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{all[i]})
			before := ids(forwardsOf(c, srs, streamID))
			after := changeTo(c, srs, streamID, all[i], all[i+1])
			c.Check(slices.Contains(ids(after), before[0]), "the forwards %v, want the callback's %v kept", after, before)
			waitOnlyAt(c, d1, all, all[i:i+2])

			kick(c, stream, clientID, i+1)
			waitOnlyAt(c, d1, all, nil)
		}
		c.CheckEqual(len(srs.Hooks.Requests(mock.Match{Action: "on_forward", Stream: stream})), 3, "on_forward requests")
	})

	// NotLive sends a list to a stream after its publisher left: SRS refuses
	// it. The id of the next on_forward works.
	check.Case(t, "NotLive", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		clientID, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		kick(c, stream, clientID, 1)
		for _, urls := range [][]string{{a}, {b}, {}} {
			c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urls...)), 2048, "the code after the publisher left")
		}
		checkNoForward(c, d2, stream+"-b", "a change after the publisher left")

		_, streamID = publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		changeTo(c, srs, streamID, b)
	})

	// BackendFails fails the republish by the backend: SRS refuses the
	// publisher, and a list for it too. Once the backend is back, both work.
	check.Case(t, "BackendFails", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		clientID, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		kick(c, stream, clientID, 1)

		srs.Hooks.Script(mock.Match{Action: "on_forward", Stream: stream}, mock.HTTPError(500))
		checkRefused(c, rtmpHookTarget("rtmp", "on_forward", false, true).try(c, srs, stream, hookWait()), "closed")
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, b)), 2048, "the code after the backend's error")
		c.Check(len(forwardsOf(c, srs, streamID)) == 0, "forwards after the backend's error, want none")

		scriptForwards(srs, stream, a)
		_, streamID = publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		changeTo(c, srs, streamID, a, b)
	})

	// ManyDuringCallback sends five lists while the callback runs: SRS
	// refuses each at once, and the forwards are those of the callback.
	check.Case(t, "ManyDuringCallback", check.Timer, func(c *check.C) {
		stream := streamName(c)
		all := forwardTargets(d1, stream, 6)
		release := make(chan struct{})
		srs.Hooks.Script(mock.Match{Action: "on_forward", Stream: stream}, forwardTo(all[0]).Until(release))
		go func() {
			defer close(release)
			streamID := waitHook(c, srs, "on_forward", stream).Field("stream_id")
			lists := [][]string{{all[1]}, {all[2]}, all[3:], all, nil}
			codes := postAtOnce(c, srs, rand.New(rand.NewSource(1)), streamID, lists, 0)()
			c.CheckEqual(codes, []int{2048, 2048, 2048, 2048, 2048}, "the codes during the callback")
		}()
		publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, all[:1])
		waitOnlyAt(c, d1, all, all[:1])
		for _, u := range all[1:] {
			c.CheckEqual(len(publishesOf(d1, u[strings.LastIndex(u, "/")+1:])), 0, "publishes of "+u)
		}
	})

	// InOnPublish and InOnUnpublish send a list from the handler of another
	// callback, before it answers: the stream is not live, so SRS refuses it,
	// and neither waits for the other.
	check.Case(t, "InOnPublish", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		release := make(chan struct{})
		srs.Hooks.Script(mock.Match{Action: "on_publish", Stream: stream}, mock.OK().Until(release))
		go func() {
			defer close(release)
			code, err := postForwards(srs, waitHook(c, srs, "on_publish", stream).Field("stream_id"), []string{b})
			c.CheckNoError(err, "post in on_publish")
			c.CheckEqual(code, 2048, "the code in on_publish")
		}()
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		changeTo(c, srs, streamID, b)
	})

	check.Case(t, "InOnUnpublish", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		clientID, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		release := make(chan struct{})
		srs.Hooks.Script(mock.Match{Action: "on_unpublish", Stream: stream}, mock.OK().Until(release))
		func() {
			defer close(release)
			checkKicked(c, apiKick(c, srs, clientID))
			waitHook(c, srs, "on_unpublish", stream)
			c.CheckEqual(codeOf(forwardChange(c, srs, streamID, a, b)), 2048, "the code in on_unpublish")
			c.Check(len(forwardsOf(c, srs, streamID)) == 0, "forwards in on_unpublish, want none")
		}()
		waitHook(c, d1, "on_unpublish", stream+"-a")
		checkNoForward(c, d2, stream+"-b", "a change in on_unpublish")
	})

	// LeavesDuringCallback closes the publisher while the callback runs:
	// after the answer, nothing of it is left.
	check.Case(t, "LeavesDuringCallback", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		release := make(chan struct{})
		srs.Hooks.Script(mock.Match{Action: "on_forward", Stream: stream}, forwardTo(a).Until(release))
		pub := dialRTMP(c, rtmpURL(srs, "live/"+stream), nil)
		go pub.Publish(context.Background(), rtmp.FMLE)
		streamID := waitHook(c, srs, "on_forward", stream).Field("stream_id")
		pub.Close()
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, b)), 2048, "the code during the callback")
		close(release)

		waitHook(c, srs, "on_unpublish", stream)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, b)), 2048, "the code after the publisher left")
		c.Check(len(forwardsOf(c, srs, streamID)) == 0, "forwards after the publisher left, want none")
		waitOnlyAt(c, d1, []string{a}, nil)
		checkNoForward(c, d2, stream+"-b", "a change for a publisher that left")
	})

	// CallbackGivesUrlTwice answers a URL twice: it is one forward, as in a
	// list of the API, and the same list of the API keeps it.
	check.Case(t, "CallbackGivesUrlTwice", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a := rtmpURL(d1, "live/"+stream)
		scriptForwards(srs, stream, a, a)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		before := ids(forwardsOf(c, srs, streamID))
		c.CheckEqual(ids(changeTo(c, srs, streamID, a)), before, "the forward after the same list")
		playForwarded(c, d1, "live/"+stream)
		c.CheckEqual(len(publishesOf(d1, stream)), 1, "publishes of the url")
	})
}

// TestTimer_Forward_ChangeTrouble changes forwards whose destination doesn't
// work, and sends lists SRS must refuse or survive.
func TestTimer_Forward_ChangeTrouble(t *testing.T) {
	t.Parallel()
	d1 := forwardDest1(t)
	srs := forwardChangeServer(t)
	dest, err := rtmp.NewServer()
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(dest.Close)
	urlOf := func(stream string) string { return "rtmp://" + dest.Addr() + "/live/" + stream }

	// RemoveHung removes a forward whose destination took the connection and
	// then says nothing: the change is answered at once and closes it, and
	// the other forward of the stream never stops.
	check.Case(t, "RemoveHung", check.Timer, func(c *check.C) {
		ln, err := net.Listen("tcp", "127.0.0.1:0")
		c.Must(err, "listen")
		c.Cleanup(func() { ln.Close() })
		opened, closed := make(chan struct{}, 8), make(chan struct{}, 8)
		go func() {
			for {
				conn, err := ln.Accept()
				if err != nil {
					return
				}
				opened <- struct{}{}
				go func() {
					defer conn.Close()
					io.Copy(io.Discard, conn)
					closed <- struct{}{}
				}()
			}
		}()
		within := func(ch chan struct{}, what string) {
			c.Helper()
			select {
			case <-ch:
			case <-time.After(check.Scaled(time.Second)):
				c.Fatalf("the destination's connection is not %s", what)
			}
		}

		stream := streamName(c)
		good, hung := rtmpURL(d1, "live/"+stream), "rtmp://"+ln.Addr().String()+"/live/"+stream
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, good, hung)), 0, "the code of the change")
		within(opened, "open")
		c.Check(until(forwardWait(), func() bool {
			return forwardOf(forwardsOf(c, srs, streamID), good)["state"] == "forwarding"
		}), "the other forward doesn't forward")
		fwds := forwardsOf(c, srs, streamID)
		c.CheckEqual(forwardOf(fwds, hung)["state"], "connecting", "the state of the hung forward")

		start := time.Now()
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, good)), 0, "the code of the change that removes it")
		c.Check(time.Since(start) < check.Scaled(time.Second), "the change took %v", time.Since(start))
		within(closed, "closed")
		c.CheckEqual(ids(forwardsOf(c, srs, streamID)), []string{forwardOf(fwds, good)["id"].(string)}, "the forwards left")
		playForwarded(c, d1, "live/"+stream)
	})

	// RemoveRefused removes a forward that waits to retry: the destination
	// gets no more publishes.
	check.Case(t, "RemoveRefused", check.Timer, func(c *check.C) {
		stream := streamName(c)
		dest.Script(stream, refusedBadName.send)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urlOf(stream))), 0, "the code of the change")
		waitForwards(c, srs, streamID, []string{urlOf(stream)}, "retrying", forwardWait())

		changeTo(c, srs, streamID)
		time.Sleep(forwardNoRetry)
		c.CheckEqual(len(dest.Publications(stream)), 1, "publishes of the removed forward")
	})

	// KeepRefused sends the same URL again while its forward waits to retry,
	// with one more: the forward stays as it is, its error too, and retries
	// at its own time.
	check.Case(t, "KeepRefused", check.Timer, func(c *check.C) {
		stream := streamName(c)
		dest.Script(stream, refuseFirst(refusedBadName))
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urlOf(stream))), 0, "the code of the change")
		before := waitForwards(c, srs, streamID, []string{urlOf(stream)}, "retrying", forwardWait())[0]

		good := rtmpURL(d1, "live/"+stream)
		for range 3 {
			c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urlOf(stream), good)), 0, "the code of the change that keeps it")
		}
		after := forwardOf(forwardsOf(c, srs, streamID), urlOf(stream))
		for _, k := range []string{"id", "state", "state_at", "err", "msg"} {
			c.CheckEqual(after[k], before[k], "the refused forward's "+k)
		}
		checkForwardError(c, after, 2058, "code=2058(PublishRefused)")

		ps := waitPublications(c, dest, stream, 2)
		wait := ps[1].At.Sub(ps[0].At)
		c.Check(wait >= forwardRetryAfter, "the retry came after %v, want 3s", wait)
		fwds := waitForwards(c, srs, streamID, []string{urlOf(stream), good}, "forwarding", forwardWait())
		c.CheckEqual(forwardOf(fwds, urlOf(stream))["id"], before["id"], "the id after the retry")
		checkForwardError(c, forwardOf(fwds, urlOf(stream)), 0, "Success")
	})

	// RetryNow removes a refused forward and adds it again: the new one
	// connects at once, not after the 3s of a retry.
	check.Case(t, "RetryNow", check.Timer, func(c *check.C) {
		stream := streamName(c)
		dest.Script(stream, refuseFirst(refusedBadName))
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urlOf(stream))), 0, "the code of the change")
		before := waitForwards(c, srs, streamID, []string{urlOf(stream)}, "retrying", forwardWait())

		changeTo(c, srs, streamID)
		after := changeTo(c, srs, streamID, urlOf(stream))
		c.Check(ids(after)[0] != ids(before)[0], "the new forward has the id of the old one")
		checkForwardError(c, after[0], 0, "Success")
		ps := dest.Publications(stream)
		if c.CheckEqual(len(ps), 2, "publishes") {
			c.Check(ps[1].At.Sub(ps[0].At) < forwardRetryAfter, "the new forward came after %v", ps[1].At.Sub(ps[0].At))
		}
	})

	// RequestForms sends the change in the other ways a client may: a body of
	// no known length, a path with no slash at the end, and more fields.
	check.Case(t, "RequestForms", check.Timer, func(c *check.C) {
		stream := streamName(c)
		all := forwardTargets(d1, stream, 3)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		for i, tc := range []struct{ name, path, body string }{
			{"a chunked body", "/api/v1/forwards/?stream=", `{"urls":["%s"]}`},
			{"no slash at the end", "/api/v1/forwards?stream=", `{"urls":["%s"]}`},
			{"more fields and spaces", "/api/v1/forwards/?a=b&stream=", " {\n \"token\": \"x\", \"urls\": [ \"%s\" ], \"n\": 1 }\n"},
		} {
			var body io.Reader = strings.NewReader(fmt.Sprintf(tc.body, all[i]))
			if i == 0 {
				body = io.MultiReader(body)
			}
			req, err := http.NewRequest(http.MethodPost, srs.APIURL(tc.path+streamID), body)
			c.Must(err, "request")
			c.CheckEqual(codeOf(apiDo(c, httpClient, req)), 0, "the code of "+tc.name)
			waitForwards(c, srs, streamID, all[i:i+1], "forwarding", forwardWait())
		}
	})

	// OtherRequests sends requests that are no change: none stops a forward,
	// not even a POST that JSONP makes of a GET, which has no body.
	check.Case(t, "OtherRequests", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a := rtmpURL(d1, "live/"+stream)
		scriptForwards(srs, stream, a)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		id := ids(forwardsOf(c, srs, streamID))[0]
		send := func(method, path string) apiReply {
			req, err := http.NewRequest(method, srs.APIURL(path), strings.NewReader(`{"urls":[]}`))
			c.Must(err, "request")
			return apiDo(c, httpClient, req)
		}
		for _, r := range [][2]string{
			{http.MethodPost, "/api/v1/forwards/" + id}, {http.MethodPut, "/api/v1/forwards/" + id}, {http.MethodDelete, "/api/v1/forwards/" + id},
			{http.MethodPut, "/api/v1/forwards/?stream=" + streamID}, {http.MethodDelete, "/api/v1/forwards/?stream=" + streamID},
		} {
			c.CheckEqual(send(r[0], r[1]).status, http.StatusMethodNotAllowed, "the status of "+r[0]+" "+r[1])
		}
		for _, q := range []string{"", "?stream=", "?stream=vid-none", "?id=" + streamID, "?stream=" + stream, "?stream=live/" + stream} {
			c.CheckEqual(codeOf(send(http.MethodPost, "/api/v1/forwards/"+q)), 2048, "the code of a POST with the query "+q)
		}
		jsonp := apiFetch(c, srs, "/api/v1/forwards/?callback=cb&method=POST&stream="+streamID)
		c.Check(strings.Contains(string(jsonp.body), "3052"), "the answer of a JSONP POST %s, want 3052", jsonp.body)

		c.CheckEqual(ids(forwardsOf(c, srs, streamID)), []string{id}, "the forwards after the requests")
		playForwarded(c, d1, "live/"+stream)
	})

	// OnlyPlayer sends a list to a stream that has a player and no publisher.
	check.Case(t, "OnlyPlayer", check.Timer, func(c *check.C) {
		stream := streamName(c)
		playerOf(c, rtmpURL(srs, "live/"+stream))
		streamID := waitHook(c, srs, "on_play", stream).Field("stream_id")
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, rtmpURL(d1, "live/"+stream))), 2048, "the code of a stream with no publisher")
		checkNoForward(c, d1, stream, "a change of a stream with no publisher")

		publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		changeTo(c, srs, waitHook(c, srs, "on_forward", stream).Field("stream_id"), rtmpURL(d1, "live/"+stream))
	})

	// BadBodies sends bodies that have no list of URLs: nothing changes.
	check.Case(t, "BadBodies", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a := rtmpURL(d1, "live/"+stream)
		scriptForwards(srs, stream, a)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		before := ids(forwardsOf(c, srs, streamID))
		for _, body := range []string{
			"", "{}", "[]", "null", "1", "urls", `["` + a + `"]`, `{"urls":`, `{"urls":["` + a,
			`{"urls":null}`, `{"urls":1}`, `{"urls":"` + a + `"}`, `{"urls":{"0":"` + a + `"}}`, `{"url":["` + a + `"]}`,
			`{"urls":[1]}`, `{"urls":[null]}`, `{"urls":[["` + a + `"]]}`, `{"urls":[{"url":"` + a + `"}]}`, `{"urls":["` + a + `",1]}`,
		} {
			c.CheckEqual(codeOf(forwardPost(c, srs, streamID, body)), 3052, "the code of the body "+body)
		}
		c.CheckEqual(ids(forwardsOf(c, srs, streamID)), before, "the forwards after the bad bodies")
		playForwarded(c, d1, "live/"+stream)
	})

	// BadUrls sends lists with a URL SRS can't forward to, next to a good
	// one: nothing changes, and the good one doesn't start.
	check.Case(t, "BadUrls", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d1, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		before := ids(forwardsOf(c, srs, streamID))
		for _, bad := range []string{
			"", " ", "live", "/live/s", "127.0.0.1/live/s", "rtmp:", "rtmp://", "rtmp:///live/s", "rtmp://127.0.0.1", "rtmp://127.0.0.1/",
			"rtmps://127.0.0.1/live/s", "http://127.0.0.1/live/s.flv", "srt://127.0.0.1:10080?streamid=live/s", "file:///tmp/s.flv",
		} {
			c.CheckEqual(codeOf(forwardChange(c, srs, streamID, bad)), 1100, fmt.Sprintf("the code of %q", bad))
			c.CheckEqual(codeOf(forwardChange(c, srs, streamID, b, bad)), 1100, fmt.Sprintf("the code of %q after a good url", bad))
		}
		c.CheckEqual(ids(forwardsOf(c, srs, streamID)), before, "the forwards after the bad urls")
		checkNoForward(c, d1, stream+"-b", "the good url of a refused list")
	})

	// OddUrls sends URLs that no server serves, as a user may type: SRS takes
	// or refuses each, goes on, and the next list replaces them. It has its own
	// server, since the lookup of a wrong host name blocks the whole server.
	check.Case(t, "OddUrls", check.Timer, func(c *check.C) {
		srs := forwardChangeOwn(c)
		stream := streamName(c)
		a, base := rtmpURL(d1, "live/"+stream), rtmpURL(d1, "")
		scriptForwards(srs, stream, a)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})
		kept := ids(forwardsOf(c, srs, streamID))
		for _, odd := range []string{
			base + "live/" + strings.Repeat("s", 70000), base + strings.Repeat("a", 70000) + "/s",
			base + "live/\x00s", base + "live/流?k=v&&=,;", base + "//", base + "live/s#f?a/b", base + "live...vhost...v/s",
			"rtmp://127.0.0.1:99999/live/s", "rtmp://127.0.0.1:0/live/s", "rtmp://127.0.0.1:-1/live/s", "rtmp://127.0.0.1:port/live/s",
			"rtmp://:/live/s", "rtmp://:::/live/s", "rtmp://[/live/s", "rtmp://[]:1/live/s", "rtmp://]:1/live/s", "rtmp://a@b@c/live/s", "rtmp://127.0.0.1/?vhost=",
		} {
			code := codeOf(forwardChange(c, srs, streamID, a, odd))
			c.Check(code == 0 || code == 1100, "the code of %.60q is %d, want 0 or 1100", odd, code)
			time.Sleep(20 * time.Millisecond)
		}
		c.CheckEqual(ids(changeTo(c, srs, streamID, a)), kept, "the forward in every list")
		c.Check(srs.Alive(), "SRS is not alive: %v", srs.LogTail())
		playForwarded(c, d1, "live/"+stream)
	})

	// LongList sends 100 URLs, then the empty list: each destination gets the
	// stream, and then each connection closes.
	check.Case(t, "LongList", check.Timer, func(c *check.C) {
		stream := streamName(c)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		var names, urls []string
		for i := range 100 {
			names = append(names, fmt.Sprintf("%s-%d", stream, i))
			urls = append(urls, urlOf(names[i]))
		}
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urls...)), 0, "the code of the change")
		var left []string
		c.Check(until(check.Scaled(5*time.Second), func() bool {
			left = slices.DeleteFunc(slices.Clone(names), func(n string) bool {
				ps := dest.Publications(n)
				return len(ps) == 1 && len(ps[0].Tags()) > 0
			})
			return len(left) == 0
		}), "%d destinations without media: %v", len(left), left)

		changeTo(c, srs, streamID)
		c.Check(until(forwardWait(), func() bool {
			left = slices.DeleteFunc(slices.Clone(names), func(n string) bool { return !dest.Publications(n)[0].ClosedAt().IsZero() })
			return len(left) == 0
		}), "%d connections open after the empty list: %v", len(left), left)
		playForwarded(c, srs, "live/"+stream)
	})
}

// TestTimer_Forward_ChangeRace sends lists at the same time as other lists,
// queries, kicks and publishes.
func TestTimer_Forward_ChangeRace(t *testing.T) {
	t.Parallel()
	d := server.Group(t, forwardServerConfig())
	srs := forwardChangeServer(t)

	// ListsAtOnce sends eight lists at the same time, five times: SRS takes
	// each, and the forwards are then exactly one of the lists, never a mix.
	check.Case(t, "ListsAtOnce", check.Timer, func(c *check.C) {
		stream, rnd := streamName(c), rand.New(rand.NewSource(1))
		all := forwardTargets(d, stream, 5)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		for round := range 5 {
			var lists [][]string
			for range 8 {
				lists = append(lists, someOf(rnd, all))
			}
			codes := postAtOnce(c, srs, rnd, streamID, lists, 3*time.Millisecond)()
			c.CheckEqual(codes, make([]int, 8), fmt.Sprintf("the codes of round %d", round))

			fwds := forwardsOf(c, srs, streamID)
			var now []string
			for _, u := range all {
				if forwardOf(fwds, u) != nil {
					now = append(now, u)
				}
			}
			c.CheckEqual(len(fwds), len(now), "forwards, each of a url once")
			c.Check(slices.ContainsFunc(lists, func(l []string) bool { return slices.Equal(l, now) }),
				"round %d: the forwards %v are none of the lists %v", round, now, lists)
		}
		last := someOf(rnd, all)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, last...)), 0, "the code of the last list")
		waitForwards(c, srs, streamID, last, "forwarding", forwardWait())
		waitOnlyAt(c, d, all, last)
	})

	// ListsAndQueries reads the forwards while the list changes between two:
	// each answer is whole, one of the two lists or the step between them.
	check.Case(t, "ListsAndQueries", check.Timer, func(c *check.C) {
		stream := streamName(c)
		all := forwardTargets(d, stream, 4)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		stop, done := make(chan struct{}), make(chan struct{})
		go func() {
			defer close(done)
			for {
				select {
				case <-stop:
					return
				default:
				}
				fwds, total := apiList(c, srs, "forwards", "?stream="+streamID)
				c.CheckEqual(total, len(fwds), "the total of a query")
				for _, f := range fwds {
					u, _ := f["url"].(string)
					c.Check(f["stream"] == streamID && slices.ContainsFunc(all, func(want string) bool { return forwardURLIs(u, want) }), "a forward %v of another stream", f)
				}
				time.Sleep(5 * time.Millisecond)
			}
		}()
		for i := range 30 {
			code, err := postForwards(srs, streamID, [][]string{all[:3], all[1:]}[i%2])
			c.CheckNoError(err, "post a list")
			c.CheckEqual(code, 0, "the code of a list")
		}
		close(stop)
		<-done
	})

	// StartStopFast starts and stops a forward 20 times without waiting. The
	// last list starts it: the destination then has the stream once.
	check.Case(t, "StartStopFast", check.Timer, func(c *check.C) {
		stream := streamName(c)
		to := rtmpURL(d, "live/"+stream)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		for range 20 {
			c.CheckEqual(codeOf(forwardChange(c, srs, streamID, to)), 0, "the code of the start")
			c.CheckEqual(codeOf(forwardChange(c, srs, streamID)), 0, "the code of the stop")
		}
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, to)), 0, "the code of the last start")
		waitForwards(c, srs, streamID, []string{to}, "forwarding", forwardWait())
		r := playUntilWithin(c, to, report.Until{VideoFrames: 50}, 6*time.Second)
		c.CheckEqual(r.Video.Codec, "h264", "video codec")
		waitForwards(c, srs, streamID, []string{to}, "forwarding", forwardWait())
	})

	// StreamsAtOnce changes eight live streams at the same time: each has
	// its own last list.
	check.Case(t, "StreamsAtOnce", check.Timer, func(c *check.C) {
		type live struct {
			id  string
			all []string
		}
		var streams []live
		for range 8 {
			stream := streamName(c)
			_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
			streams = append(streams, live{streamID, forwardTargets(d, stream, 3)})
		}
		var wg sync.WaitGroup
		for i, s := range streams {
			wg.Add(1)
			go func() {
				defer wg.Done()
				rnd := rand.New(rand.NewSource(int64(i)))
				for range 5 {
					code, err := postForwards(srs, s.id, someOf(rnd, s.all[:2]))
					c.CheckNoError(err, "post a list")
					c.CheckEqual(code, 0, "the code of a list")
				}
			}()
		}
		wg.Wait()
		for _, s := range streams {
			changeTo(c, srs, s.id, s.all[2])
			waitOnlyAt(c, d, s.all, s.all[2:])
		}
	})

	// KickAndLists kicks the publisher while five lists are on their way, ten
	// times: each list is taken or refused as not live, then no forward is
	// left, and the next publish has the callback's.
	check.Case(t, "KickAndLists", check.Timer, func(c *check.C) {
		stream, rnd := streamName(c), rand.New(rand.NewSource(2))
		all := forwardTargets(d, stream, 5)
		for round := range 10 {
			scriptForwards(srs, stream, all[round%5])
			clientID, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, all[round%5:round%5+1])
			lists := [][]string{someOf(rnd, all), someOf(rnd, all), nil, all, someOf(rnd, all)}
			wait := postAtOnce(c, srs, rnd, streamID, lists, 6*time.Millisecond)
			time.Sleep(time.Duration(rnd.Intn(6)) * time.Millisecond)
			checkKicked(c, apiKick(c, srs, clientID))
			for _, code := range wait() {
				c.Check(code == 0 || code == 2048, "round %d: the code %d, want 0 or 2048", round, code)
			}
			waitHookCountOf(c, srs, mock.Match{Action: "on_unpublish", Stream: stream}, round+1)
			c.Check(len(forwardsOf(c, srs, streamID)) == 0, "round %d: forwards after the kick, want none", round)
			waitOnlyAt(c, d, all, nil)
		}
	})

	// RepublishAndLists keeps sending lists while the publisher is kicked and
	// publishes again, five times. Then a last list is the one that counts.
	check.Case(t, "RepublishAndLists", check.Timer, func(c *check.C) {
		stream := streamName(c)
		all := forwardTargets(d, stream, 5)
		scriptForwards(srs, stream, all[0])
		var mu sync.Mutex
		var current string
		stop, done := make(chan struct{}), make(chan struct{})
		go func() {
			defer close(done)
			rnd := rand.New(rand.NewSource(3))
			for {
				select {
				case <-stop:
					return
				case <-time.After(10 * time.Millisecond):
				}
				mu.Lock()
				id := current
				mu.Unlock()
				if id == "" {
					continue
				}
				code, err := postForwards(srs, id, someOf(rnd, all))
				c.CheckNoError(err, "post a list")
				c.Check(code == 0 || code == 2048, "the code %d, want 0 or 2048", code)
			}
		}()

		var streamID string
		for round := range 5 {
			pub := startPublisher(c, rtmpURL(srs, "live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
			h := waitHookCountOf(c, srs, mock.Match{Action: "on_forward", Stream: stream}, round+1)[round]
			streamID = h.Field("stream_id")
			mu.Lock()
			current = streamID
			mu.Unlock()
			time.Sleep(50 * time.Millisecond)
			if round < 4 {
				pub.Close()
				waitHookCountOf(c, srs, mock.Match{Action: "on_unpublish", Stream: stream}, round+1)
			}
		}
		close(stop)
		<-done

		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, all[3:]...)), 0, "the code of the last list")
		waitForwards(c, srs, streamID, all[3:], "forwarding", forwardWait())
		waitOnlyAt(c, d, all, all[3:])
	})

	// Quit stops SRS by SIGTERM while lists are on their way: it exits with 0.
	check.Case(t, "Quit", check.Timer, func(c *check.C) {
		own := forwardChangeOwn(c)
		stream, rnd := streamName(c), rand.New(rand.NewSource(4))
		all := forwardTargets(d, stream, 5)
		scriptForwards(own, stream, all[0])
		_, streamID := publishForwarded(c, own, "live/"+stream, media.H264HighAAC, all[:1])

		client := &http.Client{Timeout: time.Second}
		stop, done := make(chan struct{}), make(chan struct{})
		go func() {
			defer close(done)
			for {
				select {
				case <-stop:
					return
				default:
				}
				body, _ := json.Marshal(map[string]any{"urls": append([]string{}, someOf(rnd, all)...)})
				if res, err := client.Post(own.APIURL("/api/v1/forwards/?stream="+streamID), "application/json", strings.NewReader(string(body))); err == nil {
					io.Copy(io.Discard, res.Body)
					res.Body.Close()
				}
				time.Sleep(time.Millisecond)
			}
		}()
		time.Sleep(50 * time.Millisecond)
		sendSignal(c, own, syscall.SIGTERM)
		code, _ := exitWithin(c, own, 5*time.Second)
		close(stop)
		<-done
		c.CheckEqual(code, 0, "exit code")
	})
}

// forwardRaceKick is KickAndLists for a publisher of another protocol, whose
// media a bridge brings to the forwards.
func forwardRaceKick(c *check.C, srs, d *server.Server, seed int64, publish func(stream string)) {
	c.Helper()
	stream, rnd := streamName(c), rand.New(rand.NewSource(seed))
	all := forwardTargets(d, stream, 5)
	scriptForwards(srs, stream, all[:3]...)
	publish(stream)
	h := waitHook(c, srs, "on_publish", stream)
	streamID := h.Field("stream_id")
	waitForwards(c, srs, streamID, all[:3], "forwarding", forwardWait())

	lists := [][]string{someOf(rnd, all), someOf(rnd, all), nil, all, someOf(rnd, all)}
	wait := postAtOnce(c, srs, rnd, streamID, lists, 8*time.Millisecond)
	time.Sleep(time.Duration(rnd.Intn(8)) * time.Millisecond)
	checkKicked(c, apiKick(c, srs, h.Field("client_id")))
	for _, code := range wait() {
		c.Check(code == 0 || code == 2048, "the code %d, want 0 or 2048", code)
	}
	waitHook(c, srs, "on_unpublish", stream)
	c.Check(until(forwardWait(), func() bool { return len(forwardsOf(c, srs, streamID)) == 0 }), "forwards after the kick, want none")
	waitOnlyAt(c, d, all, nil)
}

func forwardRaceProtocols(t *testing.T, srs, d *server.Server) {
	for i := range 5 {
		check.Case(t, fmt.Sprintf("SrtKickAndLists%d", i), check.Timer, func(c *check.C) {
			forwardRaceKick(c, srs, d, int64(i), func(stream string) {
				startSRTPublisher(c, srs, srt.Options{StreamID: srtID("live/"+stream, "publish")}, media.H264HighAACTS)
			})
		})
		check.Case(t, fmt.Sprintf("WhipKickAndLists%d", i), check.Timer, func(c *check.C) {
			forwardRaceKick(c, srs, d, int64(i), func(stream string) {
				whipSend(c, whipPublish(c, srs, stream, whipH264Opus), whipH264Opus.samples(c), whipLead)
			})
		})
	}
}
