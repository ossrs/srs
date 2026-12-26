// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

//go:build !windows

package srt

import (
	"testing"

	zsrt "github.com/zsiec/srtgo"
)

const wantClients = "[gosrt zsiec libsrt]"

// listenZsiec is a zsiec/srtgo listener; it gets the stream ID from its
// accept gate, by the caller's address.
func listenZsiec(t *testing.T, passphrase string, keylen int, serve func(c peer, streamID string)) string {
	t.Helper()
	cfg := zsrt.DefaultConfig()
	cfg.Passphrase = passphrase
	cfg.KeyLength = keylen
	cfg.Linger = -1
	ln, err := zsrt.Listen("127.0.0.1:0", cfg)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { ln.Close() })
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			go serve(c, c.StreamID())
		}
	}()
	return ln.Addr().String()
}
