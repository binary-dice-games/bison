// MIT License © 2025 Binary Dice Games
/**
 * @file serializer.hpp
 * @brief How RMI messages are represented while a transport carries them.
 *
 * A `client` and a `server` each take a transport, which moves messages, and a
 * serializer, which decides what a message looks like. The two are independent:
 * any serializer that produces bytes works with every transport.
 */
#pragma once

#include "src/rmi/shared/envelope.hpp"

#include <memory>
#include <variant>

namespace bdg::bison::rmi::shared {

/**
 * @brief What a transport carries: bytes, or, inside one process, the envelope
 *        itself.
 */
using message = std::variant<envelope, bison::buffer>;

/**
 * @brief Converts envelopes to messages and back.
 *
 * One instance is shared by all threads and sessions of a client or server, so
 * implementations must be stateless or thread-safe. Client and server must use
 * serializers that understand each other's bytes.
 */
struct serializer_iface {
  /**
   * @brief Turn @p env into a message that shares no memory with the sender.
   *
   * Runs on the sending thread, under the locks that protect the payload.
   */
  virtual message pack(envelope env) const = 0;

  /**
   * @brief Turn received bytes into an envelope. Messages that already are
   *        envelopes never get here, see `to_envelope()`.
   * @throws std::exception when @p bytes cannot be decoded.
   */
  virtual envelope unpack(const bison::buffer& bytes) const = 0;

  /**
   * @brief Whether `pack()` returns envelopes, which only a transport that
   *        `carries_envelopes()` can take.
   */
  virtual bool in_process_only() const {
    return false;
  }

  virtual ~serializer_iface() = default;
};

using serializer_ptr = std::shared_ptr<const serializer_iface>;

/** @brief The bison wire format (FORMAT.md). The default. */
class bison_serializer : public serializer_iface {
 public:
  message pack(envelope env) const override;
  envelope unpack(const bison::buffer& bytes) const override;
};

/**
 * @brief Passes envelopes on without producing bytes.
 *
 * `pack()` only separates the payload from its sender (`envelope::detach()`),
 * so the receiver gets the same objects as with `bison_serializer`.
 */
class null_serializer : public bison_serializer {
 public:
  message pack(envelope env) const override;
  bool in_process_only() const override {
    return true;
  }
};

/** @brief Shared instance of the default serializer. */
serializer_ptr default_serializer();

/** @brief The envelope in @p msg, unpacked by @p serializer if it is bytes. */
envelope to_envelope(const serializer_iface& serializer, message msg);

} // namespace bdg::bison::rmi::shared
