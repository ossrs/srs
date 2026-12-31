// The MIT License (MIT)
//
// # Copyright (c) 2026 Winlin
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of
// this software and associated documentation files (the "Software"), to deal in
// the Software without restriction, including without limitation the rights to
// use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
// the Software, and to permit persons to whom the Software is furnished to do so,
// subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
// FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
// COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
// IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
// CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
package blackbox

import (
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"fmt"
	"io"
	"math/rand"
	"net"
	"net/http"
	"os"
	"path"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/ossrs/go-oryx-lib/amf0"
	"github.com/ossrs/go-oryx-lib/errors"
	"github.com/ossrs/go-oryx-lib/logger"
	"github.com/ossrs/go-oryx-lib/rtmp"
)

// forwardFakeDst is a destination inside the test: an RTMP server that accepts connect and createStream, and answers
// each publish as the case says.
type forwardFakeDst struct {
	listener net.Listener
	// Answers the publish of the connection, whose index is from 0.
	onPublish func(ctx context.Context, conn *forwardFakeConn, index int) error

	lock  sync.Mutex
	conns []*forwardFakeConn
	errs  []error

	wg sync.WaitGroup
}

func newForwardFakeDst(ctx context.Context, onPublish func(ctx context.Context, conn *forwardFakeConn, index int) error) (*forwardFakeDst, error) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return nil, errors.Wrapf(err, "listen")
	}

	v := &forwardFakeDst{listener: listener, onPublish: onPublish}

	v.wg.Add(1)
	go func() {
		defer v.wg.Done()
		for {
			conn, err := listener.Accept()
			if err != nil {
				return
			}

			v.wg.Add(1)
			go func() {
				defer v.wg.Done()
				v.serve(ctx, conn)
			}()
		}
	}()
	return v, nil
}

func (v *forwardFakeDst) Close() {
	v.listener.Close()
	for _, conn := range v.Conns() {
		conn.conn.Close()
	}
	v.wg.Wait()
}

func (v *forwardFakeDst) Endpoint() string {
	return v.listener.Addr().String()
}

// Conns are the connections that published, in order.
func (v *forwardFakeDst) Conns() []*forwardFakeConn {
	v.lock.Lock()
	defer v.lock.Unlock()
	return append([]*forwardFakeConn{}, v.conns...)
}

// Err is the first error of the destination itself, not of a connection SRS closed.
func (v *forwardFakeDst) Err() error {
	v.lock.Lock()
	defer v.lock.Unlock()
	if len(v.errs) > 0 {
		return v.errs[0]
	}
	return nil
}

// WaitConn waits until the connection of the index published.
func (v *forwardFakeDst) WaitConn(ctx context.Context, index int, timeout time.Duration) (*forwardFakeConn, error) {
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()

	for {
		if conns := v.Conns(); len(conns) > index {
			return conns[index], nil
		}
		if !forwardSleep(ctx, 20*time.Millisecond) {
			return nil, errors.Errorf("no publish #%v in %v, got %v", index, timeout, len(v.Conns()))
		}
	}
}

func (v *forwardFakeDst) serve(ctx context.Context, c net.Conn) {
	defer c.Close()

	conn := &forwardFakeConn{conn: c}
	conn.writer = rtmp.NewProtocol(&conn.output)

	reader, err := conn.waitPublish()
	if err != nil {
		logger.Wf(ctx, "Destination: no publish, err %v", err)
		return
	}

	v.lock.Lock()
	index := len(v.conns)
	conn.publishedAt = time.Now()
	v.conns = append(v.conns, conn)
	v.lock.Unlock()

	// Read what SRS sends while the case answers.
	readDone := make(chan struct{})
	go func() {
		defer close(readDone)
		conn.readMessages(reader)
	}()

	if err := v.onPublish(ctx, conn, index); err != nil && conn.ClosedAt().IsZero() && ctx.Err() == nil {
		v.lock.Lock()
		v.errs = append(v.errs, errors.Wrapf(err, "answer publish #%v", index))
		v.lock.Unlock()
	}

	<-readDone
}

