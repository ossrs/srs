// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"slices"
	"testing"
)

// Each upstream gives the timestamps of its own pull. The viewers play one
// timeline: the first upstream as it is, each later one on from the last
// timestamp they got, never below zero.
func TestJitter_ViewersPlayOneTimeline(t *testing.T) {
	for _, c := range []struct {
		name      string
		upstreams [][]uint64
		want      []uint64
	}{
		{"FirstUpstreamAsItIs", [][]uint64{{5000, 5040, 5080}}, []uint64{5000, 5040, 5080}},
		{"ForwardJumpInOnePull", [][]uint64{{0, 40, 9000, 9040}}, []uint64{0, 40, 9000, 9040}},
		{"NextUpstreamFromZero", [][]uint64{{0, 9960, 10000}, {0, 0, 40}}, []uint64{0, 9960, 10000, 10000, 10000, 10040}},
		{"NextUpstreamAhead", [][]uint64{{0, 40}, {90000, 90040}}, []uint64{0, 40, 40, 80}},
		{"BackwardInNextUpstream", [][]uint64{{0, 1000}, {500, 0, 540}}, []uint64{0, 1000, 1000, 500, 1040}},
		{"UpstreamWithoutMessages", [][]uint64{{0, 1000}, {}, {200, 240}}, []uint64{0, 1000, 1000, 1040}},
		{"ThreeUpstreams", [][]uint64{{0, 9960, 10000}, {0, 0, 40}, {5000, 5040}}, []uint64{0, 9960, 10000, 10000, 10000, 10040, 10040, 10080}},
		{"NeverBelowZero", [][]uint64{{100}, {5000, 0, 40}}, []uint64{100, 100, 0, 0}},
	} {
		t.Run(c.name, func(t *testing.T) {
			var j jitter
			var got []uint64
			for _, timestamps := range c.upstreams {
				j.newUpstream()
				for _, ts := range timestamps {
					m := &Message{Timestamp: ts}
					j.correct(m)
					got = append(got, m.Timestamp)
				}
			}

			if !slices.Equal(got, c.want) {
				t.Fatalf("timeline %v, want %v", got, c.want)
			}
		})
	}
}
