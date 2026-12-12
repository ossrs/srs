// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"context"
	"errors"
	"fmt"
	"strings"
	"time"

	"srsx/internal/hooks"
)

// DefaultRTCSessionTTL is how long a WebRTC session lives after the client's last packet, unless
// PROXY_RTC_SESSION_TTL sets it.
const DefaultRTCSessionTTL = 120 * time.Second

func parseOriginServerTTL(value string) (time.Duration, error) {
	return parseTTL("PROXY_ORIGIN_SERVER_TTL", value, 300*time.Second)
}

// ParseRTCSessionTTL parses PROXY_RTC_SESSION_TTL, a positive Go duration, DefaultRTCSessionTTL when empty.
func ParseRTCSessionTTL(value string) (time.Duration, error) {
	return parseTTL("PROXY_RTC_SESSION_TTL", value, DefaultRTCSessionTTL)
}

// DefaultHLSSessionTTL is how long an HLS session lives after the viewer's last request, unless
// PROXY_HLS_SESSION_TTL sets it. It is twice the default hls_window of SRS, after which SRS ends
// its own HLS sessions.
const DefaultHLSSessionTTL = 120 * time.Second

// ParseHLSSessionTTL parses PROXY_HLS_SESSION_TTL, a positive Go duration, DefaultHLSSessionTTL when empty.
func ParseHLSSessionTTL(value string) (time.Duration, error) {
	return parseTTL("PROXY_HLS_SESSION_TTL", value, DefaultHLSSessionTTL)
}

func parseTTL(name, value string, defaultTTL time.Duration) (time.Duration, error) {
	if value == "" {
		return defaultTTL, nil
	}

	ttl, err := time.ParseDuration(value)
	if err != nil {
		return 0, fmt.Errorf("invalid %v %q: %w", name, value, err)
	}
	if ttl <= 0 {
		return 0, fmt.Errorf("invalid %v %q: must be positive", name, value)
	}
	return ttl, nil
}

type OriginServer struct {
	IP string `json:"ip,omitempty"`
	// Configured by the user in SRS.
	DeviceID string `json:"device_id,omitempty"`
	// SRS stores it in a file, so it may stay the same after a restart.
	ServerID string `json:"server_id,omitempty"`
	// SRS makes a new one on each restart.
	ServiceID string   `json:"service_id,omitempty"`
	PID       string   `json:"pid,omitempty"`
	RTMP      []string `json:"rtmp,omitempty"`
	// The HTTP stream endpoints, not the HTTP API.
	HTTP      []string  `json:"http,omitempty"`
	HTTPS     []string  `json:"https,omitempty"`
	API       []string  `json:"api,omitempty"`
	SRT       []string  `json:"srt,omitempty"`
	RTC       []string  `json:"rtc,omitempty"`
	UpdatedAt time.Time `json:"update_at,omitempty"`
}

func (v *OriginServer) ID() string {
	return fmt.Sprintf("%v-%v-%v", v.ServerID, v.ServiceID, v.PID)
}

func originIDs(servers []*OriginServer) []string {
	var ids []string
	for _, server := range servers {
		ids = append(ids, server.ID())
	}
	return ids
}

func (v *OriginServer) String() string {
	return fmt.Sprintf("%v", v)
}

func (v *OriginServer) Format(f fmt.State, c rune) {
	switch c {
	case 'v', 's':
		if f.Flag('+') {
			var sb strings.Builder
			sb.WriteString(fmt.Sprintf("pid=%v, server=%v, service=%v", v.PID, v.ServerID, v.ServiceID))
			if v.DeviceID != "" {
				sb.WriteString(fmt.Sprintf(", device=%v", v.DeviceID))
			}
			if len(v.RTMP) > 0 {
				sb.WriteString(fmt.Sprintf(", rtmp=[%v]", strings.Join(v.RTMP, ",")))
			}
			if len(v.HTTP) > 0 {
				sb.WriteString(fmt.Sprintf(", http=[%v]", strings.Join(v.HTTP, ",")))
			}
			if len(v.HTTPS) > 0 {
				sb.WriteString(fmt.Sprintf(", https=[%v]", strings.Join(v.HTTPS, ",")))
			}
			if len(v.API) > 0 {
				sb.WriteString(fmt.Sprintf(", api=[%v]", strings.Join(v.API, ",")))
			}
			if len(v.SRT) > 0 {
				sb.WriteString(fmt.Sprintf(", srt=[%v]", strings.Join(v.SRT, ",")))
			}
			if len(v.RTC) > 0 {
				sb.WriteString(fmt.Sprintf(", rtc=[%v]", strings.Join(v.RTC, ",")))
			}
			sb.WriteString(fmt.Sprintf(", update=%v", v.UpdatedAt.Format("2006-01-02 15:04:05.999")))
			fmt.Fprintf(f, "SRS ip=%v, id=%v, %v", v.IP, v.ID(), sb.String())
		} else {
			fmt.Fprintf(f, "SRS ip=%v, id=%v", v.IP, v.ID())
		}
	default:
		fmt.Fprintf(f, "%v, fmt=%%%c", v, c)
	}
}

