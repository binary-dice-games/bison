// MIT License © 2025 Binary Dice Games
// Bridge integration tests.

#include "src/rmi/rmi.hpp"
#include "src/rmi/shared/schemas.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

using namespace bdg::bison;
using namespace bdg::bison::rmi;
using namespace bdg::bison::rmi::shared;
using namespace bdg::bison::rmi::shared::constants;
using namespace bdg::bison::rmi::transport;

using bison_key_t = bdg::bison::key_t;

static void clearClassRegistry() {
  dynamic::getRegistry().wlock()->clear();
}

// ─────────────────────────────────────────────────────────────────────────────
// Test fixture: one upstream server + one bridge + convenience client factory
// ─────────────────────────────────────────────────────────────────────────────

/// Every test runs with both built-in serializers, on both sides of the bridge.
class BridgeTest : public ::testing::TestWithParam<serializer_ptr> {
 protected:
  // Upstream (the "wish server" side).
  memory_server_transport upstream_transport_;
  std::unique_ptr<server> upstream_srv_;

  // Bridge downstream (connects downstream test clients).
  memory_server_transport downstream_transport_;
  std::unique_ptr<bridge> br_;

  void SetUp() override {
    clearClassRegistry();
    register_all_schemas();

    // Start the upstream server.
    upstream_srv_ = std::make_unique<server>(upstream_transport_, GetParam());
    upstream_srv_->listen();

    // Construct the bridge: upstream transport connects to upstream_transport_,
    // downstream clients connect via downstream_transport_.
    br_ = std::make_unique<bridge>(
        downstream_transport_,
        std::make_unique<memory_client_transport>(upstream_transport_.connect()),
        dynamic{},
        GetParam(),
        GetParam());
    br_->start();
  }

  void TearDown() override {
    br_->stop();
    br_.reset();
    upstream_srv_->stop();
    upstream_srv_.reset();
  }

  client make_client() {
    return client{downstream_transport_.connect(), GetParam()};
  }
};

// ═════════════════════════════════════════════════════════════════════════════
// 1. Connect / disconnect
// ═════════════════════════════════════════════════════════════════════════════

INSTANTIATE_TEST_SUITE_P(
    Serializers,
    BridgeTest,
    ::testing::Values(default_serializer(), std::make_shared<null_serializer>()),
    [](const auto& info) { return info.param->in_process_only() ? "Null" : "Bison"; });

TEST_P(BridgeTest, DownstreamClientConnectsAndDisconnects) {
  auto c = make_client();
  EXPECT_NO_THROW(c.connect());
  EXPECT_NO_THROW(c.disconnect());
}

TEST_P(BridgeTest, TwoClientsConnectAndDisconnect) {
  auto c1 = make_client();
  auto c2 = make_client();
  c1.connect();
  c2.connect();
  c1.disconnect();
  c2.disconnect();
}

// ═════════════════════════════════════════════════════════════════════════════
// 2. Object instantiation forwarded to upstream
// ═════════════════════════════════════════════════════════════════════════════

TEST_P(BridgeTest, InstantiateCreatesObjectOnUpstream) {
  auto proto = dynamic_ptr{"Box"_key, {{"w"_key, int32_t{0}}}};
  dynamic::addClass(0U, proto, 0U);

  auto c = make_client();
  c.connect();

  auto proxy = c.instantiate(0U, "Box"_key).get();
  EXPECT_TRUE(proxy.valid());

  // Upstream server should have one object in the session context.
  std::this_thread::sleep_for(std::chrono::milliseconds{50});
  {
    auto lp = upstream_srv_->session_contexts().rlock();
    bool found = false;
    for (auto& [id, holder] : *lp) {
      auto clp = holder->rlock();
      if (!(*clp)->objects.empty()) {
        found = true;
        break;
      }
    }
    EXPECT_TRUE(found);
  }

  c.destroy(std::move(proxy));
  c.disconnect();
}

TEST_P(BridgeTest, DestroyRemovesObjectFromUpstream) {
  auto proto = dynamic_ptr{"Box"_key, {{"w"_key, int32_t{0}}}};
  dynamic::addClass(0U, proto, 0U);

  auto c = make_client();
  c.connect();

  auto proxy = c.instantiate(0U, "Box"_key).get();
  c.destroy(std::move(proxy));
  std::this_thread::sleep_for(std::chrono::milliseconds{80});

  // After destroy the upstream should have no objects.
  {
    auto lp = upstream_srv_->session_contexts().rlock();
    for (auto& [id, holder] : *lp) {
      auto clp = holder->rlock();
      EXPECT_TRUE((*clp)->objects.empty()) << "upstream session still holds objects after destroy";
    }
  }

  c.disconnect();
}

