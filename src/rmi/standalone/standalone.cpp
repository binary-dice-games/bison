// MIT License © 2025 Binary Dice Games
/**
 * @file standalone.cpp
 * @brief Implementation of the in-process client/server pair.
 */
#include "src/rmi/standalone/standalone.hpp"

#include "src/rmi/transport/memory_transport.hpp"

namespace bdg::bison::rmi {

namespace detail {

/// The server half: forwards its hooks to the `standalone` that owns it.
struct standalone_host {
  class host_server : public server {
   public:
    using server::server;

    /// Whose hooks to call. Null for the operations that open and close the
    /// session, so that the hooks never see a partly built or destroyed owner.
    std::atomic<standalone*> owner{nullptr};
    /// The only session; set before `client::connect()` returns.
    bison::key_t session_id;
    context* session = nullptr;

    /// Stop calling the owner's hooks. Waits for an operation in progress (a
    /// one-way call): dispatch holds the context's lock throughout.
    void release_owner() {
      owner.store(nullptr, std::memory_order_release);
      context_holder holder;
      {
        auto contexts = session_contexts().rlock();
        if (auto it = contexts->find(session_id.id); it != contexts->end())
          holder = it->second;
      }
      if (holder)
        holder->wlock();
    }

   protected:
    void on_session_created(context& ctx) override {
      session_id = ctx.session_id;
      session = &ctx;
    }

    bison::dynamic_ptr on_create_object(context& ctx, bison::key_t ns, bison::key_t klass) override {
      return dispatching_ ? dispatching_->on_create_object(ctx, ns, klass) : server::on_create_object(ctx, ns, klass);
    }

    void on_before_dispatch(context& ctx) override {
      dispatching_ = owner.load(std::memory_order_acquire);
      if (dispatching_)
        dispatching_->on_before_dispatch(ctx);
    }

    void on_after_dispatch(context& ctx, bison::key_t op) noexcept override {
      if (auto* o = std::exchange(dispatching_, nullptr))
        o->on_after_dispatch(ctx, op);
    }

   private:
    /// Owner for the operation in progress, so that before and after always
    /// come in pairs. Dispatch worker only.
    standalone* dispatching_ = nullptr;
  };

  standalone_host() {
    srv.set_trace_lines(false);
    srv.set_max_dispatch_workers(1);
    srv.listen();
  }

  ~standalone_host() {
    srv.stop(); // while host_server's overrides still exist
  }

  const shared::serializer_ptr serializer = std::make_shared<shared::null_serializer>();
  transport::memory_server_transport transport;
  host_server srv{transport, serializer};
};

standalone_host_owner::standalone_host_owner() : host_(std::make_unique<standalone_host>()) {}
standalone_host_owner::~standalone_host_owner() = default;

} // namespace detail

// ── Lifecycle ──────────────────────────────────────────────────────────────

standalone::standalone() : client(host_->transport.connect(), host_->serializer) {
  client::connect();
  host_->srv.owner.store(this, std::memory_order_release);
}

standalone::~standalone() {
  host_->srv.release_owner();
}

/** @copydoc bdg::bison::rmi::standalone::connect */
void standalone::connect(bison::dynamic /*params*/) {
  if (!session_created_.exchange(true))
    on_session_created(*host_->srv.session);
}

/** @copydoc bdg::bison::rmi::standalone::disconnect */
void standalone::disconnect() {
  if (session_destroyed_.exchange(true))
    return;
  on_session_destroyed(*host_->srv.session);
  host_->srv.release_owner();
  client::disconnect();
}

/** @copydoc bdg::bison::rmi::standalone::session_context */
server::context_holder standalone::session_context() const {
  auto contexts = host_->srv.session_contexts().rlock();
  const auto it = contexts->find(host_->srv.session_id.id);
  return it == contexts->end() ? nullptr : it->second;
}

// ── Profiling ────────────────────────────────────────────────────────────

/** @copydoc bdg::bison::rmi::standalone::enable_profiling */
void standalone::enable_profiling(std::filesystem::path output_dir) {
  host_->srv.enable_profiling(std::move(output_dir));
}

/** @copydoc bdg::bison::rmi::standalone::start_capture_now */
bool standalone::start_capture_now(std::string_view label) {
  return host_->srv.start_capture_now(label);
}

/** @copydoc bdg::bison::rmi::standalone::stop_capture_now */
void standalone::stop_capture_now() {
  host_->srv.stop_capture_now();
}

/** @copydoc bdg::bison::rmi::standalone::is_capture_active_now */
bool standalone::is_capture_active_now() const {
  return host_->srv.is_capture_active_now();
}

} // namespace bdg::bison::rmi
