/*
 * Copyright (C) 2022 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "hci/acl_manager/acl_scheduler.h"

#include <bluetooth/log.h>
#include <com_android_bluetooth_flags.h>

#include <deque>
#include <functional>
#include <optional>
#include <unordered_set>
#include <utility>
#include <variant>

namespace bluetooth {
namespace hci {

namespace acl_manager {

struct AclCreateConnectionQueueEntry {
  Address address;
  common::ContextualOnceCallback<void()> callback;
};

struct RemoteNameRequestQueueEntry {
  Address address;
  common::ContextualOnceCallback<void()> callback;
  common::ContextualOnceCallback<void()> callback_when_cancelled;
};

using QueueEntry = std::variant<AclCreateConnectionQueueEntry, RemoteNameRequestQueueEntry>;

struct AclScheduler::impl {
  impl(os::Handler* handler) : handler_(handler) {}

  void EnqueueOutgoingAclConnection(Address address,
                                    common::ContextualOnceCallback<void()> start_connection) {
    pending_outgoing_operations_.push_back(
            AclCreateConnectionQueueEntry{address, std::move(start_connection)});
    try_dequeue_next_operation();
  }

  void RegisterPendingIncomingConnection(Address address) {
    incoming_connecting_address_set_.insert(address);
  }

  void ReportAclConnectionCompletion(
          Address address, common::ContextualOnceCallback<void()> handle_outgoing_connection,
          common::ContextualOnceCallback<void()> handle_incoming_connection,
          common::ContextualOnceCallback<void(std::string)> handle_unknown_connection) {
    // Check if an outgoing request (a) exists, (b) is a Create Connection, (c) matches the received
    // address
    if (outgoing_entry_.has_value()) {
      auto entry = std::get_if<AclCreateConnectionQueueEntry>(&outgoing_entry_.value());
      if (entry != nullptr && entry->address == address) {
        // If so, clear the current entry and advance the queue
        outgoing_entry_.reset();
        // If we deliberately cancelled this outgoing to let a colliding incoming connection
        // win (see CancelOutgoingAclConnectionIfPending), the controller emits a separate
        // Connection Complete for the incoming. In that case we must NOT erase the pending
        // incoming below - it still needs to be reported through handle_incoming_connection
        // when its own completion arrives.
        bool cancelled_for_incoming = cancelled_outgoing_address_set_.erase(address) != 0;
        handle_outgoing_connection();
        // Check if incoming request also exists for this address
        if (!cancelled_for_incoming &&
            com_android_bluetooth_flags_acl_fix_in_and_out_connection_reqs() &&
            incoming_connecting_address_set_.find(address) !=
                    incoming_connecting_address_set_.end()) {
          log::warn("Incoming connection request also exists for {}", address);
          incoming_connecting_address_set_.erase(address);
        }
        try_dequeue_next_operation();
        return;
      }
    }

    // Otherwise check if it's an incoming request and advance the queue if so
    if (incoming_connecting_address_set_.find(address) != incoming_connecting_address_set_.end()) {
      incoming_connecting_address_set_.erase(address);
      handle_incoming_connection();
    } else {
      handle_unknown_connection(set_of_incoming_connecting_addresses());
    }
    try_dequeue_next_operation();
  }

  void ReportOutgoingAclConnectionFailure() {
    if (!outgoing_entry_.has_value()) {
      log::error("Outgoing connection failure reported, but none present!");
      return;
    }
    auto entry = std::get_if<AclCreateConnectionQueueEntry>(&outgoing_entry_.value());
    if (entry == nullptr) {
      log::error("Outgoing connection failure reported, but we're currently doing an RNR!");
      return;
    }
    outgoing_entry_.reset();
    try_dequeue_next_operation();
  }

  void CancelAclConnection(Address address,
                           common::ContextualOnceCallback<void()> cancel_connection,
                           common::ContextualOnceCallback<void()> cancel_connection_completed) {
    auto ok = cancel_outgoing_or_queued_connection(
            [&](auto& entry) {
              auto entry_ptr = std::get_if<AclCreateConnectionQueueEntry>(&entry);
              return entry_ptr != nullptr && entry_ptr->address == address;
            },
            [&]() { cancel_connection(); },
            [&](auto /* entry */) { cancel_connection_completed(); });
    if (ok) {
      return;
    }
    // Only reachable when an incoming connection's Accept Connection Request failed (Command
    // Disallowed / similar), which means the controller will never send a matching Connection
    // Complete for it. If the address was registered as a pending incoming connection, clear it
    // here - otherwise it blocks every future outgoing operation (ACL connections *and* Remote
    // Name Requests, to any peer) until AclScheduler::Stop() runs.
    if (incoming_connecting_address_set_.erase(address) != 0) {
      log::info("Cleared pending incoming connection to {} after failed accept", address);
      try_dequeue_next_operation();
      return;
    }
    log::error("Attempted to cancel connection to {} that does not exist", address);
  }

  // Cancel an outstanding/queued OUTGOING Create Connection to this address, if any, so it does
  // not collide at the controller with an incoming connection request from the same peer. Unlike
  // CancelAclConnection this is a silent no-op when nothing matches, so it is safe to call
  // unconditionally on every incoming connection.
  void CancelOutgoingAclConnectionIfPending(
          Address address, common::ContextualOnceCallback<void()> cancel_connection) {
    // Is this address the currently-outstanding outgoing Create Connection?
    if (outgoing_entry_.has_value()) {
      auto* entry = std::get_if<AclCreateConnectionQueueEntry>(&outgoing_entry_.value());
      if (entry != nullptr && entry->address == address) {
        // The Create Connection was already sent; ask the caller to emit Create Connection
        // Cancel. outgoing_entry_ stays set until the resulting Connection Complete arrives
        // (same contract as CancelAclConnection). Remember that we cancelled it on purpose so
        // ReportAclConnectionCompletion does not erase the incoming we are about to accept.
        log::info("Cancelling outstanding outgoing connection to {} to accept incoming", address);
        cancelled_outgoing_address_set_.insert(address);
        cancel_connection();
        return;
      }
    }
    // Otherwise drop any queued (not-yet-started) outgoing Create Connection to this address. Such
    // an entry never reached the controller, so there is no Connection Complete to wait for and
    // nothing to remember.
    auto it = std::find_if(pending_outgoing_operations_.begin(), pending_outgoing_operations_.end(),
                           [&](const QueueEntry& e) {
                             auto* p = std::get_if<AclCreateConnectionQueueEntry>(&e);
                             return p != nullptr && p->address == address;
                           });
    if (it != pending_outgoing_operations_.end()) {
      log::info("Dropping queued outgoing connection to {} to accept incoming", address);
      pending_outgoing_operations_.erase(it);
    }
  }

  void EnqueueRemoteNameRequest(Address address,
                                common::ContextualOnceCallback<void()> start_request,
                                common::ContextualOnceCallback<void()> cancel_request_completed) {
    if (stopped_) {
      log::warn("Scheduler stopped, not enqueuing RemoteNameRequest.");
      return;
    }
    // Fast path: an RNR to a device that already has an established ACL connection does not
    // need the controller's paging resource, so it must not be starved behind an unrelated
    // outgoing operation that IS using that resource (e.g. an ACL Create Connection to a
    // different device). Dispatch immediately, tracked separately from outgoing_entry_/
    // pending_outgoing_operations_ since it never contends for either.
    if (is_already_connected_ && is_already_connected_(address) &&
        !in_flight_connected_rnrs_.contains(address)) {
      log::info(
              "RNR target {} already has an ACL connection - dispatching immediately, bypassing "
              "queue",
              address);
      in_flight_connected_rnrs_.insert(address);
      start_request();
      return;
    }
    pending_outgoing_operations_.push_back(RemoteNameRequestQueueEntry{
            address, std::move(start_request), std::move(cancel_request_completed)});
    try_dequeue_next_operation();
  }

  void ReportRemoteNameRequestCompletion(Address address) {
    auto fast_path_it = in_flight_connected_rnrs_.find(address);
    if (fast_path_it != in_flight_connected_rnrs_.end()) {
      in_flight_connected_rnrs_.erase(fast_path_it);
      log::info("Remote name request (already-connected fast path) completed for {}", address);
      return;
    }

    if (!outgoing_entry_.has_value()) {
      log::error("Remote name request completion reported, but none taking place!");
      return;
    }

    std::visit(
            [](auto&& entry) {
              using T = std::decay_t<decltype(entry)>;
              if constexpr (std::is_same_v<T, RemoteNameRequestQueueEntry>) {
                log::info("Remote name request completed");
              } else if constexpr (std::is_same_v<T, AclCreateConnectionQueueEntry>) {
                log::error(
                        "Received RNR completion when ACL connection is outstanding - assuming the "
                        "connection has failed and continuing");
              } else {
                static_assert(!sizeof(T*), "non-exhaustive visitor!");
              }
            },
            outgoing_entry_.value());

    outgoing_entry_.reset();
    try_dequeue_next_operation();
  }

  void CancelRemoteNameRequest(Address address,
                               common::ContextualOnceCallback<void()> cancel_request) {
    if (in_flight_connected_rnrs_.contains(address)) {
      // Already dispatched via the fast path (mirrors the "already outgoing" cancel branch
      // below) - actually cancel at the HCI layer; ReportRemoteNameRequestCompletion will clear
      // the tracking entry once the cancellation completes.
      cancel_request();
      return;
    }
    auto ok = cancel_outgoing_or_queued_connection(
            [&](auto& entry) {
              auto entry_ptr = std::get_if<RemoteNameRequestQueueEntry>(&entry);
              return entry_ptr != nullptr && entry_ptr->address == address;
            },
            [&]() { cancel_request(); },
            [](auto entry) {
              std::get<RemoteNameRequestQueueEntry>(entry).callback_when_cancelled();
            });
    if (!ok) {
      log::error("Attempted to cancel remote name request to {} that does not exist", address);
    }
  }

  void Stop() {
    stopped_ = true;
    if (!com_android_bluetooth_flags_same_handler_for_all_modules()) {
      handler_->Clear();
      handler_->WaitUntilStopped(std::chrono::milliseconds(2000));
      delete handler_;
    }
    pending_outgoing_operations_.clear();
    outgoing_entry_.reset();
    incoming_connecting_address_set_.clear();
    cancelled_outgoing_address_set_.clear();
    in_flight_connected_rnrs_.clear();
    log::info("AclScheduler stopped: state cleared.");
  }

  void SetConnectionCheckCallback(std::function<bool(Address)> is_already_connected) {
    is_already_connected_ = std::move(is_already_connected);
  }