// forwardFakeMessage is an audio, video or data message a destination got.
type forwardFakeMessage struct {
	at          time.Time
	messageType rtmp.MessageType
	// The first bytes of the payload.
	head []byte
}

func (v *forwardFakeMessage) isSequenceHeader() bool {
	isMedia := v.messageType == rtmp.MessageTypeVideo || v.messageType == rtmp.MessageTypeAudio
	return isMedia && len(v.head) > 1 && v.head[1] == 0
}

func (v *forwardFakeMessage) isKeyframe() bool {
	return v.messageType == rtmp.MessageTypeVideo && len(v.head) > 1 && v.head[0]>>4 == 1 && v.head[1] == 1
}

// forwardChunkReader reads the RTMP messages SRS sends. The rtmp.Protocol crashes on a message of several chunks.
type forwardChunkReader struct {
	r         *bufio.Reader
	chunkSize int
	streams   map[byte]*forwardChunkStream
}

type forwardChunkStream struct {
	messageType rtmp.MessageType
	size        int
	extended    bool
	payload     []byte
}

func newForwardChunkReader(r io.Reader) *forwardChunkReader {
	return &forwardChunkReader{r: bufio.NewReader(r), chunkSize: 128, streams: map[byte]*forwardChunkStream{}}
}

func (v *forwardChunkReader) ReadMessage() (*rtmp.Message, error) {
	for {
		stream, err := v.readChunk()
		if err != nil {
			return nil, err
		}
		if len(stream.payload) < stream.size {
			continue
		}

		m := rtmp.NewMessage()
		m.MessageType, m.Payload = stream.messageType, stream.payload
		stream.payload = nil

		if m.MessageType == rtmp.MessageTypeSetChunkSize && len(m.Payload) >= 4 {
			v.chunkSize = int(binary.BigEndian.Uint32(m.Payload))
		}
		return m, nil
	}
}

func (v *forwardChunkReader) readChunk() (*forwardChunkStream, error) {
	basic, err := v.r.ReadByte()
	if err != nil {
		return nil, err
	}

	// SRS uses only chunk stream ids of one byte.
	format, cid := basic>>6, basic&0x3f
	if cid < 2 {
		return nil, errors.Errorf("chunk stream id %v", cid)
	}
	stream, ok := v.streams[cid]
	if !ok {
		stream = &forwardChunkStream{}
		v.streams[cid] = stream
	}

	header := make([]byte, []int{11, 7, 3, 0}[format])
	if _, err := io.ReadFull(v.r, header); err != nil {
		return nil, err
	}
	if len(header) >= 3 {
		stream.extended = bytes.Equal(header[:3], []byte{0xff, 0xff, 0xff})
	}
	if len(header) >= 7 {
		stream.size = int(header[3])<<16 | int(header[4])<<8 | int(header[5])
		stream.messageType = rtmp.MessageType(header[6])
	}
	if stream.extended {
		if _, err := v.r.Discard(4); err != nil {
			return nil, err
		}
	}

	size := stream.size - len(stream.payload)
	if size > v.chunkSize {
		size = v.chunkSize
	}
	chunk := make([]byte, size)
	if _, err := io.ReadFull(v.r, chunk); err != nil {
		return nil, err
	}
	stream.payload = append(stream.payload, chunk...)
	return stream, nil
}

// forwardFakeConn is a connection of the forwarder to a forwardFakeDst.
type forwardFakeConn struct {
	conn net.Conn

	// Decodes commands, and encodes the messages to output, so the case decides how the bytes go to the connection.
	writer *rtmp.Protocol
	output bytes.Buffer

	publishedAt time.Time

	lock     sync.Mutex
	closedAt time.Time
	messages []forwardFakeMessage
}

