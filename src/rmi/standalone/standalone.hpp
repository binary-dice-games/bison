// MIT License © 2025 Binary Dice Games
/**
 * @file standalone.hpp
 * @brief An RMI client and its server in one object, in one process.
 *
 * Include this header (or `src/rmi/rmi.hpp`) to use `standalone` in place of a
 * `client` that connects to a server elsewhere.
 */
#pragma once

#include "src/bison/bison.hpp"
#include "src/rmi/client/client.hpp"
#include "src/rmi/server/server.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <string_view>

namespace bdg::bison::rmi {

class standalone;

namespace detail {

struct standalone_host;

/**
 * @brief Owns the server half of a `standalone`. A base class rather than a
 *        member so that it is built before, and destroyed after, the client.
 */
class standalone_host_owner {
 protected:
  standalone_host_owner();
  ~standalone_host_owner();

  std::unique_ptr<standalone_host> host_;
};

} // namespace detail

/**
 * @brief In-process RMI runtime: a `client` connected to a private `server`.
 *
 * Both halves are the ordinary ones, joined by a `memory_server_transport` and
 * a `null_serializer`, so every operation behaves as it does against a remote
 * server, without being encoded. The session is open from construction until
 * `disconnect()`; use the inherited `client` interface (`instantiate()`,
 * `describe()`, ...) at any time in between.
 *
 * ## Typical usage
 *
 * ```cpp
 * // Register classes once at startup.
 * bison::dynamic::registerClass<MyClass>("MyClass");
 *
 * bdg::bison::rmi::standalone sa;
 * auto prx = sa.instantiate(0U, "MyClass"_key).get();
 * prx.set({...}).get();
 * auto result = prx.call("myMethod"_key, {}).get();
 * sa.destroy(std::move(prx));
 * ```
 *
 * ## Thread safety
 *
 * Operations may be issued from any thread; the server's one dispatch worker
 * runs them in order. Event handlers run on the client's event thread, so,
 * like those of any `client`, they may issue RPCs and wait for them, and they
 * may still be running when the call that raised the event has returned.
 */
class standalone : private detail::standalone_host_owner, public client {
 public:
  standalone();
  ~standalone() override;

  // ── Session ──────────────────────────────────────────────────────────────

  /**
   * @brief Fires `on_session_created()` on the first call; later calls do
   *        nothing. The session itself is open since construction.
   *
   * @param params Ignored.
   */
  void connect(bison::dynamic params = bison::dynamic{});

  /**
   * @brief Fires `on_session_destroyed()`, then closes the session: remaining
   *        objects run their `__destruct` hook, and operations fail from then
   *        on. Later calls do nothing.
   */
  void disconnect();

  /**
   * @brief The session's context, lockable from any thread.
   *
   * The dispatch worker holds the write lock while it runs an operation.
   */
  server::context_holder session_context() const;

  // ── Profiling ─────────────────────────────────────────────────────────

  /**
   * @brief Opt into Perfetto trace capture for this standalone process.
   *
   * Registers the `__BisonProfiler` class and installs a
   * `server_local_recorder` as the process-wide active `recorder`, so this
   * process's own `BISON_TRACE_SCOPE`/`BISON_TRACE_INSTANT` calls record
   * into a trace file under @p output_dir. See
   * `bdg::bison::rmi::server::enable_profiling()`.
   *
   * @param output_dir Directory `startCapture` writes `.perfetto-trace`
   *                    files into.
   */
  void enable_profiling(std::filesystem::path output_dir);

  /**
   * @brief Start capture directly from this process, without going through
   *        an RMI client/proxy call.
   *
   * No-op (returns `false`) if `enable_profiling()` was never called.
   * Idempotent if capture is already active.
   *
   * @param label Optional cosmetic label recorded with the session; not used
   *              for path construction.
   * @return `true` if capture is active after the call.
   */
  bool start_capture_now(std::string_view label = {});

  /**
   * @brief Stop capture and finalize the trace file, direct C++ call
   *        equivalent of the RMI-facing `stopCapture` method.
   *
   * No-op if profiling was never enabled or capture is already inactive.
   */
  void stop_capture_now();

  /** @brief `true` if profiling is enabled and capture is currently active. */
  bool is_capture_active_now() const;

 protected:
  // ── Extensibility hooks, forwarded from the server half ───────────────────

  /**
   * @brief Called once, the first time `connect()` is invoked.
   *
   * Fires on the calling thread without any lock held, so the override may
   * call `instantiate()` and other operations. Override to attach per-session
   * state.
   *
   * @param ctx The session's context.
   */
  virtual void on_session_created(context& ctx) {
    (void)ctx;
  }

  /**
   * @brief Called once, the first time `disconnect()` is invoked, on the
   *        calling thread and while the session still works.
   *
   * @note Not called when the destructor closes the session (i.e.
   *       `disconnect()` was never called explicitly): virtual dispatch is
   *       unavailable at that point, see `client::on_disconnect()`.
   *
   * @param ctx The session's context.
   */
  virtual void on_session_destroyed(context& ctx) {
    (void)ctx;
  }

  /**
   * @brief Factory hook called when an object is instantiated.
   *
   * The default is `bison::dynamic::create_instance`, which respects a factory
   * registered via `dynamic::addClass(..., factory)`. Override to return a
   * session-aware subclass instead.
   *
   * Called on the dispatch worker with the context's write lock held: do not
   * wait for another operation in here.
   *
   * @param ctx   The session's context.
   * @param ns    Namespace key of the requested class.
   * @param klass Class key of the requested type.
   * @return Heap-allocated `dynamic` (or subclass) for the new object.
   */
  virtual bison::dynamic_ptr on_create_object(context& ctx, bison::key_t ns, bison::key_t klass) {
    (void)ctx;
    return bison::dynamic::create_instance(ns, klass);
  }

  /**
   * @brief Called on the dispatch worker before each operation, except the
   *        ones that open and close the session.
   *
   * @param ctx The session's context.
   */
  virtual void on_before_dispatch(context& ctx) {
    (void)ctx;
  }

  /**
   * @brief Called on the dispatch worker after each operation, whether it
   *        succeeded or not, and before its caller gets the result; exactly
   *        once per `on_before_dispatch()`.
   *
   * Nobody waits for one-way calls. A subclass that uses them together with
   * these hooks must call `disconnect()` before it is destroyed.
   *
   * @param ctx The session's context.
   * @param op  The operation that ran (`OP_GET`, `OP_SET`, `OP_CALL`, ...).
   */
  virtual void on_after_dispatch(context& ctx, bison::key_t op) noexcept {
    (void)ctx;
    (void)op;
  }

 private:
  friend struct detail::standalone_host;

  /// Guards one-time firing of on_session_created()/on_session_destroyed().
  std::atomic<bool> session_created_{false};
  std::atomic<bool> session_destroyed_{false};
};

} // namespace bdg::bison::rmi
