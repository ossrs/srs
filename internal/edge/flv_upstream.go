// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"bufio"
	"context"
	"crypto/tls"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"strconv"
	"strings"

	"srsx/internal/errors"
	"srsx/internal/lb"
	"srsx/internal/logger"
	"srsx/internal/rtmp"
)

// The HTTP-FLV or HTTPS-FLV play of the hub, demuxed into messages, see
// video_file_format_spec_v10_1.pdf.
type flvUpstream struct {
	body io.ReadCloser
	r    *bufio.Reader
}

// Reads the header and PreviousTagSize0, so a body that is not FLV fails the dial.
func newFLVUpstream(body io.ReadCloser) (*flvUpstream, error) {
	v := &flvUpstream{body: body, r: bufio.NewReader(body)}

	header := make([]byte, 9)
	if _, err := io.ReadFull(v.r, header); err != nil {
		return nil, errors.Wrapf(err, "read FLV header")
	}
	if header[0] != 'F' || header[1] != 'L' || header[2] != 'V' {
		return nil, errors.Errorf("not FLV, header %x", header)
	}
	offset := binary.BigEndian.Uint32(header[5:])
	if offset < 9 {
		return nil, errors.Errorf("FLV data offset %v under 9", offset)
	}
	if _, err := io.CopyN(io.Discard, v.r, int64(offset-9)+4); err != nil {
		return nil, errors.Wrapf(err, "read FLV header of %v bytes", offset)
	}
	return v, nil
}

// The hub stops a blocked Read by Close.
func (v *flvUpstream) Read(ctx context.Context) (*Message, error) {
	for {
		header := make([]byte, 11)
		if _, err := io.ReadFull(v.r, header); err != nil {
			return nil, errors.Wrapf(err, "read FLV tag header")
		}

		// The top bits are reserved and the filter flag.
		typ := rtmp.MessageType(header[0] & 0x1f)
		size := int(header[1])<<16 | int(header[2])<<8 | int(header[3])
		ts := uint64(header[7])<<24 | uint64(header[4])<<16 | uint64(header[5])<<8 | uint64(header[6])

		payload := make([]byte, size+4)
		if _, err := io.ReadFull(v.r, payload); err != nil {
			if err == io.EOF {
				err = io.ErrUnexpectedEOF
			}
			return nil, errors.Wrapf(err, "read FLV tag of %v bytes", size)
		}

		switch typ {
		case rtmp.MessageTypeAudio, rtmp.MessageTypeVideo, rtmp.MessageTypeAMF0Data:
			return &Message{Type: typ, Timestamp: ts, Payload: payload[:size]}, nil
		}
	}
}

func (v *flvUpstream) Close() error {
	return v.body.Close()
}

// Origins are reached by IP and usually serve the self-signed certificate SRS
// ships, so the certificate is not verified, as the C++ edge does not.
func newFLVClient() *http.Client {
	transport := http.DefaultTransport.(*http.Transport).Clone()
	transport.TLSClientConfig = &tls.Config{InsecureSkipVerify: true}

	dial := transport.DialContext
	transport.DialContext = func(ctx context.Context, network, addr string) (net.Conn, error) {
		c, err := dial(ctx, network, addr)
		if err != nil {
			return nil, fmt.Errorf("%w: %w", lb.ErrOriginUnreachable, err)
		}
		return c, nil
	}

	return &http.Client{Transport: transport}
}

// Plays /app/stream.flv from the origin the hub picked, with the query of the
// tcUrl and of the stream name. The Host is the vhost, as the tcUrl of an RTMP play, except for
// the default vhost, which keeps the origin's address.
func dialFLVUpstream(ctx context.Context, client *http.Client, backend *lb.OriginServer, req *PlayRequest, scheme string) (upstream, error) {
	streamURL, err := req.Key()
	if err != nil {
		return nil, errors.Wrapf(err, "build stream url %v/%v", req.TcUrl, req.StreamName)
	}

	ports := backend.HTTP
	if scheme == "https" {
		ports = backend.HTTPS
	}
	if len(ports) == 0 {
		return nil, errors.Errorf("no %v stream server %+v for %v", scheme, backend, streamURL)
	}
	port, err := strconv.ParseInt(ports[0], 10, 64)
	if err != nil {
		return nil, errors.Wrapf(err, "parse backend %+v %v port %v", backend, scheme, ports[0])
	}

	u, err := url.Parse(req.TcUrl)
	if err != nil {
		return nil, errors.Wrapf(err, "parse tcUrl %v", req.TcUrl)
	}
	name, streamQuery, _ := strings.Cut(req.StreamName, "?")
	var params []string
	for _, query := range []string{u.RawQuery, streamQuery} {
		if query != "" {
			params = append(params, query)
		}
	}

	target := fmt.Sprintf("%v://%v:%v%v/%v.flv", scheme, backend.IP, port, u.Path, name)
	if len(params) > 0 {
		target = fmt.Sprintf("%v?%v", target, strings.Join(params, "&"))
	}

	httpReq, err := http.NewRequestWithContext(ctx, http.MethodGet, target, nil)
	if err != nil {
		return nil, errors.Wrapf(err, "create request to %v", target)
	}
	if !strings.HasPrefix(streamURL, "__defaultVhost__/") {
		httpReq.Host = u.Hostname()
	}

	resp, err := client.Do(httpReq)
	if err != nil {
		return nil, errors.Wrapf(err, "request %v", target)
	}
	if resp.StatusCode != http.StatusOK {
		resp.Body.Close()
		return nil, errors.Errorf("origin answered %v for %v", resp.Status, target)
	}

	up, err := newFLVUpstream(resp.Body)
	if err != nil {
		resp.Body.Close()
		return nil, errors.Wrapf(err, "play %v", target)
	}
	logger.Debug(ctx, "Edge FLV upstream plays %v, host=%v", target, httpReq.Host)
	return up, nil
}