// waitPublish serves the handshake, connect and createStream, and returns at the publish.
func (v *forwardFakeConn) waitPublish() (*forwardChunkReader, error) {
	hs := rtmp.NewHandshake(rand.New(rand.NewSource(time.Now().UnixNano())))
	if _, err := hs.ReadC0S0(v.conn); err != nil {
		return nil, err
	}
	c1, err := hs.ReadC1S1(v.conn)
	if err != nil {
		return nil, err
	}
	if err := hs.WriteC0S0(v.conn); err != nil {
		return nil, err
	}
	if err := hs.WriteC1S1(v.conn); err != nil {
		return nil, err
	}
	if err := hs.WriteC2S2(v.conn, c1); err != nil {
		return nil, err
	}
	if _, err := hs.ReadC2S2(v.conn); err != nil {
		return nil, err
	}

	reader := newForwardChunkReader(v.conn)
	for {
		m, err := reader.ReadMessage()
		if err != nil {
			return nil, err
		}
		if m.MessageType != rtmp.MessageTypeAMF0Command {
			continue
		}

		pkt, err := v.writer.DecodeMessage(m)
		if err != nil {
			return nil, err
		}

		switch pkt := pkt.(type) {
		case *rtmp.ConnectAppPacket:
			res := rtmp.NewConnectAppResPacket(pkt.TransactionID)
			res.Args = amf0.NewObject()
			res.Args.Set("level", amf0.NewString("status"))
			res.Args.Set("code", amf0.NewString("NetConnection.Connect.Success"))
			if err := v.Send(res); err != nil {
				return nil, err
			}
		case *rtmp.PublishPacket:
			return reader, nil
		case *rtmp.CallPacket:
			if pkt.CommandName != "createStream" {
				continue
			}

			res := rtmp.NewCreateStreamResPacket(pkt.TransactionID)
			res.StreamID = 1
			if err := v.Send(res); err != nil {
				return nil, err
			}
		}
	}
}

func (v *forwardFakeConn) readMessages(reader *forwardChunkReader) {
	for {
		m, err := reader.ReadMessage()

		v.lock.Lock()
		if err != nil {
			v.closedAt = time.Now()
			v.lock.Unlock()
			return
		}

		switch m.MessageType {
		case rtmp.MessageTypeAudio, rtmp.MessageTypeVideo, rtmp.MessageTypeAMF0Data:
			head := m.Payload
			if len(head) > 2 {
				head = head[:2]
			}
			v.messages = append(v.messages, forwardFakeMessage{at: time.Now(), messageType: m.MessageType, head: head})
		}
		v.lock.Unlock()
	}
}

// ClosedAt is when SRS closed the connection, or zero.
func (v *forwardFakeConn) ClosedAt() time.Time {
	v.lock.Lock()
	defer v.lock.Unlock()
	return v.closedAt
}

// Messages are the audio, video and data messages SRS sent, in order.
func (v *forwardFakeConn) Messages() []forwardFakeMessage {
	v.lock.Lock()
	defer v.lock.Unlock()
	return append([]forwardFakeMessage{}, v.messages...)
}

// WaitClosed waits until SRS closes the connection.
func (v *forwardFakeConn) WaitClosed(ctx context.Context, timeout time.Duration) (time.Time, error) {
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()

	for {
		if at := v.ClosedAt(); !at.IsZero() {
			return at, nil
		}
		if !forwardSleep(ctx, 20*time.Millisecond) {
			return time.Time{}, errors.Errorf("SRS keeps the connection open after %v, sent %v messages", timeout, len(v.Messages()))
		}
	}
}

// Send sends the packets to SRS.
func (v *forwardFakeConn) Send(pkts ...rtmp.Packet) error {
	return v.SendInPieces(1, 0, pkts...)
}

// SendInPieces sends the bytes of the packets in several writes, with a pause between them.
func (v *forwardFakeConn) SendInPieces(pieces int, pause time.Duration, pkts ...rtmp.Packet) error {
	for _, pkt := range pkts {
		if err := v.writer.WritePacket(pkt, 1); err != nil {
			return err
		}
	}
	return v.flush(pieces, pause)
}

