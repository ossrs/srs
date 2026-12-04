//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai60.hpp>

#include <srs_app_config.hpp>
#include <srs_kernel_error.hpp>
#include <srs_utest_manual_config.hpp>

using namespace std;

static void ai60_expect_edge_removed(srs_error_t err, const string &name, const string &input)
{
    EXPECT_TRUE(err != srs_success) << input;
    if (err != srs_success) {
        string desc = srs_error_desc(err);
        EXPECT_TRUE(desc.find(name) != string::npos) << desc;
        EXPECT_TRUE(desc.find("removed") != string::npos) << desc;
        EXPECT_TRUE(desc.find("proxy") != string::npos) << desc;
        EXPECT_TRUE(desc.find("https://ossrs.io/lts/en-us/docs/v8/doc/edge") != string::npos) << desc;
    }
    srs_freep(err);
}

// An edge vhost is refused at start, in the cluster section or as SRS1 wrote it in the vhost, so an old edge
// config fails loudly instead of running as an origin that serves no stream.
VOID TEST(ConfigEdgeRemovedTest, ModeRemoteRefused)
{
    const char *confs[] = {
        "vhost test.com{cluster{mode remote;}}",
        "vhost test.com{cluster{mode remote; origin 127.0.0.1:1935;}}",
        "vhost __defaultVhost__{cluster{mode remote; origin 127.0.0.1:1935 127.0.0.1:1936;}}",
        "vhost test.com{mode remote;}",
    };
    for (int i = 0; i < (int)(sizeof(confs) / sizeof(confs[0])); i++) {
        MockSrsConfig conf;
        ai60_expect_edge_removed(conf.mock_parse(string(_MIN_OK_CONF) + confs[i]), "vhost.cluster.mode remote of", confs[i]);
    }
}

// The directives that only an edge read are refused, on their own too, since without an edge nothing reads them.
VOID TEST(ConfigEdgeRemovedTest, EdgeDirectivesRefused)
{
    struct {
        const char *conf;
        const char *name;
    } cases[] = {
        {"vhost test.com{cluster{origin 127.0.0.1:1935;}}", "vhost.cluster.origin of test.com"},
        {"vhost test.com{cluster{vhost v2.com;}}", "vhost.cluster.vhost of test.com"},
        {"vhost test.com{cluster{debug_srs_upnode off;}}", "vhost.cluster.debug_srs_upnode of test.com"},
        {"vhost test.com{cluster{protocol flv;}}", "vhost.cluster.protocol of test.com"},
        {"vhost test.com{cluster{follow_client on;}}", "vhost.cluster.follow_client of test.com"},
        {"vhost test.com{cluster{mode local; protocol rtmp;}}", "vhost.cluster.protocol of test.com"},
        {"vhost test.com{origin 127.0.0.1:1935;}", "vhost.cluster.origin of test.com"},
        {"vhost test.com{vhost v2.com;}", "vhost.cluster.vhost of test.com"},
        {"vhost test.com{debug_srs_upnode on;}", "vhost.cluster.debug_srs_upnode of test.com"},
    };
    for (int i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
        MockSrsConfig conf;
        ai60_expect_edge_removed(conf.mock_parse(string(_MIN_OK_CONF) + cases[i].conf), cases[i].name, cases[i].conf);
    }
}

// The edge envs are refused at start as the config file is, so an edge started by env alone fails too.
VOID TEST(ConfigEdgeRemovedTest, EdgeEnvRefused)
{
    struct {
        const char *key;
        const char *value;
        const char *name;
    } cases[] = {
        {"SRS_VHOST_CLUSTER_MODE", "remote", "SRS_VHOST_CLUSTER_MODE=remote"},
        {"SRS_VHOST_CLUSTER_ORIGIN", "127.0.0.1:1935 127.0.0.1:1936", "SRS_VHOST_CLUSTER_ORIGIN"},
        {"SRS_VHOST_CLUSTER_PROTOCOL", "flv", "SRS_VHOST_CLUSTER_PROTOCOL"},
        {"SRS_VHOST_CLUSTER_PROTOCOL", "rtmp", "SRS_VHOST_CLUSTER_PROTOCOL"},
    };
    for (int i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
        MockSrsConfig conf;
        SrsSetEnvConfig(conf, edge, cases[i].key, cases[i].value);
        ai60_expect_edge_removed(conf.mock_parse(_MIN_OK_CONF), cases[i].name, string(cases[i].key) + "=" + cases[i].value);
    }
}

// An origin keeps its cluster section: mode local, the legacy origin cluster and their envs still load.
VOID TEST(ConfigEdgeRemovedTest, OriginClusterKept)
{
    srs_error_t err;

    if (true) {
        MockSrsConfig conf;
        HELPER_EXPECT_SUCCESS(conf.mock_parse(_MIN_OK_CONF "vhost test.com{cluster{mode local; origin_cluster on; coworkers 127.0.0.1:9091 127.0.0.1:9092;}} "
                                                           "vhost v1.com{mode local;}"));
        EXPECT_TRUE(conf.get_vhost_origin_cluster("test.com"));
        EXPECT_EQ(2, (int)conf.get_vhost_coworkers("test.com").size());
    }

    if (true) {
        MockSrsConfig conf;
        SrsSetEnvConfig(conf, mode, "SRS_VHOST_CLUSTER_MODE", "local");
        SrsSetEnvConfig(conf, origin_cluster, "SRS_VHOST_CLUSTER_ORIGIN_CLUSTER", "on");
        SrsSetEnvConfig(conf, coworkers, "SRS_VHOST_CLUSTER_COWORKERS", "127.0.0.1:9091");
        HELPER_EXPECT_SUCCESS(conf.mock_parse(_MIN_OK_CONF));
        EXPECT_TRUE(conf.get_vhost_origin_cluster("__defaultVhost__"));
    }
}
