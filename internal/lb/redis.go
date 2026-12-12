// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"context"
	"encoding/json"
	"fmt"
	"math/rand"
	"slices"
	"strconv"
	"time"

	"github.com/go-redis/redis/v8"

	"srsx/internal/env"
	"srsx/internal/errors"
	"srsx/internal/logger"
	"srsx/internal/redisclient"
)

type redisLoadBalancer struct {
	environment env.ProxyEnvironment
	rdb         redisclient.RedisClient

	// newClient and keepaliveInterval are fields, not package globals, so
	// concurrent tests can each set their own.
	newClient         func(addr, password string, db int) redisclient.RedisClient
	keepaliveInterval time.Duration

	originServerTTL time.Duration
	rtcSessionTTL   time.Duration
	hlsSessionTTL   time.Duration
}

func NewRedisLoadBalancer(environment env.ProxyEnvironment) OriginLoadBalancer {
	return &redisLoadBalancer{
		environment:       environment,
		newClient:         redisclient.New,
		keepaliveInterval: 30 * time.Second,
		rtcSessionTTL:     DefaultRTCSessionTTL,
		hlsSessionTTL:     DefaultHLSSessionTTL,
	}
}

func (v *redisLoadBalancer) Initialize(ctx context.Context) error {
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

	redisDatabase, err := strconv.Atoi(v.environment.RedisDB())
	if err != nil {
		return errors.Wrapf(err, "invalid PROXY_REDIS_DB %v", v.environment.RedisDB())
	}

	rdb := v.newClient(
		fmt.Sprintf("%v:%v", v.environment.RedisHost(), v.environment.RedisPort()),
		v.environment.RedisPassword(),
		redisDatabase,
	)
	v.rdb = rdb

	if err := rdb.Ping(ctx).Err(); err != nil {
		return errors.Wrapf(err, "unable to connect to redis %v", rdb.String())
	}
	logger.Debug(ctx, "RedisLB: connected to redis %v ok", rdb.String())

	server, err := NewDefaultOriginServerForDebugging(v.environment)
	if err != nil {
		return errors.Wrapf(err, "initialize default SRS")
	}

	if server != nil {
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
		logger.Debug(ctx, "RedisLB: Initialize default SRS media server, %+v", server)
	}
	return nil
}

func (v *redisLoadBalancer) Update(ctx context.Context, server *OriginServer) error {
	b, err := json.Marshal(server)
	if err != nil {
		return errors.Wrapf(err, "marshal server %+v", server)
	}

	key := v.redisKeyServer(server.ID())
	if err = v.rdb.Set(ctx, key, b, v.originServerTTL).Err(); err != nil {
		return errors.Wrapf(err, "set key=%v server %+v", key, server)
	}

	var serverKeys []string
	if b, err := v.rdb.Get(ctx, v.redisKeyServers()).Bytes(); err == nil {
		if err := json.Unmarshal(b, &serverKeys); err != nil {
			return errors.Wrapf(err, "unmarshal key=%v servers %v", v.redisKeyServers(), string(b))
		}
	}

	for i := len(serverKeys) - 1; i >= 0; i-- {
		if _, err := v.rdb.Get(ctx, serverKeys[i]).Bytes(); err != nil {
			serverKeys = append(serverKeys[:i], serverKeys[i+1:]...)
		}
	}

	var found bool
	for _, serverKey := range serverKeys {
		if serverKey == key {
			found = true
			break
		}
	}
	if !found {
		serverKeys = append(serverKeys, key)
	}

	b, err = json.Marshal(serverKeys)
	if err != nil {
		return errors.Wrapf(err, "marshal servers %+v", serverKeys)
	}
	if err = v.rdb.Set(ctx, v.redisKeyServers(), b, 0).Err(); err != nil {
		return errors.Wrapf(err, "set key=%v servers %+v", v.redisKeyServers(), serverKeys)
	}

	return nil
}

func (v *redisLoadBalancer) Pick(ctx context.Context, streamURL string) (*OriginServer, error) {
	return v.pick(ctx, streamURL, nil)
}

func (v *redisLoadBalancer) Repick(ctx context.Context, streamURL string, failed []*OriginServer) (*OriginServer, error) {
	var excludeKeys []string
	for _, id := range originIDs(failed) {
		excludeKeys = append(excludeKeys, v.redisKeyServer(id))
	}
	return v.pick(ctx, streamURL, excludeKeys)
}

// Sets the stream's pick only while it is still the pick the caller read, "" for none.
const redisReplacePick = `if (redis.call('GET', KEYS[1]) or '') ~= ARGV[1] then
	return 0
end
redis.call('SET', KEYS[1], ARGV[2])
return 1`