// SendRaw sends a command with the payload as is, such as a broken one.
func (v *forwardFakeConn) SendRaw(payload []byte) error {
	m := rtmp.NewStreamMessage(1)
	m.MessageType = rtmp.MessageTypeAMF0Command
	m.Payload = payload
	if err := v.writer.WriteMessage(m); err != nil {
		return err
	}
	return v.flush(1, 0)
}

func (v *forwardFakeConn) flush(pieces int, pause time.Duration) error {
	b := append([]byte{}, v.output.Bytes()...)
	v.output.Reset()

	size := (len(b) + pieces - 1) / pieces
	for len(b) > 0 {
		if size > len(b) {
			size = len(b)
		}
		if _, err := v.conn.Write(b[:size]); err != nil {
			return err
		}
		if b = b[size:]; len(b) > 0 {
			time.Sleep(pause)
		}
	}
	return nil
}

// forwardOnStatus is an onStatus of a destination.
func forwardOnStatus(level, code, description string) rtmp.Packet {
	args := amf0.NewObject()
	args.Set("level", amf0.NewString(level))
	args.Set("code", amf0.NewString(code))
	args.Set("description", amf0.NewString(description))

	pkt := rtmp.NewCallPacket()
	pkt.CommandName = "onStatus"
	pkt.CommandObject = amf0.NewNull()
	pkt.Args = args
	return pkt
}

func forwardAccepted() rtmp.Packet {
	return forwardOnStatus("status", "NetStream.Publish.Start", "Start publishing")
}

// What nginx-rtmp answers when the stream name is in use.
func forwardRefused() rtmp.Packet {
	return forwardOnStatus("error", "NetStream.Publish.BadName", "Already publishing")
}

// What nginx-rtmp sends when it cannot open the recording; it still serves the stream.
func forwardRecordFailed() rtmp.Packet {
	return forwardOnStatus("error", "NetStream.Record.Failed", "Record failed")
}

// forwardCheckLive checks SRS keeps the connection open, and sends media on it now.
func forwardCheckLive(ctx context.Context, conn *forwardFakeConn) error {
	before := len(conn.Messages())
	if !forwardSleep(ctx, 2*time.Second) {
		return ctx.Err()
	}
	if at := conn.ClosedAt(); !at.IsZero() {
		return errors.Errorf("SRS closed the connection %v after the publish", at.Sub(conn.publishedAt))
	}
	if after := len(conn.Messages()); after <= before {
		return errors.Errorf("SRS sends no media, %v messages then %v", before, after)
	}
	return nil
}

// forwardCheckRetry checks SRS closed the connection, and published again on the next one about 3 seconds later.
func forwardCheckRetry(ctx context.Context, dst *forwardFakeDst, index int) error {
	conn, err := dst.WaitConn(ctx, index, 15*time.Second)
	if err != nil {
		return err
	}
	closedAt, err := conn.WaitClosed(ctx, 10*time.Second)
	if err != nil {
		return errors.Wrapf(err, "publish #%v", index)
	}
	next, err := dst.WaitConn(ctx, index+1, 15*time.Second)
	if err != nil {
		return err
	}
	if wait := next.publishedAt.Sub(closedAt); wait < 2500*time.Millisecond {
		return errors.Errorf("publish #%v is %v after the close of #%v, expect 3s", index+1, wait, index)
	}
	return nil
}

// forwardRefusedCase is an origin SRS that forwards a stream of FFmpeg to a forwardFakeDst.
type forwardRefusedCase struct {
	dst    *forwardFakeDst
	origin SRSServer
	// The id of the publishing stream, and its name.
	sid, name string
	// Stop the publisher.
	unpublish func()
}