// ═════════════════════════════════════════════════════════════════════════════
// 3. SET / GET forwarded
// ═════════════════════════════════════════════════════════════════════════════

TEST_P(BridgeTest, SetAndGetForwardedToUpstream) {
  auto proto = dynamic_ptr{"Counter"_key, {{"n"_key, int32_t{0}}}};
  dynamic::addClass(0U, proto, 0U);

  auto c = make_client();
  c.connect();

  auto proxy = c.instantiate(0U, "Counter"_key).get();

  dynamic fields;
  fields["n"_key] = int32_t{42};
  proxy.set(std::move(fields)).get();

  dynamic result = proxy.get().get();
  EXPECT_EQ(result.as<int32_t>("n"_key), int32_t{42});

  c.destroy(std::move(proxy));
  c.disconnect();
}

// ═════════════════════════════════════════════════════════════════════════════
// 4. Method call forwarded via CALL_FALLBACK
// ═════════════════════════════════════════════════════════════════════════════

TEST_P(BridgeTest, MethodCallForwardedToUpstream) {
  auto proto = dynamic_ptr{"Adder"_key, {{"val"_key, int32_t{0}}}};
  proto->addMethod("add"_key, method{[](dynamic& self, const dynamic& p) {
                     int32_t x = self["val"_key];
                     int32_t y = p.as<int32_t>("y"_key);
                     self["val"_key] = int32_t{x + y};
                     return dynamic{};
                   }});
  dynamic::addClass(0U, proto, 0U);

  auto c = make_client();
  c.connect();

  auto proxy = c.instantiate(0U, "Adder"_key).get();

  // Set initial value.
  dynamic init;
  init["val"_key] = int32_t{10};
  proxy.set(std::move(init)).get();

  // Call add(y=5) via bridge — uses CALL_FALLBACK.
  dynamic call_params;
  call_params["y"_key] = int32_t{5};
  proxy.call("add"_key, std::move(call_params)).get();

  // GET should reflect the updated value.
  dynamic result = proxy.get().get();
  EXPECT_EQ(result.as<int32_t>("val"_key), int32_t{15});

  c.destroy(std::move(proxy));
  c.disconnect();
}

// ═════════════════════════════════════════════════════════════════════════════
// 5. Events routed from upstream to the correct downstream client
// ═════════════════════════════════════════════════════════════════════════════

TEST_P(BridgeTest, EventRoutedToCorrectClient) {
  // A class whose "fire" method emits an event back to the caller's session.
  auto proto = dynamic_ptr{"Emitter"_key, {}};
  proto->addMethod("fire"_key, method{[](dynamic& self, const dynamic& /*p*/) {
                     // Retrieve emit callback from userdata.
                     struct emit_ud : userdata {
                       std::function<void(bison_key_t, bison_key_t, dynamic)> fn;
                     };
                     auto ud = std::dynamic_pointer_cast<emit_ud>(self.getUserdata());
                     if (ud && ud->fn) {
                       dynamic ev;
                       ev["tick"_key] = int32_t{1};
                       ud->fn({}, "onTick"_key, std::move(ev));
                     }
                     return dynamic{};
                   }});
  dynamic::addClass(0U, proto, 0U);

  // We need access to the upstream server's on_create_object to stash
  // emit_event.  Use a subclassed server via a fresh fixture.
  // For simplicity, test event routing via the known envelope path by
  // directly using the upstream emit_event function.
  //
  // Instead, test that events arrive only at the subscribing client.
  // We use the upstream server's session_contexts to reach emit_event.

  std::atomic<int> c1_count{0};
  std::atomic<int> c2_count{0};

  auto c1 = make_client();
  auto c2 = make_client();
  c1.connect();
  c2.connect();

  auto proxy1 = c1.instantiate(0U, "Emitter"_key).get();
  auto proxy2 = c2.instantiate(0U, "Emitter"_key).get();

  proxy1.onEvent("onTick"_key, [&](dynamic) { ++c1_count; });
  proxy2.onEvent("onTick"_key, [&](dynamic) { ++c2_count; });

  // Wait for bridge to set up the upstream mappings.
  std::this_thread::sleep_for(std::chrono::milliseconds{50});

  // Emit an event directly from the upstream server for the upstream object
  // that corresponds to c1's proxy1.  Find it via upstream session_contexts.
  {
    auto lp = upstream_srv_->session_contexts().rlock();
    for (auto& [id, holder] : *lp) {
      auto clp = holder->rlock();
      if (!(*clp)->objects.empty() && (*clp)->emit_event) {
        // There are two upstream objects (one per downstream proxy).
        // Emit for the first object we find.
        auto it = (*clp)->objects.begin();
        (*clp)->emit_event(it->first, "onTick"_key, dynamic{});
        break;
      }
    }
  }

  std::this_thread::sleep_for(std::chrono::milliseconds{80});

  // Exactly one client should have received the event.
  EXPECT_EQ(c1_count.load() + c2_count.load(), 1);

  c1.destroy(std::move(proxy1));
  c2.destroy(std::move(proxy2));
  c1.disconnect();
  c2.disconnect();
}