// Keeps the stream's pick while its origin key lives and is not an excluded one, else picks a
// live origin of the server list at random. Redis expires the key of an origin past its TTL, so
// its picks are replaced here.
func (v *redisLoadBalancer) pick(ctx context.Context, streamURL string, excludeKeys []string) (*OriginServer, error) {
	key := v.redisKeyURL(streamURL)

	for {
		pickedKey, err := v.rdb.Get(ctx, key).Result()
		if err != nil && err != redis.Nil {
			return nil, errors.Wrapf(err, "get key=%v", key)
		}

		if pickedKey != "" && !slices.Contains(excludeKeys, pickedKey) {
			if b, err := v.rdb.Get(ctx, pickedKey).Bytes(); err == nil && len(b) > 0 {
				var server OriginServer
				if err := json.Unmarshal(b, &server); err != nil {
					return nil, errors.Wrapf(err, "unmarshal key=%v server %v", key, string(b))
				}

				return &server, nil
			}
		}

		serverKey, server, err := v.randomServer(ctx, streamURL, excludeKeys)
		if err != nil {
			return nil, err
		}

		replaced, err := v.rdb.Eval(ctx, redisReplacePick, []string{key}, pickedKey, serverKey).Int()
		if err != nil {
			return nil, errors.Wrapf(err, "set key=%v server %v", key, serverKey)
		}
		if replaced == 1 {
			return server, nil
		}
	}
}

// A live origin of the server list, at random, except the excluded ones.
func (v *redisLoadBalancer) randomServer(ctx context.Context, streamURL string, excludeKeys []string) (string, *OriginServer, error) {
	var listedKeys []string
	if b, err := v.rdb.Get(ctx, v.redisKeyServers()).Bytes(); err == nil {
		if err := json.Unmarshal(b, &listedKeys); err != nil {
			return "", nil, errors.Wrapf(err, "unmarshal key=%v servers %v", v.redisKeyServers(), string(b))
		}
	}

	var serverKeys []string
	for _, serverKey := range listedKeys {
		if !slices.Contains(excludeKeys, serverKey) {
			serverKeys = append(serverKeys, serverKey)
		}
	}

	if len(serverKeys) == 0 {
		if len(excludeKeys) > 0 {
			return "", nil, fmt.Errorf("no server available for %v except %v", streamURL, excludeKeys)
		}
		return "", nil, fmt.Errorf("no server available for %v", streamURL)
	}

	// Redis expires the key of a dead server, but the server list keeps it until
	// the next Update, so try every listed server in a random order.
	var serverKey string
	var server OriginServer
	for _, i := range rand.Perm(len(serverKeys)) {
		tryServerKey := serverKeys[i]
		b, err := v.rdb.Get(ctx, tryServerKey).Bytes()
		if err == nil && len(b) > 0 {
			if err := json.Unmarshal(b, &server); err != nil {
				return "", nil, errors.Wrapf(err, "unmarshal key=%v server %v", tryServerKey, string(b))
			}

			serverKey = tryServerKey
			break
		}
	}
	if serverKey == "" {
		return "", nil, errors.Errorf("no server available in %v for %v", serverKeys, streamURL)
	}

	return serverKey, &server, nil
}

func (v *redisLoadBalancer) CreateRTC(ctx context.Context, session *RTCSession) error {
	b, err := json.Marshal(session)
	if err != nil {
		return errors.Wrapf(err, "marshal WebRTC session %v", session.Ufrag)
	}

	key := v.redisKeyUfrag(session.Ufrag)
	created, err := v.rdb.SetNX(ctx, key, b, 2*v.rtcSessionTTL).Result()
	if err != nil {
		return errors.Wrapf(err, "set key=%v WebRTC session", key)
	}
	if !created {
		return errors.Errorf("key=%v WebRTC session exists", key)
	}
	return nil
}

func (v *redisLoadBalancer) UpdateRTC(ctx context.Context, session *RTCSession) error {
	b, err := json.Marshal(session)
	if err != nil {
		return errors.Wrapf(err, "marshal WebRTC session %v", session.Ufrag)
	}

	key := v.redisKeyUfrag(session.Ufrag)
	updated, err := v.rdb.SetXX(ctx, key, b, 2*v.rtcSessionTTL).Result()
	if err != nil {
		return errors.Wrapf(err, "set key=%v WebRTC session", key)
	}
	if !updated {
		return ErrNoRTCSession
	}
	return nil
}