// forwardRunRefused runs a case, then the check, stops all, and returns the log of the origin. The origin forwards to
// the fake destination and the others, by forward.destination or by forward.backend.
func forwardRunRefused(t *testing.T, withBackend bool, others []SRSServer,
	onPublish func(ctx context.Context, conn *forwardFakeConn, index int) error,
	check func(ctx context.Context, c *forwardRefusedCase) error,
) string {
	// Setup the max timeout for this case.
	ctx, cancel := context.WithTimeout(logger.WithContext(context.Background()), time.Duration(*srsTimeout)*time.Millisecond)
	defer cancel()

	// Check a set of errors.
	var r0, r1, r2, r3 error
	otherErrs := make([]error, len(others))
	defer func(ctx context.Context) {
		if err := filterTestError(append([]error{ctx.Err(), r0, r1, r2, r3}, otherErrs...)...); err != nil {
			t.Errorf("Fail for err %+v", err)
		} else {
			logger.Tf(ctx, "test done with err %+v", err)
		}
	}(ctx)

	dst, err := newForwardFakeDst(ctx, onPublish)
	if err != nil {
		r0 = err
		return ""
	}
	defer dst.Close()

	name := fmt.Sprintf("stream-%v-%v", os.Getpid(), rand.Int())

	endpoints := []string{dst.Endpoint()}
	for _, other := range others {
		endpoints = append(endpoints, fmt.Sprintf("127.0.0.1:%v", other.RTMPPort()))
	}
	envs := []string{
		"SRS_VHOST_FORWARD_ENABLED=on",
		fmt.Sprintf("SRS_VHOST_FORWARD_DESTINATION=%v", strings.Join(endpoints, " ")),
	}
	if withBackend {
		backend := newForwardBackend(ctx, func(r *forwardHookRequest) (int, string) {
			return http.StatusOK, forwardBackendAnswer(fmt.Sprintf("rtmp://%v/fwd/%v?token=abc", dst.Endpoint(), name))
		})
		defer backend.Close()
		envs[1] = fmt.Sprintf("SRS_VHOST_FORWARD_BACKEND=%v", backend.ForwardURL())
	}

	origin := NewSRSServer(func(v *srsServer) {
		v.envs = envs
	})

	// Stop every server and FFmpeg when the check ends, before reading the log.
	var wg sync.WaitGroup
	func() {
		defer wg.Wait()
		defer cancel()

		for i, other := range others {
			wg.Add(1)
			go func(i int, other SRSServer) {
				defer wg.Done()
				otherErrs[i] = other.Run(ctx, cancel)
			}(i, other)
		}
		wg.Add(1)
		go func() {
			defer wg.Done()
			r1 = origin.Run(ctx, cancel)
		}()

		for _, other := range others {
			<-other.ReadyCtx().Done()
		}
		<-origin.ReadyCtx().Done()

		// Start FFmpeg to publish stream to the origin.
		ffCtx, ffCancel := context.WithCancel(ctx)
		defer ffCancel()
		ffmpeg := NewFFmpeg(func(v *ffmpegClient) {
			v.cancelCaseWhenQuit = false
			v.args = []string{
				"-stream_loop", "-1", "-re", "-i", *srsPublishAvatar, "-c", "copy", "-f", "flv",
				fmt.Sprintf("rtmp://localhost:%v/live/%v", origin.RTMPPort(), name),
			}
		})
		wg.Add(1)
		go func() {
			defer wg.Done()
			r2 = ffmpeg.Run(ffCtx, ffCancel)
		}()

		if _, err := forwardWaitStream(ctx, origin.APIPort(), "live", name, 15*time.Second); err != nil {
			r3 = err
			return
		}
		sid, err := forwardStreamID(origin.APIPort(), "live", name)
		if err != nil {
			r3 = err
			return
		}

		if r3 = check(ctx, &forwardRefusedCase{dst: dst, origin: origin, sid: sid, name: name, unpublish: ffCancel}); r3 == nil {
			r3 = dst.Err()
		}
	}()

	return origin.(*srsServer).process.stdout.String()
}

