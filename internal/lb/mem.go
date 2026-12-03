// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"context"
	"encoding/json"
	"fmt"
	"math/rand"
	stdSync "sync"
	"time"

	"srsx/internal/env"
	"srsx/internal/errors"
	"srsx/internal/logger"
	"srsx/internal/sync"
)

type memoryLoadBalancer struct {
	environment env.ProxyEnvironment
	servers     sync.Map[string, *OriginServer]
	picked      sync.Map[string, *OriginServer]
	rtcLock     stdSync.Mutex
	rtcSessions map[string]*storedRTCSession
	rtcEnded    map[string]time.Time
	hlsLock     stdSync.Mutex
	hlsSessions map[string]*storedHLSSession
	// A field, not a package global, so concurrent tests can each set their own.
	keepaliveInterval time.Duration
	originServerTTL   time.Duration
	rtcSessionTTL     time.Duration
	hlsSessionTTL     time.Duration
}

func NewMemoryLoadBalancer(environment env.ProxyEnvironment) OriginLoadBalancer {
	return &memoryLoadBalancer{
		environment:       environment,
		servers:           sync.NewMap[string, *OriginServer](),
		picked:            sync.NewMap[string, *OriginServer](),
		rtcSessions:       make(map[string]*storedRTCSession),
		rtcEnded:          make(map[string]time.Time),
		hlsSessions:       make(map[string]*storedHLSSession),
		keepaliveInterval: 30 * time.Second,
	}
}

func (v *memoryLoadBalancer) Initialize(ctx context.Context) error {
	originServerTTL, err := parseOriginServerTTL(v.environment.OriginServerTTL())
	if err != nil {
		return err
	}
	v.originServerTTL = originServerTTL

	rtcSessionTTL, err := ParseRTCSessionTTL(v.environment.RTCSessionTTL())
	if err != nil {
		return err
	}
	v.rtcSessionTTL = rtcSessionTTL

	hlsSessionTTL, err := ParseHLSSessionTTL(v.environment.HLSSessionTTL())
	if err != nil {
		return err
	}
	v.hlsSessionTTL = hlsSessionTTL

	server, err := NewDefaultOriginServerForDebugging(v.environment)
	if err != nil {
		return errors.Wrapf(err, "initialize default SRS")
	}

	if server == nil {
		return nil
	}

	if err := v.Update(ctx, server); err != nil {
		return errors.Wrapf(err, "update default SRS %+v", server)
	}

	go func() {
		for {
			select {
			case <-ctx.Done():
				return
			case <-time.After(v.keepaliveInterval):
				if err := v.Update(ctx, server); err != nil {
					logger.Warn(ctx, "update default SRS %+v failed, %+v", server, err)
				}
			}
		}
	}()
	logger.Debug(ctx, "MemoryLB: Initialize default SRS media server, %+v", server)
	return nil
}

func (v *memoryLoadBalancer) Update(ctx context.Context, server *OriginServer) error {
	v.servers.Store(server.ID(), server)
	return nil
}

func (v *memoryLoadBalancer) Pick(ctx context.Context, streamURL string) (*OriginServer, error) {
	if server, ok := v.picked.Load(streamURL); ok {
		return server, nil
	}

	var servers []*OriginServer
	v.servers.Range(func(key string, server *OriginServer) bool {
		if time.Since(server.UpdatedAt) < v.originServerTTL {
			servers = append(servers, server)
		}
		return true
	})

	if len(servers) == 0 {
		v.servers.Range(func(key string, server *OriginServer) bool {
			servers = append(servers, server)
			return true
		})
	}

	if len(servers) == 0 {
		return nil, fmt.Errorf("no server available for %v", streamURL)
	}

	server := servers[rand.Intn(len(servers))]
	v.picked.Store(streamURL, server)
	return server, nil
}

// A stored WebRTC session, which ends at its deadline as a Redis key expires.
// It holds the session as JSON, as Redis does, so a proxy that loads it shares
// nothing with the proxy that stored it.
type storedRTCSession struct {
	data     []byte
	deadline time.Time
}

// A session lives for twice the TTL after its last update, so a proxy that
// looks for its end can still read it.
func (v *memoryLoadBalancer) rtcSessionOf(ufrag string) *storedRTCSession {
	stored, ok := v.rtcSessions[ufrag]
	if !ok {
		return nil
	}
	if time.Now().After(stored.deadline) {
		delete(v.rtcSessions, ufrag)
		return nil
	}
	return stored
}

