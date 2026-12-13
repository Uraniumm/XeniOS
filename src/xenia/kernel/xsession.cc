/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xsession.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <span>
#include <tuple>
#include <unordered_map>

#include "xenia/base/logging.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/util/game_info_database.h"
#include "xenia/kernel/xam/live_friends.h"
#include "xenia/kernel/xam/user_profile.h"
#include "xenia/kernel/xam/user_tracker.h"
#include "xenia/emulator.h"
#include "xenia/kernel/util/game_info_database.h"
#include "xenia/kernel/xam/user_property.h"
#include "xenia/kernel/xam/xam_live_sessions.h"
#include "xenia/kernel/xam/xam_live_stats.h"
#include "xenia/kernel/xam/xam_live_social.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xam/xam_xnet.h"
#include "xenia/net/live_directory.h"
#include "xenia/net/xnet.h"

namespace xe {
namespace kernel {

namespace {

constexpr uint32_t kContextGameType = 0x800A;
constexpr uint32_t kContextPresence = 0x8001;
constexpr uint32_t kContextGameMode = 0x800B;
constexpr uint32_t kGameTypeRanked = 0;

// The join and invite flags, which XSessionModify may change.
constexpr uint32_t kModifiableFlags =
    SessionFlags::INVITES_DISABLED | SessionFlags::JOIN_VIA_PRESENCE_DISABLED |
    SessionFlags::JOIN_IN_PROGRESS_DISABLED |
    SessionFlags::JOIN_VIA_PRESENCE_FRIENDS_ONLY;

constexpr uint32_t kMemberPrivateSlot = 1;

struct XSESSION_LOCAL_DETAILS {
  xe::be<uint32_t> user_index_host;
  xe::be<uint32_t> game_type;
  xe::be<uint32_t> game_mode;
  xe::be<uint32_t> flags;
  xe::be<uint32_t> max_public_slots;
  xe::be<uint32_t> max_private_slots;
  xe::be<uint32_t> available_public_slots;
  xe::be<uint32_t> available_private_slots;
  xe::be<uint32_t> actual_member_count;
  xe::be<uint32_t> returned_member_count;
  xe::be<uint32_t> state;
  xe::be<uint32_t> padding;
  xe::be<uint64_t> nonce;
  XSESSION_INFO session_info;
  net::KeyId arbitration_id;
  xe::be<uint32_t> members_ptr;
};
static_assert_size(XSESSION_LOCAL_DETAILS, 0x80);

struct XSESSION_MEMBER {
  xe::be<uint64_t> online_xuid;
  xe::be<uint32_t> user_index;
  xe::be<uint32_t> flags;
};
static_assert_size(XSESSION_MEMBER, 0x10);

}  // namespace

namespace {

// Each session's remote members, for SessionRemotePlayers.
struct RemotePlayers {
  std::mutex mutex;
  std::unordered_map<const XSession*, std::vector<uint64_t>> by_session;
  std::function<void()> changed;
};

RemotePlayers& Remote() {
  static RemotePlayers remote;
  return remote;
}

// |xuids| empty forgets the session.
void SetRemotePlayers(const XSession* session, std::vector<uint64_t> xuids) {
  std::function<void()> changed;
  {
    auto& remote = Remote();
    std::lock_guard lock(remote.mutex);
    auto it = remote.by_session.find(session);
    if (xuids.empty()) {
      if (it == remote.by_session.end()) {
        return;
      }
      remote.by_session.erase(it);
    } else if (it != remote.by_session.end() && it->second == xuids) {
      return;
    } else {
      remote.by_session[session] = std::move(xuids);
    }
    changed = remote.changed;
  }
  if (changed) {
    changed();
  }
}

// Live sessions open now: those with presence.
std::atomic<uint32_t> presence_sessions{0};

}  // namespace

uint32_t LivePresenceSessionsOpen() { return presence_sessions.load(); }

void XSession::CountPresence(bool open) {
  if (open == presence_counted_) {
    return;
  }
  presence_counted_ = open;
  const uint32_t before =
      open ? presence_sessions.fetch_add(1) : presence_sessions.fetch_sub(1);
  // Without one, a title playing System Link is in a System Link game.
  if (before == (open ? 0u : 1u)) {
    xam::LiveSystemLinkChanged();
  }
}

std::vector<uint64_t> SessionRemotePlayers() {
  auto& remote = Remote();
  std::lock_guard lock(remote.mutex);
  std::vector<uint64_t> result;
  for (const auto& [session, xuids] : remote.by_session) {
    for (uint64_t xuid : xuids) {
      if (std::ranges::find(result, xuid) == result.end()) {
        result.push_back(xuid);
      }
    }
  }
  return result;
}

void SetSessionRemotePlayersListener(std::function<void()> changed) {
  auto& remote = Remote();
  std::lock_guard lock(remote.mutex);
  remote.changed = std::move(changed);
}

XSession::XSession(KernelState* kernel_state)
    : XObject(kernel_state, kObjectType) {}

void XSession::PublishRemotePlayersLocked() {
  std::vector<uint64_t> xuids;
  if (state_ != kDeleted) {
    for (const Member& member : members_) {
      if (member.user_index == XUserIndexNone && member.xuid) {
        xuids.push_back(member.xuid);
      }
    }
  }
  SetRemotePlayers(this, std::move(xuids));
}

X_STATUS XSession::Initialize() {
  // ObDereferenceObject finds the object by the handle CreateNative stashes.
  if (!CreateNative(sizeof(X_DISPATCH_HEADER))) {
    return X_STATUS_NO_MEMORY;
  }
  return X_STATUS_SUCCESS;
}

object_ref<XSession> XSession::FromGuest(KernelState* kernel_state,
                                         uint32_t guest_ptr) {
  if (!guest_ptr) {
    return nullptr;
  }
  auto header =
      kernel_state->memory()->TranslateVirtual<X_DISPATCH_HEADER*>(guest_ptr);
  if (header->wait_list.flink_ptr != kXObjSignature) {
    return nullptr;
  }
  auto session = kernel_state->object_table()->LookupObject<XSession>(
      header->wait_list.blink_ptr);
  // The handle may have been recycled for another object.
  if (!session || session->guest_object() != guest_ptr) {
    return nullptr;
  }
  return session;
}

X_RESULT XSession::Create(uint32_t flags, uint32_t user_index,
                          uint32_t max_public_slots, uint32_t max_private_slots,
                          uint32_t session_info_ptr, uint32_t nonce_ptr) {
  {
    std::lock_guard lock(mutex_);
    user_index_ = user_index;  // CreatorContext reads it.
  }
  // Flag combinations XAM refuses (from the Netplay fork).
  if ((flags & SessionFlags::JOIN_VIA_PRESENCE_DISABLED) &&
      (flags & SessionFlags::JOIN_VIA_PRESENCE_FRIENDS_ONLY)) {
    return X_ERROR_INVALID_PARAMETER;
  }
  if ((flags & SessionFlags::ARBITRATION) &&
      !(flags & (SessionFlags::STATS | SessionFlags::PEER_NETWORK))) {
    return X_ERROR_INVALID_PARAMETER;
  }
  if (CreatorContext(kContextGameType) == kGameTypeRanked &&
      !(flags & SessionFlags::ARBITRATION)) {
    return 0x80155205;  // X_ONLINE_E_SESSION_REQUIRES_ARBITRATION
  }
  {
    std::lock_guard lock(mutex_);
    flags_ = flags;
    user_index_ = user_index;
    max_public_slots_ = max_public_slots;
    max_private_slots_ = max_private_slots;
    game_type_ = CreatorContext(kContextGameType);
    if (flags & SessionFlags::HOST) {
      net::Random(
          std::span(reinterpret_cast<uint8_t*>(&nonce_), sizeof(nonce_)));
      if (nonce_ptr) {
        xe::store_and_swap<uint64_t>(memory()->TranslateVirtual(nonce_ptr),
                                     nonce_);
      }
    }
  }
  CountPresence(flags & SessionFlags::PRESENCE);
  if (!session_info_ptr) {
    return X_ERROR_SUCCESS;
  }

  auto info = memory()->TranslateVirtual<XSESSION_INFO*>(session_info_ptr);
  const bool peer_network = flags & SessionFlags::PEER_NETWORK;
  const bool host = flags & SessionFlags::HOST;
  // The host of a presence or matchmaking session gets an online key.
  const bool live_host =
      host && (flags & (SessionFlags::PRESENCE | SessionFlags::MATCHMAKING));
  auto xnet = peer_network || live_host ? xam::GetXNet(kernel_state_) : nullptr;
  if (host) {
    if (live_host) {
      net::XNet::CreateOnlineKey(info->session_id, info->key_exchange_key);
    } else {
      net::XNet::CreateSystemLinkKey(
          info->session_id, info->key_exchange_key,
          xnet ? xnet->cross_platform()
               : xam::CrossPlatformSystemLink(kernel_state_));
    }
    // The address XNetGetTitleXnAddr gives.
    info->host_address = {};
    if (xnet) {
      info->host_address =
          xnet->online() ? xnet->online_identity() : xnet->identity();
    }
  } else if (!peer_network) {
    *info = {};
  }
  {
    std::lock_guard lock(mutex_);
    info_ = *info;
    has_info_ = true;
    PublishLocked();
  }
  // Only a peer network session registers its key.
  if (xnet && peer_network) {
    // The title may have registered the key itself.
    const uint32_t error =
        xnet->RegisterKey(info->session_id, info->key_exchange_key);
    if (error && error != net::kWsaAlready) {
      XELOGW("XSession: XNet refused the session key, error {}", error);
      return 0x8015520D;
    }
    xnet_ = xnet;
    registered_key_ = info->session_id;
  }
  if (live_host) {
    auto directory = xam::GetLiveDirectory(kernel_state_);
    std::lock_guard lock(mutex_);
    directory_ = directory;
    listed_ = true;
    UpdateListing();
  }
  system_link_ = link;
  registered_key_ = info->session_id;
  if (!error) {
    key_counted_ = true;
    xam::SystemLinkKeyRegistered(true);
  }
  return X_ERROR_SUCCESS;
}

XSession::~XSession() {
  CountPresence(false);
  if (key_counted_) {
    xam::SystemLinkKeyRegistered(false);
  }
  SetRemotePlayers(this, {});
  if (published_) {
    xam::WithdrawLiveSession(info_.session_id);
  }
  if (in_presence_) {
    xam::LiveSetPresence(user_index_, kernel_state_->title_id(), 0,
                         std::nullopt);
  }
}

X_RESULT XSession::DeleteSession() {
  // Stats a title wrote and didn't flush or end go now.
  FlushStats();
  {
    std::lock_guard lock(mutex_);
    state_ = kDeleted;
    PublishLocked();
    PublishRemotePlayersLocked();
  }
  if (registered_key_) {
    if (auto xnet = xnet_.lock()) {
      xnet->UnregisterKey(*registered_key_);
    }
    registered_key_.reset();
  }
  if (key_counted_) {
    key_counted_ = false;
    xam::SystemLinkKeyRegistered(false);
  }
  CountPresence(false);
  return X_ERROR_SUCCESS;
}

void XSession::Join(uint32_t count, uint32_t xuids_ptr,
                    uint32_t user_indices_ptr, uint32_t private_slots_ptr) {
  auto* xam = kernel_state_->xam_state();
  std::lock_guard lock(mutex_);
  for (uint32_t i = 0; i < count; ++i) {
    Member member;
    if (user_indices_ptr) {
      const uint32_t user_index = xe::load_and_swap<uint32_t>(
          memory()->TranslateVirtual(user_indices_ptr + i * 4));
      const auto* profile = xam->GetUserProfile(user_index);
      if (!profile) {
        continue;
      }
      member.xuid = profile->GetLogonXUID();
      member.user_index = user_index;
    } else if (xuids_ptr) {
      member.xuid = xe::load_and_swap<uint64_t>(
          memory()->TranslateVirtual(xuids_ptr + i * 8));
      // A signed-in user's XUID joins them as a local member.
      const uint8_t local =
          xam->profile_manager()->GetUserIndexAssignedToProfile(member.xuid);
      member.user_index = local < XUserMaxUserCount ? local : XUserIndexNone;
    } else {
      return;
    }
    // A private slot request takes a public slot once none are left.
    if (private_slots_ptr && UsedSlots().second < max_private_slots_) {
      member.private_slot =
          xe::load_and_swap<uint32_t>(
              memory()->TranslateVirtual(private_slots_ptr + i * 4)) != 0;
    }
    if (std::ranges::none_of(members_, [&](const Member& joined) {
          return joined.xuid == member.xuid;
        })) {
      members_.push_back(member);
    }
  }
  XELOGI("XSession: {} member(s) after a join", members_.size());
  PublishSlotsLocked();
  PublishRemotePlayersLocked();
}

void XSession::Leave(uint32_t count, uint32_t xuids_ptr,
                     uint32_t user_indices_ptr) {
  std::lock_guard lock(mutex_);
  for (uint32_t i = 0; i < count; ++i) {
    if (user_indices_ptr) {
      const uint32_t user_index = xe::load_and_swap<uint32_t>(
          memory()->TranslateVirtual(user_indices_ptr + i * 4));
      std::erase_if(members_, [&](const Member& member) {
        return member.user_index == user_index;
      });
    } else if (xuids_ptr) {
      const uint64_t xuid = xe::load_and_swap<uint64_t>(
          memory()->TranslateVirtual(xuids_ptr + i * 8));
      std::erase_if(members_,
                    [&](const Member& member) { return member.xuid == xuid; });
    }
  }
  PublishSlotsLocked();
  PublishRemotePlayersLocked();
}

void XSession::Start() {
  std::lock_guard lock(mutex_);
  if (state_ >= kInGame) {
    return;
  }
  if (flags_ & SessionFlags::STATS) {
    game_mode_ = CreatorContext(kContextGameMode);
  }
  state_ = kInGame;
  PublishLocked();
}

void XSession::End() {
  {
    std::lock_guard lock(mutex_);
    if (state_ == kInGame) {
      state_ = kLobby;
    }
    PublishLocked();
  }
  // XSessionEnd sends the stats the game wrote, as Live did.
  FlushStats();
}

X_RESULT XSession::WriteStats(uint64_t xuid, uint32_t num_views,
                              uint32_t views_ptr) {
  std::lock_guard lock(mutex_);
  if (!(flags_ & SessionFlags::STATS)) {
    XELOGW("XSessionWriteStats: the session has no stats (flags {:08X})",
           flags_);
    return X_ERROR_FUNCTION_FAILED;
  }
  if (state_ != kInGame) {
    XELOGW("XSessionWriteStats: outside a game (state {})",
           static_cast<uint32_t>(state_));
    return X_ERROR_FUNCTION_FAILED;
  }
  if (!num_views) {
    return X_ERROR_SUCCESS;
  }
  if (!xuid || !views_ptr) {
    // XUID 0 overrides the TrueSkill system's parameters; nothing keeps them.
    XELOGI("XSessionWriteStats: no XUID, ignored");
    return X_ERROR_SUCCESS;
  }
  const bool arbitrated = flags_ & SessionFlags::ARBITRATION;
  auto* db = kernel_state_->emulator()
                 ? kernel_state_->emulator()->game_info_database()
                 : nullptr;
  constexpr uint32_t kMaxViews = 64;
  constexpr uint32_t kMaxProperties = 64;
  struct ViewProperties {
    xe::be<uint32_t> view_id;
    xe::be<uint32_t> properties_count;
    xe::be<uint32_t> properties_ptr;
  };
  static_assert_size(ViewProperties, 0xC);
  const auto* views = memory()->TranslateVirtual<const ViewProperties*>(
      views_ptr);
  // Every view is checked before any is kept.
  for (uint32_t i = 0; i < std::min(num_views, kMaxViews); ++i) {
    const uint32_t view_id = views[i].view_id;
    if (xam::IsTrueSkillView(view_id)) {
      // Live assumed these arbitrated.
      if (!arbitrated && !(db && db->GetStatsView(view_id))) {
        return 0x80155205;  // X_ONLINE_E_SESSION_REQUIRES_ARBITRATION
      }
      continue;
    }
    const auto spa = db ? db->GetStatsView(view_id) : std::nullopt;
    if (!spa) {
      XELOGW("XSessionWriteStats: view {:08X} isn't in the title's SPA",
             view_id);
      return 0x80159002;  // X_ONLINE_E_STAT_INVALID_TITLE_OR_LEADERBOARD
    }
    if (spa->view.arbitrated && !arbitrated) {
      return 0x80155205;  // X_ONLINE_E_SESSION_REQUIRES_ARBITRATION
    }
  }
  uint32_t kept = 0;
  for (uint32_t i = 0; i < std::min(num_views, kMaxViews); ++i) {
    auto& view = stats_[xuid][views[i].view_id];
    const uint32_t count =
        std::min<uint32_t>(views[i].properties_count, kMaxProperties);
    if (!count || !views[i].properties_ptr) {
      continue;
    }
    const auto* properties =
        memory()->TranslateVirtual<const xam::XUSER_PROPERTY*>(
            views[i].properties_ptr);
    for (uint32_t p = 0; p < count; ++p) {
      if (auto value = xam::StatsValueFromGuest(properties[p].data)) {
        view[properties[p].property_id] = *value;
        ++kept;
      }
    }
  }
  XELOGI("XSessionWriteStats({:016X}, {} view(s)): {} value(s) kept", xuid,
         num_views, kept);
  return X_ERROR_SUCCESS;
}

X_RESULT XSession::FlushStats() {
  xam::StatsCache stats;
  {
    std::lock_guard lock(mutex_);
    stats.swap(stats_);
  }
  xam::FlushLiveStats(kernel_state_, stats);
  return X_ERROR_SUCCESS;
}

X_RESULT XSession::MigrateHost(uint32_t user_index, uint32_t info_ptr) {
  if (!info_ptr) {
    return X_E_INVALIDARG;
  }
  auto* info = memory()->TranslateVirtual<XSESSION_INFO*>(info_ptr);
  // Got first, as they can start XNet.
  auto xnet = xam::GetXNet(kernel_state_);
  auto directory = xam::GetLiveDirectory(kernel_state_);
  XSESSION_INFO old_info, new_info;
  {
    std::lock_guard lock(mutex_);
    if (state_ == kDeleted || info_.session_id == net::KeyId{} ||
        !(flags_ & (SessionFlags::PRESENCE | SessionFlags::MATCHMAKING)) ||
        !(flags_ & SessionFlags::PEER_NETWORK)) {
      return 0x80155206;  // X_ONLINE_E_SESSION_WRONG_STATE
    }
    const bool was_host = flags_ & SessionFlags::HOST;
    const bool host = user_index <= XUserMaxUserCount;
    if (host) {
      const auto* profile =
          kernel_state_->xam_state()->GetUserProfile(user_index);
      if (!profile) {
        return X_E_INVALIDARG;
      }
      if (!profile->IsLiveEnabled()) {
        return 0x80155209;  // X_ONLINE_E_SESSION_NOT_LOGGED_ON
      }
      if (was_host && user_index_ == user_index) {
        return X_ERROR_SUCCESS;
      }
    }
    if (was_host) {
      Withdraw();
    }
    old_info = info_;
    if (host) {
      // A new session for this console to host.
      net::XNet::CreateOnlineKey(info_.session_id, info_.key_exchange_key);
      info_.host_address = {};
      if (xnet) {
        info_.host_address =
            xnet->online() ? xnet->online_identity() : xnet->identity();
      }
      flags_ |= SessionFlags::HOST;
      user_index_ = user_index;
      *info = info_;
    } else {
      info_ = *info;
      flags_ &= ~SessionFlags::HOST;
    }
    new_info = info_;
    if (host &&
        (flags_ & (SessionFlags::PRESENCE | SessionFlags::MATCHMAKING))) {
      directory_ = directory;
      listed_ = true;
      UpdateListing();
    }
    UpdatePresence();
  }
  // Outside the lock, which XNet's callbacks can wait on.
  if (xnet &&
      xnet->ReplaceKey(old_info.session_id, new_info.session_id,
                       new_info.key_exchange_key) == 0 &&
      registered_key_ == old_info.session_id) {
    registered_key_ = new_info.session_id;
    xnet_ = xnet;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT XSession::WriteStats(uint64_t xuid) {
  std::lock_guard lock(mutex_);
  if (!(flags_ & SessionFlags::STATS)) {
    return 0x80155204;  // X_ONLINE_E_SESSION_INVALID_FLAGS
  }
  if (state_ != kInGame) {
    return 0x80155206;  // X_ONLINE_E_SESSION_WRONG_STATE
  }
  // A member by either of their XUIDs.
  auto* xam = kernel_state_->xam_state();
  if (xuid && std::ranges::none_of(members_, [&](const Member& member) {
        const auto* profile = member.user_index < XUserMaxUserCount
                                  ? xam->GetUserProfile(member.user_index)
                                  : nullptr;
        return member.xuid == xuid || (profile && profile->xuid() == xuid);
      })) {
    return 0x80159003;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT XSession::FlushStats() {
  std::lock_guard lock(mutex_);
  if (state_ != kInGame) {
    return 0x80155206;  // X_ONLINE_E_SESSION_WRONG_STATE
  }
  return X_ERROR_SUCCESS;
}

X_RESULT XSession::Modify(uint32_t flags, uint32_t max_public_slots,
                          uint32_t max_private_slots) {
  std::lock_guard lock(mutex_);
  uint32_t changed = flags ^ flags_;
  if (changed & ~(kModifiableFlags | SessionFlags::ARBITRATION)) {
    return 0x80155204;  // X_ONLINE_E_SESSION_INVALID_FLAGS
  }
  if (state_ == kDeleted) {
    return 0x80155206;  // X_ONLINE_E_SESSION_WRONG_STATE
  }
  // Only an unranked session may change these, arbitration only in the lobby.
  const bool ranked =
      game_type_ == kGameTypeRanked && (flags_ & SessionFlags::ARBITRATION);
  if (!ranked) {
    changed &= ~kModifiableFlags;
    if (state_ == kLobby) {
      changed &= ~uint32_t(SessionFlags::ARBITRATION);
    }
  }
  if (changed) {
    return 0x80155204;  // X_ONLINE_E_SESSION_INVALID_FLAGS
  }
  flags_ = flags;

  const auto [used_public, used_private] = UsedSlots();
  if (max_public_slots < used_public || max_private_slots < used_private) {
    UpdateListing();
    UpdatePresence();
    return 0x80155202;  // X_ONLINE_E_SESSION_FULL
  }
  max_public_slots_ = max_public_slots;
  max_private_slots_ = max_private_slots;
  PublishLocked();
  return X_ERROR_SUCCESS;
}

X_RESULT XSession::GetDetails(uint32_t size_ptr, uint32_t details_ptr) {
  if (!size_ptr || !details_ptr) {
    return X_E_INVALIDARG;
  }
  const uint32_t size =
      xe::load_and_swap<uint32_t>(memory()->TranslateVirtual(size_ptr));
  if (size < sizeof(XSESSION_LOCAL_DETAILS)) {
    return X_E_INVALIDARG;
  }

  std::lock_guard lock(mutex_);
  auto* details =
      memory()->TranslateVirtual<XSESSION_LOCAL_DETAILS*>(details_ptr);
  details->user_index_host =
      flags_ & SessionFlags::HOST ? user_index_ : XUserIndexNone;
  details->game_type = game_type_;
  // The mode follows the creator's context while the session is in the lobby.
  if (state_ == kLobby) {
    game_mode_ = CreatorContext(kContextGameMode);
  }
  details->game_mode = game_mode_;
  details->flags = flags_;
  details->max_public_slots = max_public_slots_;
  details->max_private_slots = max_private_slots_;

  // Only a matchmaking session reports free slots.
  const auto [available_public, available_private] =
      flags_ & SessionFlags::MATCHMAKING ? OpenSlots()
                                         : std::pair<uint32_t, uint32_t>{};
  details->available_public_slots = available_public;
  details->available_private_slots = available_private;
  details->state = state_;
  details->nonce = nonce_;
  details->session_info = info_;
  details->arbitration_id = arbitration_id_;

  // Members follow the details and those that don't fit are only counted.
  const uint32_t members_ptr =
      details_ptr + uint32_t(sizeof(XSESSION_LOCAL_DETAILS));
  const uint32_t room = uint32_t((size - sizeof(XSESSION_LOCAL_DETAILS)) /
                                 sizeof(XSESSION_MEMBER));
  auto* members = memory()->TranslateVirtual<XSESSION_MEMBER*>(members_ptr);
  uint32_t returned = 0;
  for (const auto& member : members_) {
    if (returned == room) {
      break;
    }
    members[returned].online_xuid = member.xuid;
    members[returned].user_index = member.user_index;
    members[returned].flags = member.private_slot ? kMemberPrivateSlot : 0;
    ++returned;
  }
  details->actual_member_count = uint32_t(members_.size());
  details->returned_member_count = returned;
  details->members_ptr = members_ptr;
  return X_E_SUCCESS;
}

std::pair<uint32_t, uint32_t> XSession::UsedSlots() const {
  const auto used_private = uint32_t(std::ranges::count_if(
      members_, [](const Member& member) { return member.private_slot; }));
  return {uint32_t(members_.size()) - used_private, used_private};
}

X_RESULT XSession::RegisterArbitration(uint32_t results_size,
                                       uint32_t results_ptr) {
  net::KeyId session_id;
  xam::ArbitrationRegistrant self;
  std::vector<uint64_t> members;
  {
    std::lock_guard lock(mutex_);
    if (state_ != kLobby && state_ != kRegistration) {
      return 0x80155206;  // X_ONLINE_E_SESSION_WRONG_STATE
    }
    session_id = info_.session_id;
    // Titles add their own players by XUID too, so a player is local when a
    // profile signed in here has that XUID.
    auto* xam = kernel_state_->xam_state();
    auto local = [xam](uint64_t xuid) {
      for (uint32_t i = 0; i < XUserMaxUserCount; ++i) {
        const auto* profile = xam->GetUserProfile(i);
        if (profile && (profile->GetLogonXUID() == xuid ||
                        profile->xuid() == xuid)) {
          return true;
        }
      }
      return false;
    };
    for (const auto& member : members_) {
      members.push_back(member.xuid);
      if (member.user_index != XUserIndexNone || local(member.xuid)) {
        self.xuids.push_back(member.xuid);
      }
    }
    state_ = kRegistration;
  }
  if (auto link = xam::GetSystemLink(kernel_state_)) {
    self.machine_id = net::SystemLink::MachineId(link->identity());
  }
  // Live answered once every machine had registered or the registration
  // window closed. 5 s covers machines that register together; see the TODO
  // in xam_live_sessions.cc for one that comes later.
  const auto registrants =
      xam::RegisterArbitration(kernel_state_, session_id, self, members, 5000);

  // XSESSION_REGISTRATION_RESULTS, the XSESSION_REGISTRANTs, then their XUIDs.
  constexpr uint32_t kRegistrantSize = 0x18;
  uint32_t needed = 8 + uint32_t(registrants.size()) * kRegistrantSize;
  for (const auto& registrant : registrants) {
    needed += uint32_t(registrant.xuids.size()) * 8;
  }
  if (!results_ptr || results_size < needed) {
    return X_E_INSUFFICIENT_BUFFER;
  }
  auto* results = memory()->TranslateVirtual<uint8_t*>(results_ptr);
  std::memset(results, 0, needed);
  xe::store_and_swap<uint32_t>(results, uint32_t(registrants.size()));
  xe::store_and_swap<uint32_t>(results + 4, results_ptr + 8);
  uint32_t xuids_ptr =
      results_ptr + 8 + uint32_t(registrants.size()) * kRegistrantSize;
  for (size_t i = 0; i < registrants.size(); ++i) {
    auto* registrant = results + 8 + i * kRegistrantSize;
    xe::store_and_swap<uint64_t>(registrant, registrants[i].machine_id);
    xe::store_and_swap<uint32_t>(registrant + 8, 1);  // Trustworthiness.
    xe::store_and_swap<uint32_t>(registrant + 0xC,
                                 uint32_t(registrants[i].xuids.size()));
    xe::store_and_swap<uint32_t>(registrant + 0x10, xuids_ptr);
    for (const uint64_t xuid : registrants[i].xuids) {
      xe::store_and_swap<uint64_t>(memory()->TranslateVirtual(xuids_ptr), xuid);
      xuids_ptr += 8;
    }
  }
  std::lock_guard lock(mutex_);
  arbitration_id_ = session_id;
  return X_E_SUCCESS;
}

void XSession::UpdatePresenceLocked() {
  if (user_index_ >= XUserMaxUserCount ||
      (!(flags_ & SessionFlags::PRESENCE) && !in_presence_)) {
    return;
  }
  const bool joinable =
      has_info_ && state_ != kDeleted && (flags_ & SessionFlags::PRESENCE) &&
      (flags_ & SessionFlags::PEER_NETWORK) &&
      !(flags_ & SessionFlags::JOIN_VIA_PRESENCE_DISABLED) &&
      !(state_ >= kInGame && (flags_ & SessionFlags::JOIN_IN_PROGRESS_DISABLED));
  std::optional<net::live::Joinable> presence;
  if (joinable) {
    presence.emplace();
    for (const uint8_t byte : info_.session_id) {
      presence->session_id += fmt::format("{:02x}", byte);
    }
    const auto* info = reinterpret_cast<const uint8_t*>(&info_);
    presence->info.assign(info, info + sizeof(info_));
  }
  if (!presence && !in_presence_) {
    return;
  }
  xam::LiveSetPresence(user_index_, kernel_state_->title_id(),
                       CreatorContext(kContextPresence), std::move(presence));
  in_presence_ = joinable;
}

// A join or leave changes the slots only: a session already in the lobby's
// directory gets just that, anything else is published whole.
void XSession::PublishSlotsLocked() {
  const auto [used_public, used_private] = UsedSlots();
  if (published_ &&
      xam::UpdateLiveSession(info_.session_id, used_public, used_private)) {
    return;
  }
  PublishLocked();
}

void XSession::PublishLocked() {
  UpdatePresenceLocked();
  const bool joinable =
      state_ != kDeleted &&
      !(state_ >= kInGame && (flags_ & SessionFlags::JOIN_IN_PROGRESS_DISABLED));
  if (!has_info_ || !(flags_ & SessionFlags::HOST) ||
      !(flags_ & SessionFlags::MATCHMAKING) || !joinable) {
    if (published_) {
      xam::WithdrawLiveSession(info_.session_id);
      published_ = false;
    }
    return;
  }
  auto* xam = kernel_state_->xam_state();
  const auto* profile = xam->GetUserProfile(user_index_);
  if (!profile) {
    return;
  }
  xam::LiveSessionAdvert advert;
  advert.info = info_;
  advert.flags = flags_;
  advert.max_public_slots = max_public_slots_;
  advert.max_private_slots = max_private_slots_;
  std::tie(advert.used_public_slots, advert.used_private_slots) = UsedSlots();
  advert.host_xuid = profile->xuid();
  advert.in_game = state_ >= kInGame;
  auto* tracker = xam->user_tracker();
  for (const auto key : tracker->GetUserContextIds(profile->xuid())) {
    if (const auto value = tracker->GetUserContext(profile->xuid(), key.value)) {
      advert.contexts.push_back({key.value, *value});
    }
  }
  for (const auto key : tracker->GetUserPropertyIds(profile->xuid())) {
    switch (static_cast<xam::X_USER_DATA_TYPE>(key.type)) {
      case xam::X_USER_DATA_TYPE::INT32:
      case xam::X_USER_DATA_TYPE::INT64:
      case xam::X_USER_DATA_TYPE::DOUBLE:
      case xam::X_USER_DATA_TYPE::FLOAT:
      case xam::X_USER_DATA_TYPE::DATETIME:
        break;
      default:
        continue;  // Strings and blobs would need guest memory.
    }
    xam::XUSER_PROPERTY property{};
    property.property_id = key.value;
    uint32_t size = 0;
    if (tracker->GetProperty(profile->xuid(), &size, &property) ==
        X_E_SUCCESS) {
      xam::LiveSessionAdvert::Property entry{key.value, {}};
      std::memcpy(entry.data.data(), &property.data, entry.data.size());
      advert.properties.push_back(entry);
    }
  }
  xam::AdvertiseLiveSession(kernel_state_, advert);
  published_ = true;
}

uint32_t XSession::CreatorContext(uint32_t id) const {
  auto* xam = kernel_state_->xam_state();
  const auto* profile = xam->GetUserProfile(user_index_);
  if (!profile) {
    return 0;
  }
  return xam->user_tracker()->GetUserContext(profile->xuid(), id).value_or(0);
}

}  // namespace kernel
}  // namespace xe