// forwardRefusedTwice checks a destination that refuses the publish twice and keeps the connection open, such as when
// the stream name is in use, then accepts: SRS closes each refused connection, says why in the log, and retries until
// the stream is forwarded from the start.
func forwardRefusedTwice(t *testing.T, withBackend bool) {
	log := forwardRunRefused(t, withBackend, nil, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		if index < 2 {
			return conn.Send(forwardRefused())
		}
		return conn.Send(forwardAccepted())
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		first, err := c.dst.WaitConn(ctx, 0, 15*time.Second)
		if err != nil {
			return err
		}
		if _, err := first.WaitClosed(ctx, 5*time.Second); err != nil {
			return err
		}
		if _, err := forwardWaitState(ctx, c.origin.APIPort(), c.sid, "retrying", 2*time.Second); err != nil {
			return err
		}

		for i := 0; i < 2; i++ {
			if err := forwardCheckRetry(ctx, c.dst, i); err != nil {
				return err
			}
		}

		conn, err := c.dst.WaitConn(ctx, 2, 15*time.Second)
		if err != nil {
			return err
		}
		if err := forwardCheckLive(ctx, conn); err != nil {
			return err
		}
		if _, err := forwardWaitState(ctx, c.origin.APIPort(), c.sid, "forwarding", time.Second); err != nil {
			return err
		}

		// The metadata and sequence headers, then the video from a keyframe.
		messages := conn.Messages()
		if len(messages) < 4 || messages[0].messageType != rtmp.MessageTypeAMF0Data ||
			!messages[1].isSequenceHeader() || !messages[2].isSequenceHeader() {
			return errors.Errorf("no metadata and sequence headers first, %+v", messages)
		}
		for _, m := range messages[3:] {
			if m.messageType == rtmp.MessageTypeVideo && !m.isSequenceHeader() {
				if !m.isKeyframe() {
					return errors.Errorf("first video is not a keyframe, %+v", m)
				}
				return nil
			}
		}
		return errors.Errorf("no video in %v messages", len(messages))
	})

	refused := 0
	for _, line := range strings.Split(log, "\n") {
		if strings.Contains(line, "Forwarder: Ignore error") && strings.Contains(line, "PublishRefused") &&
			strings.Contains(line, "NetStream.Publish.BadName") && strings.Contains(line, "Already publishing") {
			refused++
		}
	}
	if refused != 2 {
		t.Errorf("the log has %v refused publishes, expect 2", refused)
	}
}

// The origin forwards by forward.destination, and the destination refuses the first two publishes.
func TestFast_RtmpPublish_Forward_Refused(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	forwardRefusedTwice(t, false)
}

// The origin forwards by forward.backend, and the destination refuses the first two publishes.
func TestFast_RtmpPublish_Forward_Backend_Refused(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	forwardRefusedTwice(t, true)
}

// The refusal comes 2 seconds after the publish, while media flows: first by a slow login check, then on a stream the
// destination accepted. SRS closes the connection then, and retries.
func TestFast_RtmpPublish_Forward_RefusedLate(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	forwardRunRefused(t, false, nil, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		if index > 0 {
			if err := conn.Send(forwardAccepted()); err != nil {
				return err
			}
		}
		if index < 2 {
			forwardSleep(ctx, 2*time.Second)
			return conn.Send(forwardRefused())
		}
		return nil
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		for i := 0; i < 2; i++ {
			if err := forwardCheckRetry(ctx, c.dst, i); err != nil {
				return err
			}

			conn := c.dst.Conns()[i]
			if served := conn.ClosedAt().Sub(conn.publishedAt); served < 2*time.Second {
				return errors.Errorf("publish #%v ends after %v, before the refusal", i, served)
			}
			if n := len(conn.Messages()); n < 10 {
				return errors.Errorf("publish #%v got %v messages before the refusal", i, n)
			}
		}

		conn, err := c.dst.WaitConn(ctx, 2, 15*time.Second)
		if err != nil {
			return err
		}
		return forwardCheckLive(ctx, conn)
	})
}

