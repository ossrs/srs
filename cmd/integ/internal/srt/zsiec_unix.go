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
	cfg, err := zsiecConfig(ctx, opts)
	if err != nil {
		return nil, err
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	c, err := zsrt.Dial(addr, cfg)
	if err != nil {
		return nil, zsiecRejectOf(err)
	}
	return &Conn{c: zsiecLink{c}, client: "zsiec"}, nil
}

// zsiecConfig is zsiec's config of opts.
func zsiecConfig(ctx context.Context, opts Options) (zsrt.Config, error) {
	if err := checkOptions(opts); err != nil {
		return zsrt.Config{}, err
	}
	if opts.TSBPDMode != nil {
		return zsrt.Config{}, fmt.Errorf("zsiec has no tsbpdmode option: always on in live mode")
	}
	if opts.TLPktDrop != nil {
		return zsrt.Config{}, fmt.Errorf("zsiec has no tlpktdrop option: always on in live mode")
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
	return cfg, nil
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

// DialGroup calls each link with zsiec's Group, one after another. Its
// handshake does not say the link is a group member, so a libsrt listener
// takes each link as a connection of its own.
func (zsiecClient) DialGroup(ctx context.Context, mode GroupMode, links []string, opts Options) (*Conn, error) {
	modes := map[GroupMode]zsrt.GroupMode{GroupBroadcast: zsrt.GroupBroadcast, GroupBackup: zsrt.GroupBackup}
	zmode, ok := modes[mode]
	if !ok {
		return nil, fmt.Errorf("zsiec: no group mode %q", mode)
	}
	cfg, err := zsiecConfig(ctx, opts)
	if err != nil {
		return nil, err
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	g := zsrt.NewGroup(zmode)
	for i, addr := range links {
		if err := g.Connect(addr, cfg, i+1, 0); err != nil {
			g.Close()
			return nil, zsiecRejectOf(err)
		}
	}
	return &Conn{c: zsiecGroupLink{g}, client: "zsiec"}, nil
}

// A zsiecGroupLink is a zsiec Group, which tells neither the TSBPD delays nor
// what the handshake agreed.
type zsiecGroupLink struct{ *zsrt.Group }

func (l zsiecGroupLink) tsbpd() (recv, send time.Duration) { return 0, 0 }

func (l zsiecGroupLink) negotiated() (mss, flowWindow int) { return 0, 0 }

func (l zsiecGroupLink) links() int {
	n := 0
	for _, m := range l.Members() {
		if m.Status != zsrt.MemberBroken {
			n++
		}
	}
	return n
}