func NewOriginServer(opts ...func(*OriginServer)) *OriginServer {
	v := &OriginServer{}
	for _, opt := range opts {
		opt(v)
	}
	return v
}

// The WebRTC session of a client, which every proxy of the load balancer
// serves: a UDP load balancer may send the client's media to another proxy
// than its WHIP or WHEP request, and an L7 one its DELETE.
type RTCSession struct {
	// The ICE username of the client's STUN binding requests, the answer's
	// ufrag and the offer's with a colon between.
	Ufrag     string `json:"ufrag"`
	StreamURL string `json:"stream_url"`

	// The token in the Location of the answer, which a DELETE must carry.
	DeleteToken string `json:"delete_token,omitempty"`
	// The client that the start hook allowed, which gets the end hook.
	Client *hooks.Client `json:"client,omitempty"`

	// When a proxy last got a packet of the client.
	UpdatedAt time.Time `json:"updated_at"`
}

// The session is not stored, as it never was or has ended.
var ErrNoRTCSession = errors.New("no WebRTC session")

// The HLS session of a viewer, which every proxy of the load balancer serves:
// an L7 load balancer may send each request of a viewer to another proxy.
type HLSSession struct {
	// The SRS Proxy Backend HLS ID.
	SPBHID    string `json:"spbhid"`
	StreamURL string `json:"stream_url"`
	FullURL   string `json:"full_url"`

	// The paths of the segments in the last two playlists of the session.
	Segments     []string `json:"segments,omitempty"`
	LastSegments []string `json:"last_segments,omitempty"`

	// When a proxy last served a playlist of the session.
	UpdatedAt time.Time `json:"updated_at"`
}

// The session is not stored, as it never was or has ended.
var ErrNoHLSSession = errors.New("no HLS session")

type HLSService interface {
	// Stores a new session, and fails when its spbhid is taken.
	CreateHLS(ctx context.Context, session *HLSSession) error
	// Replaces a stored session, or returns ErrNoHLSSession.
	UpdateHLS(ctx context.Context, session *HLSSession) error
	// The stored session of a spbhid, or nil.
	LoadHLS(ctx context.Context, spbhid string) (*HLSSession, error)
	DeleteHLS(ctx context.Context, spbhid string) error
}

type OriginService interface {
	// Called for each registration or heartbeat of an origin server.
	Update(ctx context.Context, server *OriginServer) error
	// Returns the origin picked for the stream, or picks one when there is none or the picked
	// origin is past its TTL.
	Pick(ctx context.Context, streamURL string) (*OriginServer, error)
	// Picks another origin for the stream after the failed ones could not be reached. If the stream
	// is already picked to another live origin, returns that one, so every caller moves to the
	// same origin.
	Repick(ctx context.Context, streamURL string, failed []*OriginServer) (*OriginServer, error)
}

// The dial of an origin failed, so the origin got nothing. Only such an origin
// is re-picked: one that answers may still hold the stream's publisher.
var ErrOriginUnreachable = errors.New("origin unreachable")

type RTCService interface {
	// Stores a new session, and fails when its ufrag is taken.
	CreateRTC(ctx context.Context, session *RTCSession) error
	// Replaces a stored session, or returns ErrNoRTCSession.
	UpdateRTC(ctx context.Context, session *RTCSession) error
	// The stored session of a ufrag, or nil.
	LoadRTC(ctx context.Context, ufrag string) (*RTCSession, error)
	// Ends a session: deletes it, and returns whether this call is the first to
	// end it. An ended session leaves a mark for twice the TTL, so one of the
	// proxies that serve it sends its end hook, even when the load balancer
	// lost it.
	DeleteRTC(ctx context.Context, ufrag string) (bool, error)
}

type OriginLoadBalancer interface {
	OriginService
	RTCService
	HLSService
	Initialize(ctx context.Context) error
}