// The refusal is long, so it takes several RTMP chunks, and comes in pieces over a slow network.
func TestFast_RtmpPublish_Forward_RefusedInPieces(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	forwardRunRefused(t, false, nil, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		if index == 0 {
			return conn.SendInPieces(7, 100*time.Millisecond,
				forwardOnStatus("error", "NetStream.Publish.BadName", strings.Repeat("Already publishing. ", 40)))
		}
		return conn.Send(forwardAccepted())
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		if err := forwardCheckRetry(ctx, c.dst, 0); err != nil {
			return err
		}
		return forwardCheckLive(ctx, c.dst.Conns()[1])
	})
}

// The destination accepts the publish, then sends errors about something else, notices and commands SRS does not know
// or cannot decode, and a flood of them: the forward goes on over one connection. A refusal after them still ends it.
func TestFast_RtmpPublish_Forward_NotRefused(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	refuse := make(chan struct{})
	forwardRunRefused(t, false, nil, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		if index > 0 {
			return conn.Send(forwardAccepted())
		}

		bwDone := rtmp.NewCallPacket()
		bwDone.CommandName = "onBWDone"
		bwDone.CommandObject = amf0.NewNull()

		if err := conn.Send(forwardAccepted(), forwardRecordFailed(), bwDone,
			forwardOnStatus("status", "NetStream.Publish.Idle", "Idle"),
			// The answer to a request SRS never made.
			rtmp.NewCreateStreamResPacket(99),
		); err != nil {
			return err
		}
		for _, payload := range [][]byte{
			{0xff, 0xff, 0xff}, {0x00, 0x01, 0x02, 0x03}, []byte("\x02\x00\x08onStatus"),
		} {
			if err := conn.SendRaw(payload); err != nil {
				return err
			}
		}
		for i := 0; i < 50; i++ {
			if err := conn.Send(forwardRecordFailed()); err != nil {
				return err
			}
		}

		select {
		case <-ctx.Done():
			return nil
		case <-refuse:
		}
		return conn.Send(forwardRefused())
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		conn, err := c.dst.WaitConn(ctx, 0, 15*time.Second)
		if err != nil {
			return err
		}
		for i := 0; i < 3; i++ {
			if err := forwardCheckLive(ctx, conn); err != nil {
				return err
			}
		}
		if n := len(c.dst.Conns()); n != 1 {
			return errors.Errorf("got %v publishes, expect 1", n)
		}

		close(refuse)
		return forwardCheckRetry(ctx, c.dst, 0)
	})
}

// The destination never answers the publish: the media flows without waiting for the answer.
func TestFast_RtmpPublish_Forward_NoAnswer(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	forwardRunRefused(t, false, nil, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		return nil
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		conn, err := c.dst.WaitConn(ctx, 0, 15*time.Second)
		if err != nil {
			return err
		}
		for i := 0; i < 3; i++ {
			if err := forwardCheckLive(ctx, conn); err != nil {
				return err
			}
		}
		if n := len(c.dst.Conns()); n != 1 {
			return errors.Errorf("got %v publishes, expect 1", n)
		}
		if wait := conn.Messages()[0].at.Sub(conn.publishedAt); wait > 2*time.Second {
			return errors.Errorf("first message is %v after the publish", wait)
		}
		_, err = forwardWaitState(ctx, c.origin.APIPort(), c.sid, "forwarding", time.Second)
		return err
	})
}

// The destination closes the connection to refuse the publish: SRS retries.
func TestFast_RtmpPublish_Forward_RefusedByClose(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	forwardRunRefused(t, false, nil, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		if index == 0 {
			return conn.conn.Close()
		}
		return conn.Send(forwardAccepted())
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		if err := forwardCheckRetry(ctx, c.dst, 0); err != nil {
			return err
		}
		return forwardCheckLive(ctx, c.dst.Conns()[1])
	})
}