// ═════════════════════════════════════════════════════════════════════════════
// 5b. Events for objects the bridge instantiates for its own use (not on
//     behalf of any downstream session) must reach handlers the bridge
//     registers on its own upstream client, not be dropped by route_event.
// ═════════════════════════════════════════════════════════════════════════════

namespace {
// Exposes the protected upstream() accessor so the test can instantiate an
// object directly against the upstream client, mirroring how a bridge
// subclass (e.g. wish_desktop) builds its own upstream UI.
class self_owned_object_bridge : public bridge {
 public:
  using bridge::bridge;
  using bridge::upstream;
};
} // namespace

TEST_P(BridgeTest, EventForBridgeOwnedObjectDispatchesToBridgeUpstreamClient) {
  auto proto = dynamic_ptr{"Emitter"_key, {}};
  proto->addMethod("fire"_key, method{[](dynamic& self, const dynamic& /*p*/) {
                     struct emit_ud : userdata {
                       std::function<void(bison_key_t, bison_key_t, dynamic)> fn;
                     };
                     auto ud = std::dynamic_pointer_cast<emit_ud>(self.getUserdata());
                     if (ud && ud->fn) {
                       dynamic ev;
                       ev["tick"_key] = int32_t{1};
                       ud->fn({}, "onTick"_key, std::move(ev));
                     }
                     return dynamic{};
                   }});
  dynamic::addClass(0U, proto, 0U);

  // Tear down the base fixture's bridge and stand up a self_owned_object_bridge
  // in its place (assigned back into br_ so TearDown()'s stop()/reset() still
  // applies), connected to the same upstream/downstream transports.
  br_->stop();
  br_ = std::make_unique<self_owned_object_bridge>(
      downstream_transport_,
      std::make_unique<memory_client_transport>(upstream_transport_.connect()),
      dynamic{},
      GetParam(),
      GetParam());
  br_->start();
  auto& self_bridge = static_cast<self_owned_object_bridge&>(*br_);

  std::atomic<int> event_count{0};
  auto proxy = self_bridge.upstream().instantiate(0U, "Emitter"_key).get();
  proxy.onEvent("onTick"_key, [&](dynamic) { ++event_count; });

  std::this_thread::sleep_for(std::chrono::milliseconds{50});

  // Emit the event from the upstream server directly for this object -- it
  // was never instantiated through a downstream relay, so upstream_to_session_
  // has no mapping for it; route_event must fall back to the bridge's own
  // upstream client dispatch instead of silently dropping the frame.
  {
    auto lp = upstream_srv_->session_contexts().rlock();
    for (auto& [id, holder] : *lp) {
      auto clp = holder->rlock();
      if (!(*clp)->objects.empty() && (*clp)->emit_event) {
        auto it = (*clp)->objects.begin();
        (*clp)->emit_event(it->first, "onTick"_key, dynamic{});
        break;
      }
    }
  }

  std::this_thread::sleep_for(std::chrono::milliseconds{80});

  EXPECT_EQ(event_count.load(), 1);
}

// ═════════════════════════════════════════════════════════════════════════════
// 6. Object IDs are routing tags, not capabilities: the bridge is a pure
//    relay with no per-session object registry (see bridge.hpp's class
//    doc comment), so a GET using another client's known object ID is
//    forwarded upstream and succeeds -- exactly like every other
//    instantiate/set/get/call/clear/destroy request, none of which the
//    bridge inspects or gatekeeps by session. This was never a deliberate
//    security boundary: on_check_class() already accepts any class from
//    any downstream client with no validation at all.
// ═════════════════════════════════════════════════════════════════════════════

