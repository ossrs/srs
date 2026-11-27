// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package srt

import (
	"context"
	"errors"
)

var platformClients = []Client{GoSRT}

type zsiecClient struct{}

func (zsiecClient) Name() string { return "zsiec" }

func (zsiecClient) Dial(ctx context.Context, addr string, opts Options) (*Conn, error) {
	return nil, errors.New("zsiec/srtgo does not compile on Windows")
}

func (zsiecClient) DialGroup(ctx context.Context, mode GroupMode, links []string, opts Options) (*Conn, error) {
	return nil, errors.New("zsiec/srtgo does not compile on Windows")
}
