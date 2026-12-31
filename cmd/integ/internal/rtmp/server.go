// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package rtmp

import (
	"crypto/rand"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"time"

	"srs-integ/internal/media"
)

// A Server is an RTMP server that SRS publishes to, such as the destination
// of a forward. It records what each publish sends, and answers each by the
// script of its stream, so cases that share one server script only their own
// streams.
type Server struct {
	ln net.Listener
	wg sync.WaitGroup

	mu        sync.Mutex
	closed    bool
	conns     map[net.Conn]bool
	scripts   map[string]func(p *Publication)
	published map[string][]*Publication
}

// NewServer starts a server. It accepts every publish but those of a stream
// with a script.
func NewServer() (*Server, error) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	s := &Server{ln: ln, conns: map[net.Conn]bool{}, scripts: map[string]func(p *Publication){}, published: map[string][]*Publication{}}
	s.wg.Add(1)
	go func() {
		defer s.wg.Done()
		for {
			conn, err := ln.Accept()
			if err != nil {
				return
			}
			s.wg.Add(1)
			go func() {
				defer s.wg.Done()
				s.serve(conn)
			}()
		}
	}()
	return s, nil
}

// Addr is the host:port of the server.
func (s *Server) Addr() string { return s.ln.Addr().String() }

// Close closes the server and its connections.
func (s *Server) Close() {
	s.mu.Lock()
	s.closed = true
	for conn := range s.conns {
		conn.Close()
	}
	s.mu.Unlock()

	s.ln.Close()
	s.wg.Wait()
}

// Script answers each publish of a stream, named without its query, by fn,
// which runs while the server reads what the publish sends. An fn that sends
// no status leaves the publish without an answer.
func (s *Server) Script(stream string, fn func(p *Publication)) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.scripts[stream] = fn
}

// Publications are the publishes of a stream so far, in order.
func (s *Server) Publications(stream string) []*Publication {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]*Publication(nil), s.published[stream]...)
}

func (s *Server) serve(conn net.Conn) {
	defer conn.Close()

	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return
	}
	s.conns[conn] = true
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		defer s.mu.Unlock()
		delete(s.conns, conn)
	}()

	if err := acceptHandshake(conn); err != nil {
		return
	}
	r := newChunkReader(conn)
	p := &Publication{w: newChunkWriter(conn)}
	defer p.end()

	for {
		m, err := r.ReadMessage()
		if err != nil {
			return
		}
		switch m.Type {
		case MsgSetChunkSize:
			if len(m.Payload) >= 4 {
				r.SetChunkSize(int(binary.BigEndian.Uint32(m.Payload)))
			}
		case MsgAudio, MsgVideo, MsgDataAMF0:
			p.record(&media.FLVTag{Type: m.Type, Timestamp: m.Timestamp, Data: m.Payload})
		case MsgCommandAMF0:
			if err := s.command(p, m); err != nil {
				return
			}
		}
	}
}

func (s *Server) command(p *Publication, m *Message) error {
	values, err := DecodeAMF0(m.Payload)
	if err != nil {
		return err
	}
	if len(values) < 2 {
		return fmt.Errorf("command of %d values", len(values))
	}

	switch name, tx := values[0], values[1]; name {
	case "connect":
		return p.send(0, "_result", tx, map[string]any{"fmsVer": "FMS/3,5,3,888"},
			map[string]any{"level": "status", "code": "NetConnection.Connect.Success", "description": "Connection succeeded"})
	case "createStream":
		return p.send(0, "_result", tx, nil, float64(1))
	case "publish":
		if len(values) < 4 {
			return fmt.Errorf("publish of %d values", len(values))
		}
		param, _ := values[3].(string)
		stream, _, _ := strings.Cut(param, "?")
		p.streamID, p.At = m.StreamID, time.Now()

		s.mu.Lock()
		p.Index = len(s.published[stream])
		s.published[stream] = append(s.published[stream], p)
		script := s.scripts[stream]
		s.mu.Unlock()

		if script == nil {
			return p.Accept()
		}
		s.wg.Add(1)
		go func() {
			defer s.wg.Done()
			script(p)
		}()
	}
	return nil
}

// acceptHandshake is the server's side of the simple handshake, which a
// client of the complex one falls back to.
func acceptHandshake(rw io.ReadWriter) error {
	c0c1 := make([]byte, 1+c1Size)
	if _, err := io.ReadFull(rw, c0c1); err != nil {
		return err
	}

	s0s1s2 := make([]byte, 1+c1Size, 1+2*c1Size)
	rand.Read(s0s1s2)
	s0s1s2[0] = 3
	clear(s0s1s2[1:9])
	s0s1s2 = append(s0s1s2, c0c1[1:]...)
	if _, err := rw.Write(s0s1s2); err != nil {
		return err
	}

	_, err := io.ReadFull(rw, make([]byte, c1Size))
	return err
}

// A Publication is one publish to a Server.
type Publication struct {
	// Index counts the publishes of the stream, from 0.
	Index int
	// At is when the publish came.
	At time.Time

	streamID uint32

	wmu sync.Mutex
	w   *chunkWriter

	mu       sync.Mutex
	tags     []*media.FLVTag
	closedAt time.Time
}

// Accept answers that the publish started.
func (p *Publication) Accept() error {
	return p.Status("status", "NetStream.Publish.Start", "Start publishing")
}

// Status sends an onStatus.
func (p *Publication) Status(level, code, description string) error {
	return p.send(p.streamID, "onStatus", float64(0), nil,
		map[string]any{"level": level, "code": code, "description": description})
}

func (p *Publication) send(streamID uint32, values ...any) error {
	b, err := EncodeAMF0(values...)
	if err != nil {
		return err
	}
	p.wmu.Lock()
	defer p.wmu.Unlock()
	return p.w.WriteMessage(csidCommand, &Message{Type: MsgCommandAMF0, StreamID: streamID, Payload: b})
}

// Tags are the audio, video and script tags it sent so far, in order.
func (p *Publication) Tags() []*media.FLVTag {
	p.mu.Lock()
	defer p.mu.Unlock()
	return append([]*media.FLVTag(nil), p.tags...)
}

// ClosedAt is when its connection closed, or zero while it is open.
func (p *Publication) ClosedAt() time.Time {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.closedAt
}

func (p *Publication) record(tag *media.FLVTag) {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.tags = append(p.tags, tag)
}

func (p *Publication) end() {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.closedAt = time.Now()
}