private:
  bool ready_to_send_next_operation() const {
    if (stopped_) {
      return false;
    }
    if (pending_outgoing_operations_.empty()) {
      return false;
    }
    if (const RemoteNameRequestQueueEntry* peek =
                std::get_if<RemoteNameRequestQueueEntry>(&pending_outgoing_operations_.front())) {
      if (incoming_connecting_address_set_.contains(peek->address)) {
        log::info("Pending incoming connection and outgoing RNR to same peer:{}", peek->address);
        return true;
      }
    }
    return incoming_connecting_address_set_.empty() && !outgoing_entry_.has_value();
  }

  std::stringstream log_queue_entry(const QueueEntry& entry) {
    std::stringstream ss;
    if (const RemoteNameRequestQueueEntry* peek =
                std::get_if<RemoteNameRequestQueueEntry>(&entry)) {
      ss << "RNR to " << peek->address.ToRedactedStringForLogging();
    } else if (const AclCreateConnectionQueueEntry* peek =
                       std::get_if<AclCreateConnectionQueueEntry>(&entry)) {
      ss << "ACL connection to " << peek->address.ToRedactedStringForLogging();
    } else {
      ss << "Unknown entry type";
    }
    return ss;
  }

  inline void log_try_dequeue_next_operation() {
    log::info(
            "Could not send next operation postponed to next iteration, stopped: {}, "
            "pending_outgoing_operations_ is_empty: "
            "{}, outgoing_entry_ has_value: {}, incoming_connecting_address_set_ is_empty: {}",
            stopped_, pending_outgoing_operations_.empty(), outgoing_entry_.has_value(),
            incoming_connecting_address_set_.empty());


    // log the contents of the pending_outgoing_operations_
    if (!pending_outgoing_operations_.empty()) {
      std::stringstream log_message;
      log_message << "Pending Outgoing Operations: ";
      for (const auto& entry : pending_outgoing_operations_) {
        log_message << log_queue_entry(entry).str() << ", ";
      }
      log::info("{}", log_message.str());
    }


    // Aggregate contents of the incoming_connecting_address_set_
    if (!incoming_connecting_address_set_.empty()) {
      std::stringstream log_message;
      log_message << "Incoming Connections from: ";
      for (const auto& address : incoming_connecting_address_set_) {
        log_message << address.ToRedactedStringForLogging() << ", ";
      }
      log::info("{}", log_message.str());
    }


    // Aggregate contents of the outgoing_entry_
    if (outgoing_entry_.has_value()) {
      log::info("Current Outgoing Entry: {}", log_queue_entry(outgoing_entry_.value()).str());
    }
  }

  void try_dequeue_next_operation() {
    if (ready_to_send_next_operation()) {
      log::info("Pending connections is not empty; so sending next connection");
      auto entry = std::move(pending_outgoing_operations_.front());
      pending_outgoing_operations_.pop_front();
      std::visit([](auto&& variant) { variant.callback(); }, entry);
      outgoing_entry_ = std::move(entry);
    }
   else {
      // log the reasons on why we're not sending the next operation
      log_try_dequeue_next_operation();
   }
  }

  template <typename T, typename U, typename V>
  bool cancel_outgoing_or_queued_connection(T matcher, U cancel_outgoing, V cancelled_queued) {
    // Check if relevant connection is currently outgoing
    if (outgoing_entry_.has_value()) {
      if (matcher(outgoing_entry_.value())) {
        cancel_outgoing();
        return true;
      }
    }
    // Otherwise, clear from the queue
    auto it = std::find_if(pending_outgoing_operations_.begin(), pending_outgoing_operations_.end(),
                           matcher);
    if (it == pending_outgoing_operations_.end()) {
      return false;
    }
    cancelled_queued(std::move(*it));
    pending_outgoing_operations_.erase(it);
    return true;
  }

  const std::string set_of_incoming_connecting_addresses() const {
    std::stringstream buffer;
    for (const auto& c : incoming_connecting_address_set_) {
      buffer << " " << c.ToRedactedStringForLogging();
    }
    return buffer.str();
  }

  std::optional<QueueEntry> outgoing_entry_;
  std::deque<QueueEntry> pending_outgoing_operations_;
  std::unordered_set<Address> incoming_connecting_address_set_;
  // Addresses whose outstanding outgoing Create Connection we cancelled on purpose to resolve a
  // page/accept collision in favor of an incoming connection. Used to avoid erasing the pending
  // incoming when the cancelled outgoing's completion arrives.
  std::unordered_set<Address> cancelled_outgoing_address_set_;
  std::unordered_set<Address> in_flight_connected_rnrs_;
  std::function<bool(Address)> is_already_connected_;
  bool stopped_ = false;