func (v *redisLoadBalancer) LoadRTC(ctx context.Context, ufrag string) (*RTCSession, error) {
	key := v.redisKeyUfrag(ufrag)
	b, err := v.rdb.Get(ctx, key).Bytes()
	if err == redis.Nil {
		return nil, nil
	}
	if err != nil {
		return nil, errors.Wrapf(err, "get key=%v WebRTC session", key)
	}

	var session RTCSession
	if err := json.Unmarshal(b, &session); err != nil {
		return nil, errors.Wrapf(err, "unmarshal key=%v WebRTC session %v", key, string(b))
	}
	return &session, nil
}

func (v *redisLoadBalancer) DeleteRTC(ctx context.Context, ufrag string) (bool, error) {
	key := v.redisKeyUfrag(ufrag)
	if err := v.rdb.Del(ctx, key).Err(); err != nil {
		return false, errors.Wrapf(err, "del key=%v WebRTC session", key)
	}

	ended := v.redisKey(fmt.Sprintf("srs-proxy-ufrag-ended:%v", ufrag))
	first, err := v.rdb.SetNX(ctx, ended, 1, 2*v.rtcSessionTTL).Result()
	if err != nil {
		return false, errors.Wrapf(err, "set key=%v WebRTC session ended", ended)
	}
	return first, nil
}

// A session key lives for twice the TTL after its last update, so the proxy
// that started the session can still read it when it looks for the end.
func (v *redisLoadBalancer) CreateHLS(ctx context.Context, session *HLSSession) error {
	b, err := json.Marshal(session)
	if err != nil {
		return errors.Wrapf(err, "marshal HLS session %v", session.SPBHID)
	}

	key := v.redisKeyHLS(session.SPBHID)
	created, err := v.rdb.SetNX(ctx, key, b, 2*v.hlsSessionTTL).Result()
	if err != nil {
		return errors.Wrapf(err, "set key=%v HLS session", key)
	}
	if !created {
		return errors.Errorf("key=%v HLS session exists", key)
	}
	return nil
}

func (v *redisLoadBalancer) UpdateHLS(ctx context.Context, session *HLSSession) error {
	b, err := json.Marshal(session)
	if err != nil {
		return errors.Wrapf(err, "marshal HLS session %v", session.SPBHID)
	}

	key := v.redisKeyHLS(session.SPBHID)
	updated, err := v.rdb.SetXX(ctx, key, b, 2*v.hlsSessionTTL).Result()
	if err != nil {
		return errors.Wrapf(err, "set key=%v HLS session", key)
	}
	if !updated {
		return ErrNoHLSSession
	}
	return nil
}

func (v *redisLoadBalancer) LoadHLS(ctx context.Context, spbhid string) (*HLSSession, error) {
	key := v.redisKeyHLS(spbhid)
	b, err := v.rdb.Get(ctx, key).Bytes()
	if err == redis.Nil {
		return nil, nil
	}
	if err != nil {
		return nil, errors.Wrapf(err, "get key=%v HLS session", key)
	}

	var session HLSSession
	if err := json.Unmarshal(b, &session); err != nil {
		return nil, errors.Wrapf(err, "unmarshal key=%v HLS session %v", key, string(b))
	}
	return &session, nil
}

func (v *redisLoadBalancer) DeleteHLS(ctx context.Context, spbhid string) error {
	key := v.redisKeyHLS(spbhid)
	if err := v.rdb.Del(ctx, key).Err(); err != nil {
		return errors.Wrapf(err, "del key=%v HLS session", key)
	}
	return nil
}

func (v *redisLoadBalancer) redisKeyHLS(spbhid string) string {
	return v.redisKey(fmt.Sprintf("srs-proxy-hls:%v", spbhid))
}

func (v *redisLoadBalancer) redisKeyUfrag(ufrag string) string {
	return v.redisKey(fmt.Sprintf("srs-proxy-ufrag:%v", ufrag))
}

func (v *redisLoadBalancer) redisKeyURL(streamURL string) string {
	return v.redisKey(fmt.Sprintf("srs-proxy-url:%v", streamURL))
}

func (v *redisLoadBalancer) redisKeyServer(serverID string) string {
	return v.redisKey(fmt.Sprintf("srs-proxy-server:%v", serverID))
}

func (v *redisLoadBalancer) redisKeyServers() string {
	return v.redisKey("srs-proxy-all-servers")
}

func (v *redisLoadBalancer) redisKey(key string) string {
	if prefix := v.environment.RedisKeyPrefix(); prefix != "" {
		return fmt.Sprintf("%v:%v", prefix, key)
	}
	return key
}