func (v *memoryLoadBalancer) storeRTC(session *RTCSession) error {
	b, err := json.Marshal(session)
	if err != nil {
		return errors.Wrapf(err, "marshal WebRTC session %v", session.Ufrag)
	}
	v.rtcSessions[session.Ufrag] = &storedRTCSession{b, time.Now().Add(2 * v.rtcSessionTTL)}
	return nil
}

func (v *memoryLoadBalancer) CreateRTC(ctx context.Context, session *RTCSession) error {
	v.rtcLock.Lock()
	defer v.rtcLock.Unlock()

	if v.rtcSessionOf(session.Ufrag) != nil {
		return errors.Errorf("WebRTC session %v exists", session.Ufrag)
	}
	return v.storeRTC(session)
}

func (v *memoryLoadBalancer) UpdateRTC(ctx context.Context, session *RTCSession) error {
	v.rtcLock.Lock()
	defer v.rtcLock.Unlock()

	if v.rtcSessionOf(session.Ufrag) == nil {
		return ErrNoRTCSession
	}
	return v.storeRTC(session)
}

func (v *memoryLoadBalancer) LoadRTC(ctx context.Context, ufrag string) (*RTCSession, error) {
	v.rtcLock.Lock()
	defer v.rtcLock.Unlock()

	stored := v.rtcSessionOf(ufrag)
	if stored == nil {
		return nil, nil
	}
	var session RTCSession
	if err := json.Unmarshal(stored.data, &session); err != nil {
		return nil, errors.Wrapf(err, "unmarshal WebRTC session %v", ufrag)
	}
	return &session, nil
}

func (v *memoryLoadBalancer) DeleteRTC(ctx context.Context, ufrag string) (bool, error) {
	v.rtcLock.Lock()
	defer v.rtcLock.Unlock()

	delete(v.rtcSessions, ufrag)
	if deadline, ok := v.rtcEnded[ufrag]; ok && time.Now().Before(deadline) {
		return false, nil
	}
	v.rtcEnded[ufrag] = time.Now().Add(2 * v.rtcSessionTTL)
	return true, nil
}

// A stored HLS session, which ends at its deadline as a Redis key expires.
type storedHLSSession struct {
	session  HLSSession
	deadline time.Time
}

// A session lives for twice the TTL after its last update, so the proxy that
// started it can still read it when it looks for the end.
func (v *memoryLoadBalancer) hlsSessionOf(spbhid string) *storedHLSSession {
	stored, ok := v.hlsSessions[spbhid]
	if !ok {
		return nil
	}
	if time.Now().After(stored.deadline) {
		delete(v.hlsSessions, spbhid)
		return nil
	}
	return stored
}

func (v *memoryLoadBalancer) CreateHLS(ctx context.Context, session *HLSSession) error {
	v.hlsLock.Lock()
	defer v.hlsLock.Unlock()

	if v.hlsSessionOf(session.SPBHID) != nil {
		return errors.Errorf("HLS session %v exists", session.SPBHID)
	}
	v.hlsSessions[session.SPBHID] = &storedHLSSession{*session, time.Now().Add(2 * v.hlsSessionTTL)}
	return nil
}

func (v *memoryLoadBalancer) UpdateHLS(ctx context.Context, session *HLSSession) error {
	v.hlsLock.Lock()
	defer v.hlsLock.Unlock()

	if v.hlsSessionOf(session.SPBHID) == nil {
		return ErrNoHLSSession
	}
	v.hlsSessions[session.SPBHID] = &storedHLSSession{*session, time.Now().Add(2 * v.hlsSessionTTL)}
	return nil
}

func (v *memoryLoadBalancer) LoadHLS(ctx context.Context, spbhid string) (*HLSSession, error) {
	v.hlsLock.Lock()
	defer v.hlsLock.Unlock()

	stored := v.hlsSessionOf(spbhid)
	if stored == nil {
		return nil, nil
	}
	session := stored.session
	return &session, nil
}

func (v *memoryLoadBalancer) DeleteHLS(ctx context.Context, spbhid string) error {
	v.hlsLock.Lock()
	defer v.hlsLock.Unlock()

	delete(v.hlsSessions, spbhid)
	return nil
}
