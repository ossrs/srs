// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

//go:build !windows

package srt

import (
	"context"
	"fmt"
	"regexp"
	"strconv"
	"time"

	zsrt "github.com/zsiec/srtgo"
)

var platformClients = []Client{GoSRT, Zsiec, Libsrt}

type zsiecClient struct{}

func (zsiecClient) Name() string { return "zsiec" }

// zsiecPacket is the payload of a buffer's packet, as libsrt counts it, MSS
// less the IP and UDP headers: zsiec sizes its buffers in packets.
func zsiecPacket(mss int) int {
	if mss == 0 {
		mss = zsrt.DefaultMSS
	}
	return mss - 28
}

func (zsiecClient) Dial(ctx context.Context, addr string, opts Options) (*Conn, error) {
	if err := checkOptions(opts); err != nil {
		return nil, err
	}
	if opts.TSBPDMode != nil {
		return nil, fmt.Errorf("zsiec has no tsbpdmode option: always on in live mode")
	}
	if opts.TLPktDrop != nil {
		return nil, fmt.Errorf("zsiec has no tlpktdrop option: always on in live mode")
	}
	cfg := zsrt.DefaultConfig()
	cfg.StreamID = opts.StreamID
	cfg.Passphrase = opts.Passphrase
	cfg.KeyLength = opts.PBKeyLen
	if opts.Latency != 0 {
		cfg.Latency = opts.Latency
	}
	if recv, peer, ok := recvPeerLatency(opts); ok {
		cfg.RecvLatency, cfg.PeerLatency = recv, peer
	}
	if opts.PeerIdleTimeout != 0 {
		cfg.PeerIdleTimeout = opts.PeerIdleTimeout
	}
	cfg.PayloadSize = opts.PayloadSize
	if opts.MSS != 0 {
		cfg.MSS = opts.MSS
	}
	if opts.MaxBW != 0 {
		cfg.MaxBW = opts.MaxBW
	}
	if opts.SendBuf != 0 {
		cfg.SendBufSize = opts.SendBuf / zsiecPacket(opts.MSS)
	}
	if opts.RecvBuf != 0 {
		cfg.RecvBufSize = opts.RecvBuf / zsiecPacket(opts.MSS)
	}
	// Close at once, as gosrt does, not after draining for up to 1s.
	cfg.Linger = -1
	cfg.ConnTimeout = handshakeTimeout(ctx, opts)

	if err := ctx.Err(); err != nil {
		return nil, err
	}
	c, err := zsrt.Dial(addr, cfg)
	if err != nil {
		return nil, zsiecRejectOf(err)
	}
	return &Conn{c: zsiecLink{c}, client: "zsiec"}, nil
}

// zsiecRejectedRE is how zsiec reports a refused handshake, with the reason
// in decimal.
var zsiecRejectedRE = regexp.MustCompile(`connection rejected \(code ([0-9]+)\)`)

// zsiecRejectOf returns a *RejectError for zsiec's error of a refused
// handshake, and err otherwise.
func zsiecRejectOf(err error) error {
	m := zsiecRejectedRE.FindStringSubmatch(err.Error())
	if m == nil {
		return err
	}
	reason, perr := strconv.Atoi(m[1])
	if perr != nil {
		return err
	}
	return &RejectError{Reason: reason}
}

type zsiecLink struct{ *zsrt.Conn }

func (l zsiecLink) negotiated() (mss, flowWindow int) {
	s := l.Stats(false)
	return s.NegotiatedMSS, s.FlowWindow
}

func (l zsiecLink) tsbpd() (recv, send time.Duration) {
	// zsiec leaves MsRcvTsbPdDelay and MsSndTsbPdDelay at zero.
	s := l.Stats(false)
	return s.NegotiatedLatency, s.PeerLatency
}
