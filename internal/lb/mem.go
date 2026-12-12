// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"context"
	"fmt"
	"math/rand"
	"slices"
	stdSync "sync"
	"time"

	"srsx/internal/env"
	"srsx/internal/errors"
	"srsx/internal/logger"
	"srsx/internal/sync"
)

type memoryLoadBalancer struct {
	environment env.ProxyEnvironment

	servers sync.Map[string, *OriginServer]
	picked  sync.Map[string, string]

	rtcLock     stdSync.Mutex
	rtcSessions map[string]*storedRTCSession
	rtcEnded    map[string]time.Time

	hlsLock     stdSync.Mutex
	hlsSessions map[string]*storedHLSSession

	// A field, not a package global, so concurrent tests can each set their own.
	keepaliveInterval time.Duration
	// How often the picks of dead origins are deleted; the origin TTL when zero.
	pickSweepInterval time.Duration

	originServerTTL time.Duration
	rtcSessionTTL   time.Duration
	hlsSessionTTL   time.Duration
}

func NewMemoryLoadBalancer(environment env.ProxyEnvironment) OriginLoadBalancer {
	return &memoryLoadBalancer{
		environment:       environment,
		servers:           sync.NewMap[string, *OriginServer](),
		picked:            sync.NewMap[string, string](),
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

	pickSweepInterval := v.pickSweepInterval
	if pickSweepInterval <= 0 {
		pickSweepInterval = originServerTTL
	}
	go func() {
		for {
			select {
			case <-ctx.Done():
				return
			case <-time.After(pickSweepInterval):
				v.expirePicks()
			}
		}
	}()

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
				alive := *server
				alive.UpdatedAt = time.Now()
				if err := v.Update(ctx, &alive); err != nil {
					logger.Warn(ctx, "update default SRS %+v failed, %+v", &alive, err)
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
	return v.pick(streamURL, nil)
}

func (v *memoryLoadBalancer) Repick(ctx context.Context, streamURL string, failed []*OriginServer) (*OriginServer, error) {
	return v.pick(streamURL, originIDs(failed))
}

// Keeps the stream's pick while it is one of the candidates, else picks a candidate at random.
// The candidates are the origins within their TTL except the excluded ones, or every origin
// except them when none is within its TTL.
func (v *memoryLoadBalancer) pick(streamURL string, excludeIDs []string) (*OriginServer, error) {
	var servers []*OriginServer
	v.servers.Range(func(id string, server *OriginServer) bool {
		if !slices.Contains(excludeIDs, id) && v.alive(server) {
			servers = append(servers, server)
		}
		return true
	})

	if len(servers) == 0 {
		v.servers.Range(func(id string, server *OriginServer) bool {
			if !slices.Contains(excludeIDs, id) {
				servers = append(servers, server)
			}
			return true
		})
	}

	if len(servers) == 0 {
		if len(excludeIDs) > 0 {
			return nil, fmt.Errorf("no server available for %v except %v", streamURL, excludeIDs)
		}
		return nil, fmt.Errorf("no server available for %v", streamURL)
	}

	for {
		pickedID, ok := v.picked.Load(streamURL)
		if ok {
			for _, server := range servers {
				if server.ID() == pickedID {
					return server, nil
				}
			}
		}

		server := servers[rand.Intn(len(servers))]
		if ok {
			if v.picked.CompareAndSwap(streamURL, pickedID, server.ID()) {
				return server, nil
			}
		} else if _, loaded := v.picked.LoadOrStore(streamURL, server.ID()); !loaded {
			return server, nil
		}
	}
}

func (v *memoryLoadBalancer) alive(server *OriginServer) bool {
	return time.Since(server.UpdatedAt) < v.originServerTTL
}

// Deletes the picks of origins past their TTL or no longer known, which Pick would replace
// anyway, so the picks of a dead origin's streams do not stay forever.
func (v *memoryLoadBalancer) expirePicks() {
	v.picked.Range(func(streamURL string, pickedID string) bool {
		if server, ok := v.servers.Load(pickedID); !ok || !v.alive(server) {
			v.picked.CompareAndDelete(streamURL, pickedID)
		}
		return true
	})
}

// A stored WebRTC session, which ends at its deadline as a Redis key expires.
type storedRTCSession struct {
	session  RTCSession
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

func (v *memoryLoadBalancer) storeRTC(session *RTCSession) {
	v.rtcSessions[session.Ufrag] = &storedRTCSession{*session, time.Now().Add(2 * v.rtcSessionTTL)}
}

func (v *memoryLoadBalancer) CreateRTC(ctx context.Context, session *RTCSession) error {
	v.rtcLock.Lock()
	defer v.rtcLock.Unlock()

	if v.rtcSessionOf(session.Ufrag) != nil {
		return errors.Errorf("WebRTC session %v exists", session.Ufrag)
	}
	v.storeRTC(session)
	return nil
}

func (v *memoryLoadBalancer) UpdateRTC(ctx context.Context, session *RTCSession) error {
	v.rtcLock.Lock()
	defer v.rtcLock.Unlock()

	if v.rtcSessionOf(session.Ufrag) == nil {
		return ErrNoRTCSession
	}
	v.storeRTC(session)
	return nil
}

func (v *memoryLoadBalancer) LoadRTC(ctx context.Context, ufrag string) (*RTCSession, error) {
	v.rtcLock.Lock()
	defer v.rtcLock.Unlock()

	stored := v.rtcSessionOf(ufrag)
	if stored == nil {
		return nil, nil
	}
	session := stored.session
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
