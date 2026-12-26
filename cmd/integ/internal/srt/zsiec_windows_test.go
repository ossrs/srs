// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package srt

import "testing"

const wantClients = "[gosrt]"

func listenZsiec(t *testing.T, passphrase string, keylen int, serve func(c peer, streamID string)) string {
	t.Helper()
	t.Skip("zsiec/srtgo does not compile on Windows")
	return ""
}
