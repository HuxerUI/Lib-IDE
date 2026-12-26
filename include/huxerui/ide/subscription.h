#pragma once
#ifndef HUXERUI_IDE_SUBSCRIPTION_H
#define HUXERUI_IDE_SUBSCRIPTION_H

/// @file
/// @brief Move-only RAII subscription handle (`IdeSubscription`) shared across all `Lib-IDE` registries and services.

#include <functional>
#include <utility>

namespace huxerui::ide {

/// @brief Move-only RAII handle that automatically unsubscribes its listener on destruction or `Reset()`.
class [[nodiscard]] IdeSubscription final {
public:
  /// @brief Constructs an empty inactive subscription handle.
  IdeSubscription() noexcept = default;
  IdeSubscription(const IdeSubscription&) = delete;
  IdeSubscription& operator=(const IdeSubscription&) = delete;

  /// @brief Transfers ownership of an active subscription.
  IdeSubscription(IdeSubscription&& other) noexcept : unsubscribe_(std::exchange(other.unsubscribe_, {})) {}

  /// @brief Releases any existing subscription and transfers ownership from `other`.
  IdeSubscription& operator=(IdeSubscription&& other) noexcept {
    if (this != &other) {
      Reset();
      unsubscribe_ = std::exchange(other.unsubscribe_, {});
    }
    return *this;
  }

  /// @brief Unsubscribes automatically if still active.
  ~IdeSubscription() { Reset(); }

  /// @brief Constructs an active subscription from an unsubscribe callback.
  explicit IdeSubscription(std::function<void()> unsubscribe) noexcept : unsubscribe_(std::move(unsubscribe)) {}

  /// @brief Reports whether this handle currently holds an active subscription.
  explicit operator bool() const noexcept { return static_cast<bool>(unsubscribe_); }

  /// @brief Cancels this subscription immediately; idempotent and noexcept-safe during teardown.
  void Reset() noexcept {
    if (auto fn = std::exchange(unsubscribe_, {})) {
      try {
        fn();
      } catch (...) {
      }
    }
  }

private:
  std::function<void()> unsubscribe_;
};

} // namespace huxerui::ide

#endif // HUXERUI_IDE_SUBSCRIPTION_H