// One of two destinations always refuses: the other one gets the whole stream over one connection.
func TestFast_RtmpPublish_Forward_RefusedOneOfTwo(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	good := NewSRSServer()
	forwardRunRefused(t, false, []SRSServer{good}, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		return conn.Send(forwardRefused())
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		if _, err := forwardWaitStream(ctx, good.APIPort(), "live", c.name, 15*time.Second); err != nil {
			return err
		}

		// The forward to the other destination, by its state and when it entered it.
		goodForward := func() (*forwardInfo, error) {
			forwards, err := forwardList(c.origin.APIPort(), c.sid)
			if err != nil {
				return nil, err
			}
			for _, f := range forwards {
				if strings.Contains(f.URL, fmt.Sprintf(":%v/", good.RTMPPort())) {
					return &f, nil
				}
			}
			return nil, errors.Errorf("no forward to port %v, %+v", good.RTMPPort(), forwards)
		}
		before, err := goodForward()
		if err != nil {
			return err
		}

		// Play the stream on the other destination and on the origin, during several refusals.
		duration := time.Duration(*srsFFprobeDuration) * time.Millisecond
		var wg sync.WaitGroup
		defer wg.Wait()
		var probes []FFprobeClient
		for _, server := range []SRSServer{good, c.origin} {
			ffprobe := NewFFprobe(func(v *ffprobeClient) {
				v.dvrFile = path.Join(server.WorkDir(), "objs", fmt.Sprintf("srs-ffprobe-%v.flv", c.name))
				v.streamURL = fmt.Sprintf("rtmp://localhost:%v/live/%v", server.RTMPPort(), c.name)
				v.duration, v.timeout = duration, time.Duration(*srsFFprobeTimeout)*time.Millisecond
			})
			probes = append(probes, ffprobe)

			// A probe cancels its context when it is done.
			probeCtx, probeCancel := context.WithCancel(ctx)
			defer probeCancel()
			wg.Add(1)
			go func() {
				defer wg.Done()
				ffprobe.Run(probeCtx, probeCancel)
			}()
		}
		for _, ffprobe := range probes {
			select {
			case <-ctx.Done():
				return ctx.Err()
			case <-ffprobe.ProbeDoneCtx().Done():
			}
			if err := forwardCheckProbe(ffprobe, duration); err != nil {
				return err
			}
		}

		if n := len(c.dst.Conns()); n < 3 {
			return errors.Errorf("got %v refused publishes, expect at least 3", n)
		}
		after, err := goodForward()
		if err != nil {
			return err
		}
		if after.ID != before.ID || after.State != "forwarding" || after.StateAt != before.StateAt {
			return errors.Errorf("the other forward changed from %+v to %+v", before, after)
		}
		return nil
	})
}

// The publisher stops while the refused forward waits to retry: SRS removes the forward, and never publishes again.
func TestFast_RtmpPublish_Forward_RefusedThenUnpublish(t *testing.T) {
	// This case is run in parallel.
	t.Parallel()

	forwardRunRefused(t, false, nil, func(ctx context.Context, conn *forwardFakeConn, index int) error {
		return conn.Send(forwardRefused())
	}, func(ctx context.Context, c *forwardRefusedCase) error {
		if err := forwardCheckRetry(ctx, c.dst, 0); err != nil {
			return err
		}
		if _, err := forwardWaitState(ctx, c.origin.APIPort(), c.sid, "retrying", 5*time.Second); err != nil {
			return err
		}

		c.unpublish()
		if err := forwardWaitNoStream(ctx, c.origin.APIPort(), "live", c.name, 10*time.Second); err != nil {
			return err
		}
		if forwards, err := forwardList(c.origin.APIPort(), c.sid); err != nil {
			return err
		} else if len(forwards) != 0 {
			return errors.Errorf("forwards after unpublish %+v", forwards)
		}

		before := len(c.dst.Conns())
		if !forwardSleep(ctx, 5*time.Second) {
			return ctx.Err()
		}
		if after := len(c.dst.Conns()); after != before {
			return errors.Errorf("%v publishes after unpublish", after-before)
		}
		return nil
	})
}
