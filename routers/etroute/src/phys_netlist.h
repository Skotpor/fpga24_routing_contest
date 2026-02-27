#pragma once

#include <capnp/any.h>
#include <capnp/serialize.h>
#include <kj/array.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <functional>

#include "PhysicalNetlist.capnp.h"
#include "device_index.h"
#include "device_reader.h"

class PhysNetlist {
 public:


  static constexpr std::uint32_t kInvalidId =
      std::numeric_limits<std::uint32_t>::max();

  struct ConnKey {
    std::uint32_t net_index = kInvalidId;
    std::uint32_t stub_index = kInvalidId;
  };

  // Debug helper: print basic route info for a given connection stub
  void DebugDumpConnRoute(const ConnKey& key, int max_items = 20) const;

  struct PipStep {
    std::uint32_t tile_id = kInvalidId;
    std::uint32_t pip_id = kInvalidId;
    std::uint32_t wire0_local_id = kInvalidId;
    std::uint32_t wire1_local_id = kInvalidId;
    bool forward = true;
  };

  enum class RoutingOnlyFailReason {
    NO_BOUNDARY,
    NON_LINEAR,
    STEP_DECODE_FAIL,
    ROUTING_ONLY_REJECT,
  };

  struct RoutingOnlyFailureEntry {
    ConnKey key;
    RoutingOnlyFailReason reason = RoutingOnlyFailReason::STEP_DECODE_FAIL;
  };

  struct SignalNetInfo {
    std::uint32_t net_index = kInvalidId;
    std::string name;
    std::uint32_t source_count = 0;
    std::uint32_t stub_count = 0;
    bool has_routed_pips = false;
  };

  struct StubEndpoint {
    enum class Kind {
      BelPin,
      SitePin,
      Pip,
      Unknown,
    };

    Kind kind = Kind::Unknown;
    std::uint32_t site = kInvalidId;
    std::uint32_t bel = kInvalidId;
    std::uint32_t pin = kInvalidId;
    std::uint32_t tile = kInvalidId;
    std::uint32_t wire0 = kInvalidId;
    std::uint32_t wire1 = kInvalidId;
    bool forward = true;
    bool is_fixed = false;
  };

  struct PlacementInfo {
    std::uint32_t bel = kInvalidId;
    std::uint32_t type = kInvalidId;
    std::uint32_t cell = kInvalidId;
  };

  bool Load(const std::string& phys_path);
  bool Write(const std::string& out_path) const;

  void SetDeviceContext(const DeviceReader* device_reader,
                        const DeviceIndex* device_index);

  std::size_t GetSignalNetCount() const;
  const SignalNetInfo& GetSignalNetInfo(std::size_t index) const;

  std::uint32_t GetSourceCount(std::uint32_t net_index) const;

  std::uint32_t GetStubCount(std::uint32_t net_index) const;

  // NEW: 解析某个 signal net 的 source endpoint（后续 route_engine_simple 用）
  bool GetSourceEndpoint(std::uint32_t net_index,
                         std::uint32_t source_index,
                         StubEndpoint* out) const;
  bool GetSourceEndpointCandidates(std::uint32_t net_index,
                                   std::uint32_t source_index,
                                   std::vector<StubEndpoint>* out) const;
  bool GetSourceSitePinCandidates(std::uint32_t net_index,
                                  std::uint32_t source_index,
                                  std::vector<StubEndpoint>* out) const;

  bool GetStubEndpoint(const ConnKey& key, StubEndpoint* out) const;
  bool GetStubSitePinCandidates(const ConnKey& key,
                                std::vector<StubEndpoint>* out) const;
  bool GetStubEndpointCandidates(const ConnKey& key,
                                 std::vector<StubEndpoint>* out) const;
  bool GetPlacementForSiteBel(std::uint32_t site,
                              std::uint32_t bel,
                              PlacementInfo* out) const;
  bool GetPlacementsForSite(std::uint32_t site,
                            std::vector<PlacementInfo>* out) const;

