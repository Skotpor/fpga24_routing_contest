#pragma once

#include <cstdint>
#include <limits>

constexpr std::uint32_t kInvalidNodeId =
    std::numeric_limits<std::uint32_t>::max();

enum class LocalType {
  NONE,
  EAST,
  WEST,
  BOTH,
  RESERVED,
};

enum class RwRouteNodeType {
  EXCLUSIVE_SOURCE,
  EXCLUSIVE_SINK_BOTH,
  EXCLUSIVE_SINK_EAST,
  EXCLUSIVE_SINK_WEST,
  SUPER_LONG_LINE,
  LAGUNA_PINFEED,
  NON_LOCAL,
  LOCAL_BOTH,
  LOCAL_EAST,
  LOCAL_WEST,
  LOCAL_RESERVED,
  INACCESSIBLE,
};

inline bool RwIsAnyExclusiveSink(RwRouteNodeType type) {
  return type == RwRouteNodeType::EXCLUSIVE_SINK_BOTH ||
         type == RwRouteNodeType::EXCLUSIVE_SINK_EAST ||
         type == RwRouteNodeType::EXCLUSIVE_SINK_WEST;
}

inline bool RwIsAnyLocal(RwRouteNodeType type) {
  return type == RwRouteNodeType::LOCAL_BOTH ||
         type == RwRouteNodeType::LOCAL_EAST ||
         type == RwRouteNodeType::LOCAL_WEST ||
         type == RwRouteNodeType::LOCAL_RESERVED;
}

enum class RwRouteIntentKind {
  UNKNOWN,
  NODE_LOCAL,
  NODE_PINFEED,
  NODE_PINBOUNCE,
  NODE_INODE,
  NODE_IMUX,
  NODE_CLE_CNODE,
  NODE_CLE_BNODE,
  NODE_INTF_BNODE,
  NODE_INTF_CNODE,
  NODE_CLE_CTRL,
  NODE_INTF_CTRL,
  NODE_LAGUNA_OUTPUT,
  NODE_LAGUNA_DATA,
  INTENT_DEFAULT,
  NODE_OUTPUT,
  NODE_CLE_OUTPUT,
  NODE_VLONG,
  NODE_HLONG,
  NODE_HQUAD,
  NODE_VQUAD,
  NODE_SINGLE,
  NODE_DOUBLE,
  NODE_HSINGLE,
  NODE_VSINGLE,
  NODE_HDOUBLE,
  NODE_VDOUBLE,
  NODE_HLONG6,
  NODE_HLONG10,
  NODE_VLONG7,
  NODE_VLONG12,
  NODE_SDQNODE,
  NODE_INTF2,
  NODE_INTF4,
  NODE_INT_INTERFACE,
  NODE_OPTDELAY,
  NODE_OPTDELAY_MUX,
  NODE_DEDICATED,
  NODE_GLOBAL_VDISTR,
  NODE_GLOBAL_HROUTE,
  NODE_GLOBAL_HDISTR,
  NODE_GLOBAL_VROUTE,
  NODE_GLOBAL_LEAF,
  NODE_GLOBAL_BUFG,
};

struct RwRouteNodeInfo {
  RwRouteNodeType type = RwRouteNodeType::NON_LOCAL;
  RwRouteIntentKind intent = RwRouteIntentKind::UNKNOWN;
  std::int16_t end_x = 0;
  std::int16_t end_y = 0;
  std::int16_t begin_x = 0;
  std::int16_t begin_y = 0;
  std::int16_t length = 0;
  float base_cost = 0.4f;
  float delay = 0.0f;
  std::int16_t intent_code = -1;
  LocalType local_type = LocalType::NONE;
  std::uint32_t base_tile_id = kInvalidNodeId;
  std::uint32_t base_tile_type_id = kInvalidNodeId;
};
