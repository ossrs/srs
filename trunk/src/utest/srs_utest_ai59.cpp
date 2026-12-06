//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai59.hpp>

#include <srs_utest_ai19.hpp>

#include <srs_app_heartbeat.hpp>
#include <srs_kernel_error.hpp>
#include <srs_protocol_json.hpp>

class Ai59HttpsHeartbeatConfig : public MockAppConfigForHeartbeat
{
public:
    bool https_stream_enabled_;
    std::vector<std::string> https_stream_listens_;

public:
    Ai59HttpsHeartbeatConfig()
    {
        https_stream_enabled_ = false;
    }

public:
    virtual bool get_https_stream_enabled()
    {
        return https_stream_enabled_;
    }
    virtual std::vector<std::string> get_https_stream_listens()
    {
        return https_stream_listens_;
    }
};

// The body of one heartbeat of an origin with the HTTP stream server on 8080.
static std::string ai59_heartbeat_body(Ai59HttpsHeartbeatConfig *config)
{
    config->heartbeat_url_ = "http://127.0.0.1:12025/api/v1/srs/register";
    config->heartbeat_ports_ = true;
    config->listens_.push_back("1935");
    config->http_stream_enabled_ = true;
    config->http_stream_listens_.push_back("8080");

    MockHttpMessageForHeartbeat *response = new MockHttpMessageForHeartbeat();
    response->body_content_ = "{\"code\":0}";

    std::string body;
    MockHttpClientForHeartbeat *client = new MockHttpClientForHeartbeat();
    client->mock_response_ = response;
    client->request_body_out_ = &body;

    MockAppFactoryForHeartbeat factory;
    factory.mock_http_client_ = client;

    MockStatisticForHeartbeat stat;

    SrsUniquePtr<SrsHttpHeartbeat> heartbeat(new SrsHttpHeartbeat());
    heartbeat->config_ = config;
    heartbeat->app_factory_ = &factory;
    heartbeat->stat_ = &stat;

    // The client and its response are freed by do_heartbeat().
    srs_error_t err = heartbeat->do_heartbeat();
    EXPECT_TRUE(err == srs_success);
    srs_freep(err);
    factory.mock_http_client_ = NULL;

    heartbeat->config_ = NULL;
    heartbeat->app_factory_ = NULL;
    heartbeat->stat_ = NULL;
    return body;
}

// The Go proxy edge pulls HTTPS-FLV from the HTTPS port an origin registers.
VOID TEST(HttpHeartbeatTest, PortsIncludeHttpsStream)
{
    Ai59HttpsHeartbeatConfig config;
    config.https_stream_enabled_ = true;
    config.https_stream_listens_.push_back("8088");

    SrsUniquePtr<SrsJsonAny> json(SrsJsonAny::loads(ai59_heartbeat_body(&config)));
    ASSERT_TRUE(json.get() && json->is_object());
    SrsJsonObject *obj = json->to_object();

    SrsJsonAny *prop = obj->get_property("http");
    ASSERT_TRUE(prop && prop->is_array());
    ASSERT_EQ(1, prop->to_array()->count());
    EXPECT_STREQ("8080", prop->to_array()->at(0)->to_str().c_str());

    prop = obj->get_property("https");
    ASSERT_TRUE(prop && prop->is_array());
    ASSERT_EQ(1, prop->to_array()->count());
    EXPECT_STREQ("8088", prop->to_array()->at(0)->to_str().c_str());
}

VOID TEST(HttpHeartbeatTest, PortsOmitHttpsStreamWhenDisabled)
{
    Ai59HttpsHeartbeatConfig config;
    config.https_stream_listens_.push_back("8088");

    SrsUniquePtr<SrsJsonAny> json(SrsJsonAny::loads(ai59_heartbeat_body(&config)));
    ASSERT_TRUE(json.get() && json->is_object());
    SrsJsonObject *obj = json->to_object();

    EXPECT_TRUE(obj->get_property("http") != NULL);
    EXPECT_TRUE(obj->get_property("https") == NULL);
}
