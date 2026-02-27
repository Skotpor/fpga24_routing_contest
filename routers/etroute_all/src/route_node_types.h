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

// Map Java IntentCode.ordinal() (stored in rwgraph binary) to C++ RwRouteIntentKind.
// Java's IntentCode enum has a completely different numbering from our C++ enum.
// Without this mapping, static_cast<RwRouteIntentKind>(node.intent) gives wrong values.
inline RwRouteIntentKind JavaIntentToRwRouteIntentKind(int java_ordinal) {
  // Java IntentCode ordinals (from RapidWright IntentCode.java)
  switch (java_ordinal) {
    // UltraScale / UltraScale+
    case  0: return RwRouteIntentKind::INTENT_DEFAULT;
    case  1: return RwRouteIntentKind::NODE_OUTPUT;
    case  2: return RwRouteIntentKind::NODE_DEDICATED;
    case  3: return RwRouteIntentKind::NODE_GLOBAL_VDISTR;
    case  4: return RwRouteIntentKind::NODE_GLOBAL_HROUTE;
    case  5: return RwRouteIntentKind::NODE_GLOBAL_HDISTR;
    case  6: return RwRouteIntentKind::NODE_PINFEED;
    case  7: return RwRouteIntentKind::NODE_PINBOUNCE;
    case  8: return RwRouteIntentKind::NODE_LOCAL;
    case  9: return RwRouteIntentKind::NODE_HLONG;
    case 10: return RwRouteIntentKind::NODE_SINGLE;
    case 11: return RwRouteIntentKind::NODE_DOUBLE;
    case 12: return RwRouteIntentKind::NODE_HQUAD;
    case 13: return RwRouteIntentKind::NODE_VLONG;
    case 14: return RwRouteIntentKind::NODE_VQUAD;
    case 15: return RwRouteIntentKind::NODE_OPTDELAY;
    case 16: return RwRouteIntentKind::NODE_GLOBAL_VROUTE;
    case 17: return RwRouteIntentKind::NODE_GLOBAL_LEAF;
    case 18: return RwRouteIntentKind::NODE_GLOBAL_BUFG;
    case 19: return RwRouteIntentKind::NODE_LAGUNA_DATA;
    case 20: return RwRouteIntentKind::NODE_CLE_OUTPUT;
    case 21: return RwRouteIntentKind::NODE_INT_INTERFACE;
    case 22: return RwRouteIntentKind::NODE_LAGUNA_OUTPUT;
    // Versal
    case 56: return RwRouteIntentKind::NODE_INTF4;
    case 57: return RwRouteIntentKind::NODE_INTF2;
    case 58: return RwRouteIntentKind::NODE_CLE_BNODE;
    case 59: return RwRouteIntentKind::NODE_CLE_CNODE;
    case 60: return RwRouteIntentKind::NODE_CLE_CTRL;
    case 61: return RwRouteIntentKind::NODE_HLONG10;
    case 62: return RwRouteIntentKind::NODE_HLONG6;
    case 63: return RwRouteIntentKind::NODE_VLONG12;
    case 64: return RwRouteIntentKind::NODE_VLONG7;
    case 65: return RwRouteIntentKind::NODE_SDQNODE;
    case 66: return RwRouteIntentKind::NODE_IMUX;
    case 67: return RwRouteIntentKind::NODE_INODE;
    case 68: return RwRouteIntentKind::NODE_HSINGLE;
    case 69: return RwRouteIntentKind::NODE_HDOUBLE;
    case 70: return RwRouteIntentKind::NODE_VSINGLE;
    case 71: return RwRouteIntentKind::NODE_VDOUBLE;
    case 72: return RwRouteIntentKind::NODE_INTF_BNODE;
    case 73: return RwRouteIntentKind::NODE_INTF_CNODE;
    case 74: return RwRouteIntentKind::NODE_INTF_CTRL;
    // case 75: NODE_IRI — not in C++ enum
    case 76: return RwRouteIntentKind::NODE_OPTDELAY_MUX;
    default: return RwRouteIntentKind::UNKNOWN;
  }
}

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
