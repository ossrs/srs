// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

// Corrects the timestamps of the upstreams into the one timeline the viewers
// of a hub play, as SRS's time_jitter does for the players of a source. The
// origin already corrects the jumps within one pull by its own time_jitter, but
// each pull starts a timeline of its own, such as from zero after the origin's
// publisher came back, or another origin after a failover.
type jitter struct {
	played bool
	last   uint64

	rebase bool
	shift  int64
}

// Starts the timeline of a new upstream, whose first message continues from the
// last timestamp the viewers got.
func (v *jitter) newUpstream() {
	v.rebase = v.played
}

func (v *jitter) correct(m *Message) {
	if v.rebase {
		v.shift, v.rebase = int64(v.last)-int64(m.Timestamp), false
	}

	m.Timestamp = uint64(max(int64(m.Timestamp)+v.shift, 0))
	v.played, v.last = true, max(v.last, m.Timestamp)
}