public:
  os::Handler* handler_;
};

AclScheduler::AclScheduler(os::Handler* handler) : pimpl_(std::make_unique<impl>(handler)) {
  log::verbose("module started !!");
}

AclScheduler::~AclScheduler() {
  pimpl_->Stop();
  pimpl_.reset();
  log::verbose("module stopped !!");
}

void AclScheduler::EnqueueOutgoingAclConnection(
        Address address, common::ContextualOnceCallback<void()> start_connection) {
  pimpl_->handler_->Call(&impl::EnqueueOutgoingAclConnection, common::Unretained(pimpl_.get()),
                         address, std::move(start_connection));
}

void AclScheduler::RegisterPendingIncomingConnection(Address address) {
  pimpl_->handler_->Call(&impl::RegisterPendingIncomingConnection, common::Unretained(pimpl_.get()),
                         address);
}

void AclScheduler::ReportAclConnectionCompletion(
        Address address, common::ContextualOnceCallback<void()> handle_outgoing_connection,
        common::ContextualOnceCallback<void()> handle_incoming_connection,
        common::ContextualOnceCallback<void(std::string)> handle_unknown_connection) {
  pimpl_->handler_->Call(&impl::ReportAclConnectionCompletion, common::Unretained(pimpl_.get()),
                         address, std::move(handle_outgoing_connection),
                         std::move(handle_incoming_connection),
                         std::move(handle_unknown_connection));
}