TEST_P(BridgeTest, ObjectIdsAreRoutingTagsNotCapabilities) {
  auto proto = dynamic_ptr{"Widget"_key, {{"x"_key, int32_t{0}}}};
  dynamic::addClass(0U, proto, 0U);

  auto c1 = make_client();
  auto c2 = make_client();
  c1.connect();
  c2.connect();

  auto proxy1 = c1.instantiate(0U, "Widget"_key).get();
  dynamic fields;
  fields["x"_key] = int32_t{7};
  proxy1.set(std::move(fields)).get();

  // c2 uses proxy1's object ID directly (a different session than the one
  // that created it) -- the bridge relays it upstream like any other
  // request and the GET succeeds.
  auto shared_view = c2.make_proxy(proxy1.object_id());
  dynamic result = shared_view.get().get();
  EXPECT_EQ(result.as<int32_t>("x"_key), int32_t{7});

  c1.destroy(std::move(proxy1));
  c1.disconnect();
  c2.disconnect();
}

// ═════════════════════════════════════════════════════════════════════════════
// 7. OP_CLEAR re-installs the forwarding proxy
// ═════════════════════════════════════════════════════════════════════════════

TEST_P(BridgeTest, ClearAndSubsequentSetGetWork) {
  auto proto = dynamic_ptr{"Box"_key, {{"w"_key, int32_t{0}}}};
  dynamic::addClass(0U, proto, 0U);

  auto c = make_client();
  c.connect();

  auto proxy = c.instantiate(0U, "Box"_key).get();

  // Set, then clear, then set again.
  dynamic f1;
  f1["w"_key] = int32_t{77};
  proxy.set(std::move(f1)).get();

  proxy.clear().get();

  dynamic f2;
  f2["w"_key] = int32_t{99};
  proxy.set(std::move(f2)).get();

  dynamic result = proxy.get().get();
  EXPECT_EQ(result.as<int32_t>("w"_key), int32_t{99});

  c.destroy(std::move(proxy));
  c.disconnect();
}

// ═════════════════════════════════════════════════════════════════════════════
// 8. Session teardown destroys all upstream objects
// ═════════════════════════════════════════════════════════════════════════════

TEST_P(BridgeTest, DisconnectDestroysUpstreamObjects) {
  std::atomic<int> destruct_count{0};
  auto proto = dynamic_ptr{"Tracked"_key, {}};
  proto->addMethod(HOOK_DESTRUCT, method{[&destruct_count](dynamic& /*self*/, const dynamic&) {
                     ++destruct_count;
                     return dynamic{};
                   }});
  dynamic::addClass(0U, proto, 0U);

  auto c = make_client();
  c.connect();

  auto p1 = c.instantiate(0U, "Tracked"_key).get();
  auto p2 = c.instantiate(0U, "Tracked"_key).get();

  // Disconnect without explicit destroy — bridge teardown should destroy both.
  c.disconnect();
  std::this_thread::sleep_for(std::chrono::milliseconds{120});

  EXPECT_EQ(destruct_count.load(), 2) << "expected both upstream objects destroyed on disconnect";
}

// ═════════════════════════════════════════════════════════════════════════════
// 8b. Session teardown destroys objects created *indirectly* by a method
//     call too -- mirrors wish's UI template system, which creates a whole
//     subtree of objects as a side effect of one "instantiate" method call
//     via context::put_object(), not through individual OP_INSTANTIATE
//     round trips the bridge's old design could intercept.
// ═════════════════════════════════════════════════════════════════════════════

namespace {
// Exposes the context newly-created objects were created in, via userdata,
// so a registered method can create additional objects directly through
// context::put_object() -- mirrors how wish's ui_template::do_instantiate
// creates a whole subtree of elements as a side effect of one method call.
struct ctx_userdata : userdata {
  rmi::context* ctx{nullptr};
};

class context_exposing_server : public server {
 public:
  using server::server;

 protected:
  dynamic_ptr on_create_object(rmi::context& ctx, bison_key_t ns, bison_key_t klass) override {
    auto obj = server::on_create_object(ctx, ns, klass);
    if (obj) {
      auto ud = std::make_shared<ctx_userdata>();
      ud->ctx = &ctx;
      obj->setUserdata(ud);
    }
    return obj;
  }
};
} // namespace

