// MIT License © 2025 Binary Dice Games
/**
 * @file memory_transport.cpp
 * @brief In-process transport implementation used by the RMI runtime.
 */
#include "src/rmi/transport/memory_transport.hpp"

namespace bdg::bison::rmi::transport {

namespace {

using message_queue = bison::synchronized<std::queue<shared::message>>;

void push(message_queue& queue, shared::message message) {
  queue.withWLock([&](auto& q) { q.push(std::move(message)); });
  queue.notify_one();
}

bool pop(
    message_queue& queue,
    const std::atomic<bool>& closed,
    shared::message& message,
    std::chrono::milliseconds timeout) {
  if (!queue.wait_for(timeout, [&](auto& q) { return !q.empty() || closed.load(); }))
    return false;
  return queue.withWLock([&](auto& q) -> bool {
    if (q.empty())
      return false;
    message = std::move(q.front());
    q.pop();
    return true;
  });
}

} // namespace

// memory_client_transport
/** @copydoc
 * bdg::bison::rmi::transport::memory_client_transport::memory_client_transport
 */
memory_client_transport::memory_client_transport(
    std::shared_ptr<memory_channel> ch)
    : ch_(std::move(ch)) {}

/** @copydoc bdg::bison::rmi::transport::memory_client_transport::open */
void memory_client_transport::open(bison::dynamic /*params*/) {}

/** @copydoc bdg::bison::rmi::transport::memory_client_transport::send */
void memory_client_transport::send(bison::buffer frame) {
  push(ch_->c2s, std::move(frame));
}

/** @copydoc bdg::bison::rmi::transport::memory_client_transport::receive */
bool memory_client_transport::receive(bison::buffer& frame, std::chrono::milliseconds timeout) {
  shared::message msg;
  if (!pop(ch_->s2c, ch_->closed, msg, timeout))
    return false;
  frame = std::get<bison::buffer>(std::move(msg));
  return true;
}

/** @copydoc bdg::bison::rmi::transport::memory_client_transport::send_message */
void memory_client_transport::send_message(shared::message msg) {
  push(ch_->c2s, std::move(msg));
}

/** @copydoc bdg::bison::rmi::transport::memory_client_transport::receive_message */
bool memory_client_transport::receive_message(shared::message& msg, std::chrono::milliseconds timeout) {
  return pop(ch_->s2c, ch_->closed, msg, timeout);
}

/** @copydoc bdg::bison::rmi::transport::memory_client_transport::shutdown */
void memory_client_transport::shutdown() {
  *ch_->client_sink.wlock() = nullptr;
  ch_->closed.store(true);
  ch_->c2s.notify_all();
  ch_->s2c.notify_all();
}

/** @copydoc bdg::bison::rmi::transport::memory_client_transport::deliver_to */
void memory_client_transport::deliver_to(std::function<void(shared::envelope)> sink) {
  *ch_->client_sink.wlock() = std::move(sink);
}

// memory_server_connection
/** @copydoc
 * bdg::bison::rmi::transport::memory_server_connection::memory_server_connection
 */
memory_server_connection::memory_server_connection(
    std::shared_ptr<memory_channel> ch)
    : ch_(std::move(ch)) {}

/** @copydoc bdg::bison::rmi::transport::memory_server_connection::send */
void memory_server_connection::send(bison::buffer frame) {
  push(ch_->s2c, std::move(frame));
}

/** @copydoc bdg::bison::rmi::transport::memory_server_connection::receive */
bool memory_server_connection::receive(bison::buffer& frame, std::chrono::milliseconds timeout) {
  shared::message msg;
  if (!pop(ch_->c2s, ch_->closed, msg, timeout))
    return false;
  frame = std::get<bison::buffer>(std::move(msg));
  return true;
}

/** @copydoc bdg::bison::rmi::transport::memory_server_connection::send_message */
void memory_server_connection::send_message(shared::message msg) {
  if (auto* env = std::get_if<shared::envelope>(&msg)) {
    if (auto sink = ch_->client_sink.rlock(); *sink) {
      (*sink)(std::move(*env));
      return;
    }
  }
  push(ch_->s2c, std::move(msg));
}

/** @copydoc bdg::bison::rmi::transport::memory_server_connection::receive_message */
bool memory_server_connection::receive_message(shared::message& msg, std::chrono::milliseconds timeout) {
  return pop(ch_->c2s, ch_->closed, msg, timeout);
}

/** @copydoc bdg::bison::rmi::transport::memory_server_connection::close */
void memory_server_connection::close() {
  ch_->closed.store(true);
  ch_->c2s.notify_all();
  ch_->s2c.notify_all();
}

/** @copydoc bdg::bison::rmi::transport::memory_server_connection::is_closed */
bool memory_server_connection::is_closed() const {
  return ch_->closed.load();
}

// memory_server_transport
/** @copydoc bdg::bison::rmi::transport::memory_server_transport::start */
void memory_server_transport::start(bison::dynamic /*params*/) {
  stopped_.store(false);
}

/** @copydoc bdg::bison::rmi::transport::memory_server_transport::connect */
memory_client_transport memory_server_transport::connect() {
  auto ch = std::make_shared<memory_channel>();
  pending_.withWLock([&](auto& q) { q.push(ch); });
  pending_.notify_one();
  return memory_client_transport{std::move(ch)};
}

/** @copydoc bdg::bison::rmi::transport::memory_server_transport::accept */
std::unique_ptr<server_connection_iface> memory_server_transport::accept(
    std::chrono::milliseconds timeout) {
  if (!pending_.wait_for(timeout, [this](auto& q) {
        return !q.empty() || stopped_.load();
      }))
    return nullptr;
  return pending_.withWLock(
      [](auto& q) -> std::unique_ptr<server_connection_iface> {
        if (q.empty())
          return nullptr;
        auto ch = std::move(q.front());
        q.pop();
        return std::make_unique<memory_server_connection>(std::move(ch));
      });
}

/** @copydoc bdg::bison::rmi::transport::memory_server_transport::stop */
void memory_server_transport::stop() {
  stopped_.store(true);
  pending_.notify_all();
}

} // namespace bdg::bison::rmi::transport
