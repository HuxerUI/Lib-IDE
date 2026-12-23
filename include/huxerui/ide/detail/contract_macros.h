#pragma once

/// @file
/// @brief Dual-mode remote contract annotations, `ExtensionPoint`, and `Subscription` aliases.
///
/// When `HUXERUI_IDE_HAS_PLUGINKIT` is defined, contracts bind directly to `Lib-PluginKit` v1
/// (`HPK_REMOTE`, `HPK_REMOTE_CONTRACT`, `HPK_CONCURRENT`, `huxerui::pluginkit::ExtensionPoint`,
/// and `huxerui::pluginkit::Subscription`). When disabled (for example on WebAssembly or in
/// lightweight in-process builds), zero-dependency source-compatible fallbacks allow every
/// extension contract and provider implementation to compile unchanged.

#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <huxerui/task.h>

#if defined(HUXERUI_IDE_HAS_PLUGINKIT)
#include <huxerui/pluginkit/contract.h>
/// @brief Marks an interface for `Lib-PluginKit` remote binding generation.
#define IDE_REMOTE HPK_REMOTE
/// @brief Marks an interface with a stable contract identifier and positive schema version.
/// @param id Stable reverse-DNS contract identifier string literal.
/// @param version Positive integer schema version.
#define IDE_REMOTE_CONTRACT(id, version) HPK_REMOTE_CONTRACT(id, version)
/// @brief Marks a contract interface or method as safe for concurrent in-flight remote calls.
#define IDE_CONCURRENT HPK_CONCURRENT
#else
/// @brief Marks an interface for remote binding generation (no-op when `HUXERUI_IDE_HAS_PLUGINKIT` is unset).
#define IDE_REMOTE
/// @brief Marks an interface with a stable contract identifier and version (no-op without PluginKit).
/// @param id Stable reverse-DNS contract identifier string literal.
/// @param version Positive integer schema version.
#define IDE_REMOTE_CONTRACT(id, version)
/// @brief Marks a contract method as concurrent-safe (no-op without PluginKit).
#define IDE_CONCURRENT
#endif

namespace huxerui::ide::sdk {

#if defined(HUXERUI_IDE_HAS_PLUGINKIT)

/// @brief Typed identifier binding an extension contract interface to its PluginKit extension point.
/// @tparam Interface Contract interface class annotated with `IDE_REMOTE_CONTRACT`.
template <class Interface>
using ExtensionPoint = huxerui::pluginkit::ExtensionPoint<Interface>;

/// @brief Move-only revocable handle representing an active headless asynchronous plugin subscription.
/// @tparam T Optional handshake payload returned on subscribe, or `void`.
template <class T = void>
using Subscription = huxerui::pluginkit::Subscription<T>;

#else

/// @brief Associates a typed SDK contract interface with a stable extension point identifier.
/// @tparam Interface Contract interface accepted by this extension point.
template <class Interface>
struct ExtensionPoint {
  /// Stable reverse-DNS extension point identifier matched against plugin manifests.
  std::string_view id;
};

namespace detail {

/// @brief Shared teardown state backing in-process fallback `Subscription` handles.
struct SubscriptionCore final {
  std::function<void()> on_close;
  std::function<void(std::optional<std::string>)> closed_listener;
  bool closed = false;

  void CloseSync() noexcept {
    if (closed) {
      return;
    }
    closed = true;
    auto close_fn = std::exchange(on_close, {});
    auto listener = std::exchange(closed_listener, {});
    try {
      if (close_fn) {
        close_fn();
      }
      if (listener) {
        listener(std::nullopt);
      }
    } catch (...) {
    }
  }
};

/// @brief Move-only RAII base managing teardown and closure observation for fallback subscriptions.
class SubscriptionBase {
public:
  SubscriptionBase() noexcept = default;
  SubscriptionBase(const SubscriptionBase&) = delete;
  SubscriptionBase& operator=(const SubscriptionBase&) = delete;
  SubscriptionBase(SubscriptionBase&& other) noexcept = default;
  SubscriptionBase& operator=(SubscriptionBase&& other) noexcept = default;

  /// @brief Closes the subscription synchronously if still open.
  ~SubscriptionBase() {
    if (core_) {
      core_->CloseSync();
    }
  }

  /// @brief Registers a callback invoked once when the subscription transitions to closed.
  /// @param handler Listener receiving `std::nullopt` on normal close or a diagnostic reason on failure.
  void OnClosed(std::function<void(std::optional<std::string>)> handler) {
    if (core_) {
      core_->closed_listener = std::move(handler);
    }
  }

  /// @brief Closes the subscription asynchronously and invokes its teardown callback at most once.
  /// @return Task completing once local teardown finishes.
  Task<void> CloseAsync() {
    if (core_) {
      core_->CloseSync();
    }
    co_return;
  }

  /// @brief Reports whether this handle owns an active, unclosed subscription.
  /// @return `true` while open; `false` when default-constructed, moved-from, or closed.
  bool IsOpen() const noexcept { return core_ && !core_->closed; }

protected:
  explicit SubscriptionBase(std::shared_ptr<SubscriptionCore> core) noexcept : core_(std::move(core)) {}

  std::shared_ptr<SubscriptionCore> core_;
};

} // namespace detail

/// @brief Move-only revocable handle representing an active headless asynchronous subscription.
///
/// Source-compatible with `huxerui::pluginkit::Subscription<T>` when built without `Lib-PluginKit`.
/// Destroying the handle revokes the subscription automatically.
///
/// @tparam T Handshake payload returned when the subscription opens, or `void`.
template <class T = void>
class Subscription final : public detail::SubscriptionBase {
public:
  Subscription() noexcept = default;

  /// @brief Creates an active in-process subscription carrying a handshake payload.
  /// @param handshake Initial payload delivered to the subscriber.
  /// @param on_close Optional teardown callback invoked at most once on close or destruction.
  /// @return Move-only open `Subscription` handle.
  static Subscription Create(T handshake, std::function<void()> on_close = {}) {
    auto core = std::make_shared<detail::SubscriptionCore>();
    core->on_close = std::move(on_close);
    return Subscription(std::move(core), std::make_shared<T>(std::move(handshake)));
  }

  /// @brief Reads the handshake payload produced when the subscription opened.
  /// @return Constant reference to the stored handshake payload.
  /// @throws std::logic_error If the subscription handle is empty or moved-from.
  const T& Value() const {
    if (!value_) {
      throw std::logic_error("Subscription handle is empty");
    }
    return *value_;
  }

private:
  Subscription(std::shared_ptr<detail::SubscriptionCore> core, std::shared_ptr<T> value) noexcept
      : detail::SubscriptionBase(std::move(core)), value_(std::move(value)) {}

  std::shared_ptr<T> value_;
};

/// @brief Specialization of `Subscription` for subscriptions without a handshake payload.
template <>
class Subscription<void> final : public detail::SubscriptionBase {
public:
  Subscription() noexcept = default;

  /// @brief Creates an active in-process void subscription.
  /// @param on_close Optional teardown callback invoked at most once on close or destruction.
  /// @return Move-only open `Subscription<void>` handle.
  static Subscription Create(std::function<void()> on_close = {}) {
    auto core = std::make_shared<detail::SubscriptionCore>();
    core->on_close = std::move(on_close);
    return Subscription(std::move(core));
  }

private:
  explicit Subscription(std::shared_ptr<detail::SubscriptionCore> core) noexcept
      : detail::SubscriptionBase(std::move(core)) {}
};

#endif

} // namespace huxerui::ide::sdk