void AclScheduler::ReportOutgoingAclConnectionFailure() {
  pimpl_->handler_->Call(&impl::ReportOutgoingAclConnectionFailure,
                         common::Unretained(pimpl_.get()));
}

void AclScheduler::CancelAclConnection(
        Address address, common::ContextualOnceCallback<void()> cancel_connection,
        common::ContextualOnceCallback<void()> cancel_connection_completed) {
  pimpl_->handler_->Call(&impl::CancelAclConnection, common::Unretained(pimpl_.get()), address,
                         std::move(cancel_connection), std::move(cancel_connection_completed));
}

void AclScheduler::CancelOutgoingAclConnectionIfPending(
        Address address, common::ContextualOnceCallback<void()> cancel_connection) {
  pimpl_->handler_->Call(&impl::CancelOutgoingAclConnectionIfPending,
                         common::Unretained(pimpl_.get()), address, std::move(cancel_connection));
}

void AclScheduler::EnqueueRemoteNameRequest(
        Address address, common::ContextualOnceCallback<void()> start_request,
        common::ContextualOnceCallback<void()> cancel_request_completed) {
  pimpl_->handler_->Call(&impl::EnqueueRemoteNameRequest, common::Unretained(pimpl_.get()), address,
                         std::move(start_request), std::move(cancel_request_completed));
}

void AclScheduler::ReportRemoteNameRequestCompletion(Address address) {
  pimpl_->handler_->Call(&impl::ReportRemoteNameRequestCompletion, common::Unretained(pimpl_.get()),
                         address);
}

void AclScheduler::CancelRemoteNameRequest(Address address,
                                           common::ContextualOnceCallback<void()> cancel_request) {
  pimpl_->handler_->Call(&impl::CancelRemoteNameRequest, common::Unretained(pimpl_.get()), address,
                         std::move(cancel_request));
}

void AclScheduler::SetConnectionCheckCallback(std::function<bool(Address)> is_already_connected) {
  pimpl_->handler_->Call(&impl::SetConnectionCheckCallback, common::Unretained(pimpl_.get()),
                         std::move(is_already_connected));
}

}  // namespace acl_manager
}  // namespace hci
}  // namespace bluetooth