TEST_P(BridgeTest, DisconnectDestroysObjectsCreatedIndirectlyByAMethodCall) {
  std::atomic<int> child_destruct_count{0};

  auto child_proto = dynamic_ptr{"Child"_key, {}};
  child_proto->addMethod(HOOK_DESTRUCT, method{[&child_destruct_count](dynamic&, const dynamic&) {
                           ++child_destruct_count;
                           return dynamic{};
                         }});
  dynamic::addClass(0U, child_proto, 0U);

  auto spawner_proto = dynamic_ptr{"Spawner"_key, {}};
  spawner_proto->addMethod("spawnChildren"_key, method{[](dynamic& self, const dynamic&) {
                             auto ud = std::dynamic_pointer_cast<ctx_userdata>(self.getUserdata());
                             if (ud && ud->ctx) {
                               for (int i = 0; i < 3; ++i) {
                                 bison_key_t id = rmi::shared::generate_id();
                                 ud->ctx->put_object(id, dynamic_ptr{dynamic::instantiate(0U, "Child"_key)});
                               }
                             }
                             return dynamic{};
                           }});
  dynamic::addClass(0U, spawner_proto, 0U);

  // Swap the fixture's plain upstream server for one that exposes ctx via
  // userdata (context_exposing_server above), rebuilding the bridge to
  // point at it -- mirrors how test 5b swaps br_ for a subclassed bridge.
  br_->stop();
  upstream_srv_->stop();
  upstream_srv_ = std::make_unique<context_exposing_server>(upstream_transport_, GetParam());
  upstream_srv_->listen();
  br_ = std::make_unique<bridge>(
      downstream_transport_,
      std::make_unique<memory_client_transport>(upstream_transport_.connect()),
      dynamic{},
      GetParam(),
      GetParam());
  br_->start();

  auto c = make_client();
  c.connect();

  auto spawner = c.instantiate(0U, "Spawner"_key).get();
  spawner.call("spawnChildren"_key, dynamic{}).get();

  // Disconnect without explicitly destroying anything -- teardown_session's
  // single OP_DESTROY_GROUP request should destroy the spawner *and* all 3
  // children it created indirectly, not just the one object the client
  // itself instantiated.
  c.disconnect();
  std::this_thread::sleep_for(std::chrono::milliseconds{120});

  EXPECT_EQ(child_destruct_count.load(), 3)
      << "expected all indirectly-created children destroyed on disconnect, not just the explicitly instantiated object";
}

// ═════════════════════════════════════════════════════════════════════════════
// 9. CALL_FALLBACK constant is backward-compatible
// ═════════════════════════════════════════════════════════════════════════════

// A bridge must notice its upstream server going away (wish desktop exits
// on it). Uses a pipe upstream: the in-memory test transport does not report
// is_connected().
TEST(BridgeUpstream, UpstreamClientNoticesTheServerGoingAway) {
  clearClassRegistry();
  register_all_schemas();
  const std::string name =
#if defined(_WIN32) || defined(__CYGWIN__)
      "\\\\.\\pipe\\bison_bridge_upstream_" + std::to_string(generate_id().id);
#else
      "/tmp/bison_bridge_upstream_" + std::to_string(generate_id().id) + ".sock";
#endif
  auto upstream_transport = std::make_unique<named_pipe_server_transport>(name);
  auto upstream_srv = std::make_unique<server>(*upstream_transport);
  upstream_srv->listen();

  memory_server_transport downstream_transport;
  bridge br{downstream_transport, std::make_unique<named_pipe_client_transport>(name)};
  br.start();
  EXPECT_TRUE(br.upstream_connected());

  upstream_srv->stop();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
  while (br.upstream_connected() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  EXPECT_FALSE(br.upstream_connected());

  br.stop();
  upstream_srv.reset();
  upstream_transport.reset();
#if !defined(_WIN32) && !defined(__CYGWIN__)
  std::remove(name.c_str());
#endif
}

TEST(CallFallback, KnownMethodTakesPriorityOverFallback) {
  clearClassRegistry();

  std::atomic<int> fallback_calls{0};
  std::atomic<int> known_calls{0};

  auto proto = dynamic_ptr{"Dual"_key, {}};
  proto->addMethod("knownMethod"_key, method{[&known_calls](dynamic&, const dynamic&) {
                     ++known_calls;
                     return dynamic{};
                   }});
  proto->addMethod(bison_key_t{dynamic::CALL_FALLBACK}, method{[&fallback_calls](dynamic&, const dynamic&) {
                     ++fallback_calls;
                     return dynamic{};
                   }});
  dynamic::addClass(0U, proto, 0U);

  memory_server_transport t;
  server srv{t};
  srv.listen();

  client c{t.connect()};
  c.connect();

  auto proxy = c.instantiate(0U, "Dual"_key).get();

  // Known method goes through the direct dispatch path.
  proxy.call("knownMethod"_key, dynamic{}).get();
  EXPECT_EQ(known_calls.load(), 1);
  EXPECT_EQ(fallback_calls.load(), 0);

  // Unknown method should trigger CALL_FALLBACK.
  proxy.call("unknownMethod"_key, dynamic{}).get();
  EXPECT_EQ(known_calls.load(), 1);
  EXPECT_EQ(fallback_calls.load(), 1);

  c.destroy(std::move(proxy));
  c.disconnect();
  srv.stop();
}