  bool SetStubEndpointPin(const ConnKey& key, const std::string& pin_name);

  bool ForEachRoutedPip(
      const std::function<void(
          std::uint32_t net_index,
          PhysicalNetlist::PhysNetlist::NetType net_type,
          const PhysicalNetlist::PhysNetlist::PhysPIP::Reader& pip)>& cb) const;



  bool SetStubRoutePips(const ConnKey& key, const std::vector<PipStep>& steps);
  bool SetStubRoutePipsRoutingOnly(const ConnKey& key,
                                   const std::vector<PipStep>& steps,
                                   RoutingOnlyFailReason* out_reason = nullptr);
  bool SetStubRoutePipsRoutingOnly(const ConnKey& key,
                                   const std::vector<PipStep>& steps,
                                   std::uint32_t source_index,
                                   RoutingOnlyFailReason* out_reason);

  void ResetRoutingOnlyFailureStats();
  void LogRoutingOnlyFailureSummary(std::size_t max_examples = 5) const;

  const std::string& GetString(std::uint32_t index) const;
  const std::string& last_error() const { return last_error_; }

 private:
  struct ResolvedPip {
    std::uint32_t tile_str = kInvalidId;
    std::uint32_t wire0_str = kInvalidId;
    std::uint32_t wire1_str = kInvalidId;
    bool forward = true;
  };

  void Reset();
  void BuildSignalNetInfo();
  void SyncStringList() const;
  std::uint32_t EnsureString(const std::string& value);
  bool DecodeStep(const PipStep& step,
                  std::uint32_t* out_tile_type_id,
                  std::uint32_t* out_wire0_local,
                  std::uint32_t* out_wire1_local,
                  std::string* error) const;
  bool ResolveStep(const PipStep& step, ResolvedPip* out, std::string* error);
  bool IsRoutingOnlyStep(const PipStep& step, std::string* error) const;
  void RecordRoutingOnlyFailure(const ConnKey& key, RoutingOnlyFailReason reason);
  static const char* RoutingOnlyReasonToString(RoutingOnlyFailReason reason);
  bool ValidateBelPinsUnderDebug() const;

  static void CopyRouteSegment(
      const PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Reader& src,
      PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Builder dst);
  void BuildPlacementIndex() const;

  capnp::AnyPointer::Builder RootAny() const;
  PhysicalNetlist::PhysNetlist::Builder NetlistBuilder() const;
  PhysicalNetlist::PhysNetlist::Reader NetlistReader() const;

  bool loaded_ = false;
  const DeviceReader* device_reader_ = nullptr;
  const DeviceIndex* device_index_ = nullptr;

  mutable std::unique_ptr<capnp::MallocMessageBuilder> message_;
  std::vector<std::string> strings_;
  std::unordered_map<std::string, std::uint32_t> string_to_index_;
  std::vector<SignalNetInfo> signal_nets_;
  std::vector<std::vector<std::uint32_t>> removed_stub_indices_;
  std::size_t original_string_count_ = 0;
  std::string last_error_;
  std::string empty_string_;
  mutable bool placement_index_built_ = false;
  mutable std::unordered_map<std::uint32_t, std::vector<PlacementInfo>> placements_by_site_;
  mutable std::unordered_map<std::uint64_t, PlacementInfo> placements_by_site_bel_;

  struct RoutingOnlyFailureStats {
    std::uint64_t no_boundary = 0;
    std::uint64_t non_linear = 0;
    std::uint64_t step_decode_fail = 0;
    std::uint64_t routing_only_reject = 0;
  };

  RoutingOnlyFailureStats routing_only_stats_;
  std::vector<RoutingOnlyFailureEntry> routing_only_examples_;
  std::size_t routing_only_reject_debug_printed_ = 0;
  std::size_t routing_only_no_boundary_debug_printed_ = 0;
};
