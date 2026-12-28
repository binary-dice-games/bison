// MIT License © 2025 Binary Dice Games
/**
 * @file client.cpp
 * @brief Implementation of the RMI client runtime and remote proxy calls.
 */
#include "src/rmi/client/client.hpp"
#include "src/rmi/shared/schemas.hpp"

#include <stdexcept>

namespace bdg::bison::rmi {

using namespace shared::constants;

namespace {
// How long client::disconnect() waits for the server's OP_DISCONNECT
// acknowledgment before giving up and tearing down the transport locally
// anyway. Bounds the wait against a peer that is slow, already gone, or
// (e.g. the in-process test transport) doesn't implement is_connected().
constexpr std::chrono::milliseconds kDisconnectAckTimeout{2000};

// Builds the exception used to fail a pending/rejected request with a
// transport-level RMI error. Shared by fail_all_pending() and
// send_request_with_group()'s early-reject path so both report errors in
// the same format.
std::exception_ptr make_transport_error(bison::key_t code, const std::string& message) {
  return std::make_exception_ptr(
      std::runtime_error(message + " (code=" + std::to_string(code.id) + ")"));
}
} // namespace

/** @brief Ensures active transport resources are shut down before destruction.
 */
client::~client() {
  if (running_.load()) {
    try {
      disconnect();
    } catch (...) {
    }
  }
  // disconnect() already joined the threads in the normal path.
  // When the server closes the connection the worker sets running_=false and
  // calls on_disconnect() itself, so the destructor skips disconnect() above —
  // but the threads are still winding down.  Join them here to avoid
  // std::terminate() from a joinable thread being destroyed.
  if (worker_.joinable())
    worker_.join();
  if (event_thread_.joinable())
    event_thread_.join();
}

/** @copydoc bdg::bison::rmi::client::connect */
void client::connect(bison::dynamic params) {
  shared::register_all_schemas();
  bison::dynamic payload = params; // copy before transport consumes it
  release_closed_session();
  transport_.withRLock([&](auto& t) {
    if (serializer_->in_process_only() && !t->carries_envelopes())
      throw std::invalid_argument("This serializer needs an in-process transport");
    t->open(std::move(params));
  });
  handshake_done_.store(false);
  running_.store(true);
  if (serializer_->in_process_only())
    transport_.withRLock(
        [this](auto& t) { t->deliver_to([this](shared::envelope env) { process_frame(std::move(env)); }); });
  worker_ = std::thread(&client::worker_loop, this);
  event_thread_ = std::thread(&client::event_loop, this);

  payload[FIELD_VERSION] = int32_t{PROTOCOL_VERSION};
  auto f = send_request(OP_CONNECT, {}, std::move(payload), false);
  try {
    f.get();
  } catch (const std::exception&) {
    if (running_.load())
      throw; // Server answered OP_CONNECT with an error -- surface it verbatim.
    // The transport opened but the worker loop has already stopped: the peer
    // never completed the handshake (wrong endpoint, not a bison server, or
    // -- for --transport=term -- no host framing this terminal) or the
    // connection dropped first. Report that plainly rather than leaking the
    // internal "Worker thread exiting (code=<hash>)" text to the operator.
    if (worker_.joinable())
      worker_.join();
    if (event_thread_.joinable())
      event_thread_.join();
    throw std::runtime_error("RMI connection handshake failed: no response from the peer");
  }
  handshake_done_.store(true);
  on_connect();
}

/** @copydoc bdg::bison::rmi::client::describe */
std::future<bison::dynamic> client::describe(bison::key_t ns, bison::key_t klass) {
  bison::dynamic payload;
  payload[FIELD_NAMESPACE] = ns;
  payload[FIELD_KLASS] = klass;
  return send_request(OP_DESCRIBE, {}, std::move(payload), false);
}

/** @copydoc bdg::bison::rmi::client::get_dictionary */
std::future<bison::dynamic> client::get_dictionary() {
  return send_request(OP_DICTIONARY, {}, bison::dynamic{}, false);
}

/** @copydoc bdg::bison::rmi::client::get_help */
std::future<bison::dynamic> client::get_help() {
  return send_request(OP_HELP, {}, bison::dynamic{}, false);
}

/** @copydoc bdg::bison::rmi::client::instantiate */
std::future<proxy::dynamic> client::instantiate(bison::key_t ns, bison::key_t klass, bison::dynamic params) {
  bison::dynamic payload;
  payload[FIELD_KLASS] = klass;
  payload[FIELD_NAMESPACE] = ns;
  payload[FIELD_PARAMS] = bison::dynamic_ptr{std::move(params)};

  auto promise = std::make_shared<std::promise<proxy::dynamic>>();
  auto future = promise->get_future();
  send_request(OP_INSTANTIATE, {}, std::move(payload), resolve_with(promise, [this](bison::dynamic result) {
                 proxy::dynamic p{this, result.as<bison::key_t>(FIELD_OBJECT_ID)};
                 on_instantiate(p);
                 return p;
               }));
  return future;
}

/** @copydoc bdg::bison::rmi::client::destroy */
void client::destroy(proxy::dynamic&& proxy) {
  if (!proxy.valid())
    return;
  bison::key_t oid = proxy.object_id();
  proxy.valid_ = false;
  proxy.backend_ = nullptr;
  destroy_object(oid);
}

/** @copydoc bdg::bison::rmi::client::destroy_object */
void client::destroy_object(bison::key_t object_id) {
  on_destroy(object_id);
  unregister_object_events(object_id);

  bison::dynamic payload;
  send_request(OP_DESTROY, object_id, std::move(payload), false).get();
}

/** @copydoc bdg::bison::rmi::client::disconnect */
void client::disconnect() {
  if (!running_.load()) {
    release_closed_session();
    return;
  }

  bison::dynamic payload;
  try {
    // Not oneway: wait (bounded -- see kDisconnectAckTimeout) for the server
    // to acknowledge (see server::handle_disconnect) that cleanup_context()
    // has actually run and it is done pushing anything further for this
    // session, before shutting down transport_ below. Otherwise the
    // transport's read side can stop (e.g. term_transport no longer
    // stripping incoming BISON<...> markers from the wire) while the server
    // is still mid-teardown and sends one more frame, which then leaks onto
    // the underlying terminal instead of being parsed as a protocol frame.
    // Bounded rather than an unconditional .get(): a peer that never
    // responds (already gone, or a transport -- like the in-process test
    // transport -- that doesn't track is_connected()) must not be able to
    // hang disconnect() forever.
    auto f = send_request(OP_DISCONNECT, {}, std::move(payload), false);
    f.wait_for(kDisconnectAckTimeout);
  } catch (...) {
  }

  running_.store(false);
  transport_.withRLock([](auto& t) { t->shutdown(); }); // unblock worker_loop's transport->receive()
  event_queue_.notify_one(); // unblock event_loop if it is idle-waiting
  if (worker_.joinable())
    worker_.join(); // worker exits, fail_all_pending is called there
  if (event_thread_.joinable())
    event_thread_.join(); // drain remaining queued events then exit

  on_disconnect();
  fail_all_pending(ERR_TRANSPORT_ERROR, "Client disconnected"); // safety net
}

/** @copydoc bdg::bison::rmi::client::release_closed_session */
void client::release_closed_session() {
  if (running_.load() || !(worker_.joinable() || event_thread_.joinable()))
    return;
  // Called from the worker itself (e.g. an on_disconnect() override that
  // calls disconnect()): it cannot join itself; connect() will later.
  if (std::this_thread::get_id() == worker_.get_id() || std::this_thread::get_id() == event_thread_.get_id())
    return;
  transport_.withRLock([](auto& t) { t->shutdown(); });
  event_queue_.notify_one();
  if (worker_.joinable())
    worker_.join();
  if (event_thread_.joinable())
    event_thread_.join();
}

/** @copydoc bdg::bison::rmi::client::send_request */
std::future<bison::dynamic>
client::send_request(bison::key_t op, bison::key_t object_id, bison::dynamic payload, bool oneway) {
  return send_request_with_group(op, object_id, bison::key_t{0u}, std::move(payload), oneway);
}

/** @copydoc bdg::bison::rmi::client::send_request_with_group */
std::future<bison::dynamic> client::send_request_with_group(
    bison::key_t op, bison::key_t object_id, bison::key_t group, bison::dynamic payload, bool oneway) {
  auto promise = std::make_shared<std::promise<bison::dynamic>>();
  auto future = promise->get_future();
  if (oneway) {
    post(op, object_id, group, std::move(payload), std::nullopt);
    promise->set_value(bison::dynamic{});
  } else {
    post(op, object_id, group, std::move(payload), resolve_with(promise, [](bison::dynamic r) { return r; }));
  }
  return future;
}

void client::send_request(bison::key_t op, bison::key_t object_id, bison::dynamic payload, completion done) {
  post(op, object_id, bison::key_t{0u}, std::move(payload), std::move(done));
}

/** @brief Send one request; without @p done it is oneway. */
void client::post(
    bison::key_t op,
    bison::key_t object_id,
    bison::key_t group,
    bison::dynamic payload,
    std::optional<completion> done) {
  shared::envelope env;
  env.kind = KIND_REQUEST;
  env.op = op;
  env.request_id = shared::generate_id();
  env.object_id = object_id;
  env.group = group;
  env.oneway = !done;
  env.payload = std::move(payload);
  const bison::hash_t id = env.request_id.id;
  auto msg = serializer_->pack(std::move(env));

  if (done) {
    auto lp = pending_.wlock();
    // Once the worker loop has stopped nothing would complete the request.
    // Checked under pending_'s lock because the final fail_all_pending()
    // runs after running_ turned false and takes this lock.
    if (!running_.load(std::memory_order_acquire)) {
      lp.unlock();
      done->failed(make_transport_error(ERR_TRANSPORT_ERROR, "Client disconnected"));
      return;
    }
    (*lp)[id] = std::move(*done);
  }
  try {
    transport_.withRLock([&](auto& t) { t->send_message(std::move(msg)); });
  } catch (...) {
    pending_.wlock()->erase(id);
    throw;
  }
}

/** @copydoc bdg::bison::rmi::client::register_event_handler */
void client::register_event_handler(
    bison::key_t object_id,
    bison::key_t name,
    std::function<void(bison::dynamic)> handler) {
  event_handlers_.wlock()->operator[](object_id.id)[name.id] = std::move(handler);
}

/** @copydoc bdg::bison::rmi::client::unregister_object_events */
void client::unregister_object_events(bison::key_t object_id) {
  event_handlers_.wlock()->erase(object_id.id);
}

/**
 * @brief Receive loop that decodes frames and dispatches responses/events.
 */
void client::worker_loop() {
  while (running_.load(std::memory_order_acquire)) {
    shared::message msg;
    if (!transport_.withRLock([&](auto& t) { return t->receive_message(msg, std::chrono::milliseconds{50}); })) {
      bool connected = transport_.withRLock([](auto& t) { return t->is_connected(); });
      if (!connected) {
        // Server closed the connection — trigger a clean disconnect.
        running_.store(false);
        event_queue_.notify_one();
        on_disconnect();
      }
      continue;
    }
    try {
      process_frame(shared::to_envelope(*serializer_, std::move(msg)));
    } catch (...) {
      // Undecodable. Before the first answer that means the peer speaks
      // another format; without this connect() would wait forever.
      if (!handshake_done_.load())
        fail_all_pending(ERR_TRANSPORT_ERROR, "Cannot decode the peer's answer; does it use the same serializer?");
    }
  }
  fail_all_pending(ERR_TRANSPORT_ERROR, "Worker thread exiting");
}

/**
 * @brief Drain the event queue and invoke handlers one at a time.
 *
 * Runs on a dedicated thread so handlers may safely make blocking RMI calls
 * without deadlocking the worker thread that delivers responses.  Exits when
 * `running_` is false and the queue is empty.
 */
void client::event_loop() {
  while (true) {
    event_queue_.wait(
        [this](auto& q) { return !q.empty() || !running_.load(std::memory_order_acquire); });

    std::function<void()> task;
    bool have_task = event_queue_.withWLock([&](auto& q) {
      if (q.empty())
        return false;
      task = std::move(q.front());
      q.pop();
      return true;
    });
    if (!have_task)
      break;
    task();
  }
}

/**
 * @brief Route one decoded envelope to response resolution or event delivery.
 * @param env Decoded envelope object.
 */
void client::process_frame(shared::envelope env) {
  bison::key_t kind = env.kind;

  if (kind == KIND_RESPONSE) {
    bison::key_t request_id = env.request_id;

    completion done;
    {
      auto lp = pending_.wlock();
      auto it = lp->find(request_id.id);
      if (it == lp->end())
        return;
      done = std::move(it->second);
      lp->erase(it);
    }

    const auto code = env.error.as<bison::key_t>(FIELD_ERROR_CODE);
    if (static_cast<bison::hash_t>(code) != 0u) {
      std::string message = "RMI error";
      if (const auto* msg = env.error.findField(FIELD_ERROR_MESSAGE); msg != nullptr) {
        message = msg->as<std::string>();
      }
      done.failed(make_transport_error(code, message));
    } else {
      done.done(std::move(env.payload));
    }

  } else if (kind == KIND_EVENT) {
    bison::key_t object_id = env.object_id;
    auto& pval = env.payload;

    bison::key_t event_name = pval.as<bison::key_t>(FIELD_NAME);

    bison::dynamic params;
    auto& params_field = pval[FIELD_PARAMS];
    if (params_field.is<bison::dynamic_ptr>()) {
      auto ptr = params_field.as<bison::dynamic_ptr>();
      if (ptr)
        params = std::move(*ptr);
    }

    std::function<void(bison::dynamic)> handler;
    {
      auto lp = event_handlers_.rlock();
      auto oit = lp->find(object_id.id);
      if (oit != lp->end()) {
        auto eit = oit->second.find(event_name.id);
        if (eit != oit->second.end())
          handler = eit->second;
      }
    }
    if (handler) {
      event_queue_.withWLock([&](auto& q) {
        q.push([h = std::move(handler), p = std::move(params)]() mutable {
          try {
            h(std::move(p));
          } catch (...) {
          }
        });
      });
      event_queue_.notify_one();
    }
  }
}

/**
 * @brief Fail all unresolved requests with a transport-level RMI error.
 * @param code Error code token.
 * @param message Human-readable error message.
 */
void client::fail_all_pending(bison::key_t code, const std::string& message) {
  std::unordered_map<bison::hash_t, completion> local;
  {
    auto lp = pending_.wlock();
    local = std::move(*lp);
  }
  for (auto& [id, done] : local)
    done.failed(make_transport_error(code, message));
}

} // namespace bdg::bison::rmi
