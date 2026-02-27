#include "route_engine_pathfinder.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "d_ary_heap.h"

// Compile-time switches for debug instrumentation in the A* hot loop.
// When disabled (default for Release builds), the compiler dead-code-eliminates
// all trace logging, microbench timing, and per-iter filter stats, removing
// branch checks, ScopedNsTimer overhead, and instruction-cache bloat.
// Enable via CMake: -DETROUTE_ENABLE_TRACE=ON etc.
#ifdef ETROUTE_ENABLE_TRACE
static constexpr bool kCompileTrace = true;
#else
static constexpr bool kCompileTrace = false;
#endif

#ifdef ETROUTE_ENABLE_MICROBENCH
static constexpr bool kCompileMicrobench = true;
#else
static constexpr bool kCompileMicrobench = false;
#endif

#ifdef ETROUTE_ENABLE_ITER_STATS
static constexpr bool kCompileIterStats = true;
#else
static constexpr bool kCompileIterStats = false;
#endif

namespace
{

  constexpr std::uint32_t kInvalidNetIndex =
      std::numeric_limits<std::uint32_t>::max();
  constexpr std::uint32_t kConflictNetIndex =
      std::numeric_limits<std::uint32_t>::max() - 1;

  constexpr int kRwTypeExclusiveSinkBoth = 1;
  constexpr int kRwTypeExclusiveSinkEast = 2;
  constexpr int kRwTypeExclusiveSinkWest = 3;
  constexpr int kRwTypeSuperLongLine = 4;
  constexpr int kRwTypeLagunaPinfeed = 5;
  constexpr int kRwTypeNonLocal = 6;
  constexpr int kRwTypeLocalBoth = 7;
  constexpr int kRwTypeLocalEast = 8;
  constexpr int kRwTypeLocalWest = 9;
  constexpr int kRwTypeLocalReserved = 10;
  constexpr int kRwTypeInaccessible = 11;

  class ScopedTimer
  {
  public:
    explicit ScopedTimer(double *accum)
        : accum_(accum), start_(std::chrono::steady_clock::now()) {}
    ~ScopedTimer()
    {
      if (accum_)
      {
        *accum_ += std::chrono::duration<double>(
                       std::chrono::steady_clock::now() - start_)
                       .count();
      }
    }

    ScopedTimer(const ScopedTimer &) = delete;
    ScopedTimer &operator=(const ScopedTimer &) = delete;

  private:
    double *accum_;
    std::chrono::steady_clock::time_point start_;
  };

  class ScopedNsTimer
  {
  public:
    explicit ScopedNsTimer(std::uint64_t *accum)
        : accum_(accum), running_(false)
    {
      Start();
    }

    ~ScopedNsTimer()
    {
      Stop();
    }

    std::uint64_t Stop()
    {
      if (!running_ || accum_ == nullptr)
      {
        return 0;
      }
      const std::uint64_t delta = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - start_)
              .count());
      *accum_ += delta;
      running_ = false;
      return delta;
    }

    void Start()
    {
      if (running_ || accum_ == nullptr)
      {
        return;
      }
      start_ = std::chrono::steady_clock::now();
      running_ = true;
    }

    ScopedNsTimer(const ScopedNsTimer &) = delete;
    ScopedNsTimer &operator=(const ScopedNsTimer &) = delete;

  private:
    std::uint64_t *accum_;
    std::chrono::steady_clock::time_point start_;
    bool running_;
  };

  // IntentCode ordinals from RapidWright (must match IntentCode.java)
  constexpr int kIntentNodePinfeed = 6;
  constexpr int kIntentNodePinbounce = 7;
  constexpr int kIntentNodeCleBnode = 57;
  constexpr int kIntentNodeCleCnode = 58;
  constexpr int kIntentNodeCleCtrl = 59;
  constexpr int kIntentNodeImux = 65;
  constexpr int kIntentNodeInode = 66;
  constexpr int kIntentNodeIntfBnode = 71;
  constexpr int kIntentNodeIntfCnode = 72;
  constexpr int kIntentNodeIntfCtrl = 73;

  std::string TrimLine(const std::string &line)
  {
    std::size_t start = 0;
    while (start < line.size() &&
           std::isspace(static_cast<unsigned char>(line[start])))
    {
      ++start;
    }
    std::size_t end = line.size();
    while (end > start &&
           std::isspace(static_cast<unsigned char>(line[end - 1])))
    {
      --end;
    }
    return line.substr(start, end - start);
  }

  std::string MakeFilterKey(const std::string &net,
                            const std::string &site,
                            const std::string &pin)
  {
    std::string key;
    key.reserve(net.size() + site.size() + pin.size() + 2);
    key.append(net);
    key.push_back('\t');
    key.append(site);
    key.push_back('\t');
    key.append(pin);
    return key;
  }

  bool SplitFilterKey(const std::string &key,
                      std::string *out_net,
                      std::string *out_site,
                      std::string *out_pin)
  {
    if (out_net == nullptr || out_site == nullptr || out_pin == nullptr)
    {
      return false;
    }
    std::size_t first = key.find('\t');
    if (first == std::string::npos)
    {
      return false;
    }
    std::size_t second = key.find('\t', first + 1);
    if (second == std::string::npos)
    {
      return false;
    }
    *out_net = key.substr(0, first);
    *out_site = key.substr(first + 1, second - first - 1);
    *out_pin = key.substr(second + 1);
    return !out_net->empty();
  }

  bool ReadConnFilterFile(const std::string &path,
                          std::unordered_set<std::string> *out_keys,
                          std::unordered_set<std::string> *out_nets,
                          std::string *error)
  {
    if (!out_keys || !out_nets)
    {
      if (error)
      {
        *error = "null output";
      }
      return false;
    }
    out_keys->clear();
    out_nets->clear();
    std::ifstream in(path);
    if (!in)
    {
      if (error)
      {
        *error = "failed to open";
      }
      return false;
    }
    std::string line;
    std::size_t invalid = 0;
    while (std::getline(in, line))
    {
      line = TrimLine(line);
      if (line.empty() || line[0] == '#')
      {
        continue;
      }
      std::string net;
      std::string site;
      std::string pin;
      std::size_t pos = 0;
      while (pos < line.size())
      {
        while (pos < line.size() &&
               std::isspace(static_cast<unsigned char>(line[pos])))
        {
          ++pos;
        }
        if (pos >= line.size())
        {
          break;
        }
        std::size_t key_start = pos;
        while (pos < line.size() && line[pos] != '=' &&
               !std::isspace(static_cast<unsigned char>(line[pos])))
        {
          ++pos;
        }
        if (pos >= line.size() || line[pos] != '=')
        {
          break;
        }
        std::string key = line.substr(key_start, pos - key_start);
        ++pos; // '='
        std::string value;
        if (pos < line.size() && line[pos] == '"')
        {
          ++pos;
          std::size_t val_start = pos;
          while (pos < line.size() && line[pos] != '"')
          {
            ++pos;
          }
          value = line.substr(val_start, pos - val_start);
          if (pos < line.size() && line[pos] == '"')
          {
            ++pos;
          }
        }
        else
        {
          std::size_t val_start = pos;
          while (pos < line.size() &&
                 !std::isspace(static_cast<unsigned char>(line[pos])))
          {
            ++pos;
          }
          value = line.substr(val_start, pos - val_start);
        }
        if (key == "net")
        {
          net = value;
        }
        else if (key == "site")
        {
          site = value;
        }
        else if (key == "pin")
        {
          pin = value;
        }
      }
      if (net.empty() || site.empty() || pin.empty())
      {
        invalid += 1;
        continue;
      }
      out_nets->insert(net);
      out_keys->insert(MakeFilterKey(net, site, pin));
    }
    if (out_keys->empty())
    {
      if (error)
      {
        *error = "empty filter";
      }
      return false;
    }
    if (invalid > 0)
    {
      std::cout << "[route] conn_filter invalid_lines=" << invalid << "\n";
    }
    return true;
  }

  bool ParseInt(const std::string &value, int *out)
  {
    if (out == nullptr)
    {
      return false;
    }
    const char *str = value.c_str();
    if (*str == '\0')
    {
      return false;
    }
    char *end = nullptr;
    long v = std::strtol(str, &end, 10);
    if (end == str)
    {
      return false;
    }
    *out = static_cast<int>(v);
    return true;
  }

  bool ParseDouble(const std::string &value, double *out)
  {
    if (out == nullptr)
    {
      return false;
    }
    const char *str = value.c_str();
    if (*str == '\0')
    {
      return false;
    }
    char *end = nullptr;
    double v = std::strtod(str, &end);
    if (end == str)
    {
      return false;
    }
    *out = v;
    return true;
  }

  void SplitCsvLine(const std::string &line,
                    std::vector<std::string> *out_fields)
  {
    if (!out_fields)
    {
      return;
    }
    out_fields->clear();
    std::string field;
    field.reserve(line.size());
    for (char c : line)
    {
      if (c == ',')
      {
        out_fields->push_back(field);
        field.clear();
        continue;
      }
      field.push_back(c);
    }
    out_fields->push_back(field);
  }

  struct QueueEntry
  {
    std::uint64_t sort_key = 0; // packed: ~f_bits(32) | ~rank_u(16) | ~wire_u(16)
    std::uint32_t node = kInvalidNodeId;
    float f = 0.0f; // kept for trace/debug only
  };

  struct QueueCompare
  {
    bool operator()(const QueueEntry &a, const QueueEntry &b) const
    {
      // Single integer comparison replaces 3-branch cascade.
      // Higher sort_key = higher priority (smaller f).
      return a.sort_key < b.sort_key;
    }
  };

  bool ParseTileNameXY(const std::string &name, int *out_x, int *out_y)
  {
    if (out_x == nullptr || out_y == nullptr)
    {
      return false;
    }
    std::size_t x_pos = name.rfind("_X");
    if (x_pos == std::string::npos)
    {
      return false;
    }
    std::size_t y_pos = name.find('Y', x_pos + 2);
    if (y_pos == std::string::npos || y_pos <= x_pos + 2)
    {
      return false;
    }
    std::string x_str = name.substr(x_pos + 2, y_pos - (x_pos + 2));
    std::string y_str = name.substr(y_pos + 1);
    if (x_str.empty() || y_str.empty())
    {
      return false;
    }
    int x_val = 0;
    for (char c : x_str)
    {
      if (!std::isdigit(static_cast<unsigned char>(c)))
      {
        return false;
      }
      x_val = x_val * 10 + (c - '0');
    }
    int y_val = 0;
    for (char c : y_str)
    {
      if (!std::isdigit(static_cast<unsigned char>(c)))
      {
        return false;
      }
      y_val = y_val * 10 + (c - '0');
    }
    *out_x = x_val;
    *out_y = y_val;
    return true;
  }

  int16_t ClampI16(int value)
  {
    if (value > std::numeric_limits<int16_t>::max())
    {
      value = std::numeric_limits<int16_t>::max();
    }
    else if (value < std::numeric_limits<int16_t>::min())
    {
      value = std::numeric_limits<int16_t>::min();
    }
    return static_cast<int16_t>(value);
  }

  bool StartsWith(const std::string &value, const char *prefix)
  {
    if (prefix == nullptr)
    {
      return false;
    }
    std::size_t prefix_len = std::strlen(prefix);
    if (value.size() < prefix_len)
    {
      return false;
    }
    return value.compare(0, prefix_len, prefix) == 0;
  }

  const char *FailReasonToString(PathfinderFailReason reason)
  {
    switch (reason)
    {
    case PathfinderFailReason::NO_ENDPOINT:
      return "NO_ENDPOINT";
    case PathfinderFailReason::NO_PATH:
      return "NO_PATH";
    case PathfinderFailReason::OVER_BUDGET:
      return "OVER_BUDGET";
    case PathfinderFailReason::INTERNAL:
    default:
      return "INTERNAL";
    }
  }

  bool ParseLutInputPin(const std::string &pin_name,
                        char *out_letter,
                        int *out_index)
  {
    if (out_letter == nullptr || out_index == nullptr)
    {
      return false;
    }
    if (pin_name.size() != 2)
    {
      return false;
    }
    char letter = pin_name[0];
    char digit = pin_name[1];
    if (letter < 'A' || letter > 'H')
    {
      return false;
    }
    if (digit < '1' || digit > '6')
    {
      return false;
    }
    *out_letter = letter;
    *out_index = static_cast<int>(digit - '0');
    return true;
  }

  std::uint64_t MakeUserKey(std::uint32_t node_id, std::uint32_t net_index)
  {
    return (static_cast<std::uint64_t>(node_id) << 32) |
           static_cast<std::uint64_t>(net_index);
  }

  constexpr int kInvalidSlr = std::numeric_limits<int>::min();
  constexpr std::size_t kDumpMaxPips = 10;

  const char *RwNodeTypeToString(RwRouteNodeType type)
  {
    switch (type)
    {
    case RwRouteNodeType::EXCLUSIVE_SOURCE:
      return "EXCLUSIVE_SOURCE";
    case RwRouteNodeType::EXCLUSIVE_SINK_BOTH:
      return "EXCLUSIVE_SINK_BOTH";
    case RwRouteNodeType::EXCLUSIVE_SINK_EAST:
      return "EXCLUSIVE_SINK_EAST";
    case RwRouteNodeType::EXCLUSIVE_SINK_WEST:
      return "EXCLUSIVE_SINK_WEST";
    case RwRouteNodeType::SUPER_LONG_LINE:
      return "SUPER_LONG_LINE";
    case RwRouteNodeType::LAGUNA_PINFEED:
      return "LAGUNA_PINFEED";
    case RwRouteNodeType::NON_LOCAL:
      return "NON_LOCAL";
    case RwRouteNodeType::LOCAL_BOTH:
      return "LOCAL_BOTH";
    case RwRouteNodeType::LOCAL_EAST:
      return "LOCAL_EAST";
    case RwRouteNodeType::LOCAL_WEST:
      return "LOCAL_WEST";
    case RwRouteNodeType::LOCAL_RESERVED:
      return "LOCAL_RESERVED";
    case RwRouteNodeType::INACCESSIBLE:
      return "INACCESSIBLE";
    default:
      return "UNKNOWN";
    }
  }

  const char *LocalTypeToString(LocalType type)
  {
    switch (type)
    {
    case LocalType::NONE:
      return "NONE";
    case LocalType::EAST:
      return "EAST";
    case LocalType::WEST:
      return "WEST";
    case LocalType::BOTH:
      return "BOTH";
    case LocalType::RESERVED:
      return "RESERVED";
    }
    return "UNKNOWN";
  }

  constexpr std::uint8_t kNodeMetaFlagLocal = 1u << 0;
  constexpr std::uint8_t kNodeMetaFlagNonLocal = 1u << 1;
  constexpr std::uint8_t kNodeMetaFlagLagunaPinfeed = 1u << 2;
  constexpr std::uint8_t kNodeMetaFlagSuperLongLine = 1u << 3;
  constexpr std::uint8_t kNodeMetaFlagExclusiveSink = 1u << 4;
  constexpr std::uint8_t kNodeMetaFlagPinfeedIntent = 1u << 5;

  LocalType NodeTypeToLocalType(RwRouteNodeType type)
  {
    switch (type)
    {
    case RwRouteNodeType::LOCAL_EAST:
      return LocalType::EAST;
    case RwRouteNodeType::LOCAL_WEST:
      return LocalType::WEST;
    case RwRouteNodeType::LOCAL_BOTH:
      return LocalType::BOTH;
    case RwRouteNodeType::LOCAL_RESERVED:
      return LocalType::RESERVED;
    default:
      return LocalType::NONE;
    }
  }

  std::uint8_t ComputeNodeMetaFlags(RwRouteNodeType type,
                                    RwRouteIntentKind intent)
  {
    std::uint8_t flags = 0;
    if (RwIsAnyLocal(type))
    {
      flags |= kNodeMetaFlagLocal;
    }
    if (type == RwRouteNodeType::NON_LOCAL)
    {
      flags |= kNodeMetaFlagNonLocal;
    }
    if (type == RwRouteNodeType::LAGUNA_PINFEED)
    {
      flags |= kNodeMetaFlagLagunaPinfeed;
    }
    if (type == RwRouteNodeType::SUPER_LONG_LINE)
    {
      flags |= kNodeMetaFlagSuperLongLine;
    }
    if (RwIsAnyExclusiveSink(type))
    {
      flags |= kNodeMetaFlagExclusiveSink;
    }
    if (intent == RwRouteIntentKind::NODE_PINFEED)
    {
      flags |= kNodeMetaFlagPinfeedIntent;
    }
    return flags;
  }

  std::string Trim(const std::string &value)
  {
    std::size_t start = 0;
    while (start < value.size() &&
           std::isspace(static_cast<unsigned char>(value[start])))
    {
      ++start;
    }
    std::size_t end = value.size();
    while (end > start &&
           std::isspace(static_cast<unsigned char>(value[end - 1])))
    {
      --end;
    }
    return value.substr(start, end - start);
  }

  bool ParseIntStrict(const std::string &value, int *out)
  {
    std::string trimmed = Trim(value);
    if (trimmed.empty())
    {
      return false;
    }
    char *end = nullptr;
    long parsed = std::strtol(trimmed.c_str(), &end, 10);
    if (end == nullptr || *end != '\0')
    {
      return false;
    }
    if (parsed < std::numeric_limits<int>::min() ||
        parsed > std::numeric_limits<int>::max())
    {
      return false;
    }
    if (out)
    {
      *out = static_cast<int>(parsed);
    }
    return true;
  }

  bool ParseCsvInts(const std::string &value,
                    std::vector<int> *out,
                    std::string *error)
  {
    if (out)
    {
      out->clear();
    }
    std::string trimmed = Trim(value);
    if (trimmed.empty())
    {
      if (error)
        *error = "empty list";
      return false;
    }
    std::size_t start = 0;
    while (start < trimmed.size())
    {
      std::size_t comma = trimmed.find(',', start);
      std::string token =
          Trim(trimmed.substr(start, comma == std::string::npos
                                         ? std::string::npos
                                         : comma - start));
      if (token.empty())
      {
        if (error)
          *error = "empty element";
        return false;
      }
      int value_int = 0;
      if (!ParseIntStrict(token, &value_int))
      {
        if (error)
          *error = "invalid integer '" + token + "'";
        return false;
      }
      if (out)
      {
        out->push_back(value_int);
      }
      if (comma == std::string::npos)
      {
        break;
      }
      start = comma + 1;
    }
    return true;
  }

  bool GetEnvU32(const char *name, std::uint32_t *out)
  {
    if (out == nullptr)
    {
      return false;
    }
    const char *value = std::getenv(name);
    if (value == nullptr || *value == '\0')
    {
      return false;
    }
    char *end = nullptr;
    unsigned long parsed = std::strtoul(value, &end, 10);
    if (end == value || *end != '\0')
    {
      return false;
    }
    if (parsed > std::numeric_limits<std::uint32_t>::max())
    {
      return false;
    }
    *out = static_cast<std::uint32_t>(parsed);
    return true;
  }

  bool GetEnvStr(const char *name, std::string *out)
  {
    if (out == nullptr)
    {
      return false;
    }
    const char *value = std::getenv(name);
    if (value == nullptr || *value == '\0')
    {
      return false;
    }
    *out = value;
    return true;
  }

  bool IsExclusiveSinkDisabled()
  {
    static bool disabled = []() -> bool
    {
      std::uint32_t flag = 0;
      return GetEnvU32("ETROUTE_PF_DISABLE_EXCLUSIVE_SINK", &flag) && flag != 0;
    }();
    return disabled;
  }

  bool IsExclusiveSinkRelaxed()
  {
    static bool relaxed = []() -> bool
    {
      std::uint32_t flag = 0;
      if (GetEnvU32("ETROUTE_PF_RELAX_EXCLUSIVE_SINK", &flag) && flag != 0)
      {
        return true;
      }
      return GetEnvU32("RWROUTE_RELAX_EXCLUSIVE_SINK", &flag) && flag != 0;
    }();
    return relaxed;
  }

  bool UseLocalAccessSinkReuse()
  {
    static bool enabled = []() -> bool
    {
      std::uint32_t flag = 0;
      if (GetEnvU32("ETROUTE_PF_LOCAL_ACCESS_REUSE_SINK", &flag))
      {
        return flag != 0;
      }
      return false;
    }();
    return enabled;
  }

  bool ComputeFileHash64(const std::string &path, std::uint64_t *out_hash)
  {
    if (out_hash == nullptr)
    {
      return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
      return false;
    }
    constexpr std::uint64_t kFNVOffset = 14695981039346656037ULL;
    constexpr std::uint64_t kFNVPrime = 1099511628211ULL;
    std::uint64_t hash = kFNVOffset;
    char buf[4096];
    while (in)
    {
      in.read(buf, sizeof(buf));
      std::streamsize count = in.gcount();
      if (count <= 0)
      {
        break;
      }
      for (std::streamsize i = 0; i < count; ++i)
      {
        hash ^= static_cast<std::uint8_t>(buf[i]);
        hash *= kFNVPrime;
      }
    }
    *out_hash = hash;
    return true;
  }

  std::string FormatHash64(std::uint64_t hash)
  {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::setw(16) << std::setfill('0') << hash;
    return oss.str();
  }

} // namespace

RouteEnginePathfinder::RouteEnginePathfinder()
{
  std::uint32_t cache_flag = 1;
  if (GetEnvU32("ETROUTE_PF_CACHE_SAME", &cache_flag))
  {
    cache_same_enabled_ = (cache_flag != 0);
  }
  else
  {
    cache_same_enabled_ = true;
  }
}

bool RouteEnginePathfinder::LoadRwGraph(const std::string &path,
                                        std::string *err)
{
  if (err)
  {
    err->clear();
  }
  if (path.empty())
  {
    if (err)
    {
      *err = "empty path";
    }
    return false;
  }

  RWGraph graph;
  std::string load_err;
  if (!graph.LoadFromFile(path, &load_err))
  {
    if (err)
    {
      *err = load_err.empty() ? "load failed" : load_err;
    }
    return false;
  }

  rwgraph_loaded_ = false;
  rwgraph_mask_loaded_ = false;
  rwgraph_mask_ok_ = false;
  rwgraph_mask_path_.clear();
  rwgraph_is_versal_ = (graph.header.is_versal != 0);
  rwgraph_int_tile_type_ =
      (graph.header.version >= 3) ? graph.header.int_tile_type : -1;
  rwgraph_laguna_tile_type_ =
      (graph.header.version >= 3) ? graph.header.laguna_tile_type : -1;
  rwgraph_lag_lag_tile_type_ =
      (graph.header.version >= 3) ? graph.header.lag_lag_tile_type : -1;
  rwgraph_ = std::move(graph);

  if (rwgraph_.nodes.empty())
  {
    if (err)
    {
      *err = "rwgraph node_count=0";
    }
    return false;
  }
  if (rwgraph_.edge_offsets.size() != rwgraph_.nodes.size() + 1)
  {
    if (err)
    {
      *err = "rwgraph edge_offsets size mismatch";
    }
    return false;
  }

  const std::size_t node_count = rwgraph_.nodes.size();
  ReserveFixedStorage(node_count);
  {
    NodePair np_default{};
    np_default.nrs.prev_node = kInvalidNodeId;
    node_data_.assign(node_count, np_default);
    RebuildNodeViews();
  }
  blocked_node_owner_.assign(node_count, kInvalidNetIndex);
  rw_node_present_.assign(node_count, 1);
  node_type_override_.assign(node_count, -1);

  BuildNodeMetaCache();
  BuildNodeNameCache();
  BuildNodeIntNameCache();
  BuildNodeSlrCache();
  BuildRwTileWireIndex();
  BuildTileNameRank();

  // Populate tile_rank and wire_index in NodeMeta (must be after BuildTileNameRank).
  for (std::uint32_t node_id = 0; node_id < node_count; ++node_id)
  {
    NodeMeta &m = node_meta_[node_id];
    const auto &node = rwgraph_.nodes[node_id];
    int idx = node.tile_name_idx;
    if (idx >= 0 && static_cast<std::size_t>(idx) < tile_name_rank_.size())
    {
      int rank = tile_name_rank_[static_cast<std::size_t>(idx)];
      m.tile_rank = ClampI16(rank);
    }
    else
    {
      m.tile_rank = static_cast<std::int16_t>(tile_name_rank_invalid_);
    }
    m.wire_index = ClampI16(node.wire_index);
  }

  rwgraph_loaded_ = true;

  // --- GV: compute grid dimensions and initialize field ---
  if (config_.gv_enabled)
  {
    int max_x = 0, max_y = 0;
    for (std::uint32_t nid = 0; nid < node_count; ++nid)
    {
      if (node_meta_[nid].end_x > max_x)
        max_x = node_meta_[nid].end_x;
      if (node_meta_[nid].end_y > max_y)
        max_y = node_meta_[nid].end_y;
    }
    gv_field_width_ = max_x + 1;
    gv_field_height_ = max_y + 1;
    gv_field_.Resize(gv_field_width_, gv_field_height_);
    gv_manager_.Init(gv_field_width_, gv_field_height_);

    // Populate gv_params_ from config
    gv_params_.sigma = config_.gv_sigma;
    gv_params_.edge_weight = config_.gv_edge_weight;
    gv_params_.pred_weight = config_.gv_pred_weight;
    gv_params_.min_discount = config_.gv_min_discount;
    gv_params_.max_sinks = config_.gv_max_sinks;
    gv_params_.min_sinks = config_.gv_min_sinks;
    gv_params_.max_active_iter = config_.gv_max_active_iter;
    gv_params_.field_iter_decay = config_.gv_field_iter_decay;
    gv_params_.cong_penalty = config_.gv_cong_penalty;

    std::cout << "[route] gv init: field=" << gv_field_width_ << "x"
              << gv_field_height_
              << " sigma=" << gv_params_.sigma
              << " pred_w=" << gv_params_.pred_weight
              << " min_d=" << gv_params_.min_discount
              << " max_sinks=" << gv_params_.max_sinks
              << " max_iter=" << gv_params_.max_active_iter
              << " build_budget=" << config_.gv_build_budget
              << "\n";
  }
  std::string hash_str = "NA";
  std::uint64_t hash_val = 0;
  if (ComputeFileHash64(path, &hash_val))
  {
    hash_str = FormatHash64(hash_val);
  }
  std::cout << "[route] rwgraph ok path=" << path
            << " nodes=" << rwgraph_.nodes.size()
            << " edges=" << rwgraph_.edge_to.size()
            << " tile_names=" << rwgraph_.tile_names.size()
            << " hash=" << hash_str
            << " versal=" << (rwgraph_is_versal_ ? 1 : 0)
            << " lut_routethru=" << rwgraph_.header.lut_routethru
            << " timing_driven=" << rwgraph_.header.timing_driven
            << "\n";
  if ((config_.lut_routethru ? 1 : 0) != rwgraph_.header.lut_routethru)
  {
    std::cout << "[route] WARNING rwgraph lut_routethru mismatch cfg="
              << (config_.lut_routethru ? 1 : 0) << "\n";
  }
  if ((config_.timing_driven ? 1 : 0) != rwgraph_.header.timing_driven)
  {
    std::cout << "[route] WARNING rwgraph timing_driven mismatch cfg="
              << (config_.timing_driven ? 1 : 0) << "\n";
  }
  return true;
}

void RouteEnginePathfinder::ReserveFixedStorage(std::size_t node_count)
{
  const std::size_t word_count = (node_count + 63) >> 6;
  node_data_.reserve(node_count);
  RebuildNodeViews();
  blocked_node_owner_.reserve(node_count);
  rw_node_present_.reserve(node_count);
  node_type_override_.reserve(node_count);
  endpoint_nodes_.reserve(node_count);
  sink_nodes_.reserve(node_count);
  node_edge_allowed_bits_.reserve(word_count);
  node_edge_block_reason_.reserve(node_count);
  node_name_x_.reserve(node_count);
  node_name_y_.reserve(node_count);
  node_name_xy_ok_.reserve(node_count);
  node_int_x_.reserve(node_count);
  node_int_y_.reserve(node_count);
  node_int_xy_ok_.reserve(node_count);
  node_end_slr_.reserve(node_count);
  node_name_slr_.reserve(node_count);
  // node_meta_ capacity handled by node_data_.reserve() above
  overused_stamp_.reserve(node_count);
}

bool RouteEnginePathfinder::LoadRwGraphConnsIfNeeded()
{
  if (rwgraph_conns_loaded_ && rwgraph_conns_path_ == config_.rwgraph_conns_path)
  {
    return rwgraph_conns_ok_;
  }

  rwgraph_conns_loaded_ = true;
  rwgraph_conns_ok_ = false;
  rwgraph_conns_path_ = config_.rwgraph_conns_path;
  rwgraph_conns_by_sink_.clear();
  rwgraph_net_geoms_.clear();
  rwgraph_nets_.clear();

  if (rwgraph_conns_path_.empty())
  {
    return false;
  }
  if (!rwgraph_loaded_)
  {
    std::cout << "[route] WARNING rwgraph-conns requires rwgraph loaded\n";
    return false;
  }

  std::string error;
  if (!LoadRwGraphConnsFile(rwgraph_conns_path_, &error))
  {
    std::cout << "[route] WARNING rwgraph-conns load failed: "
              << (error.empty() ? "parse failed" : error)
              << " path=" << rwgraph_conns_path_ << "\n";
    return false;
  }
  rwgraph_conns_ok_ = true;
  return true;
}

bool RouteEnginePathfinder::LoadRwGraphMaskIfNeeded()
{
  if (rwgraph_mask_loaded_ && rwgraph_mask_path_ == config_.rwgraph_mask_path)
  {
    return rwgraph_mask_ok_;
  }

  rwgraph_mask_loaded_ = true;
  rwgraph_mask_ok_ = false;
  rwgraph_mask_path_ = config_.rwgraph_mask_path;

  if (rwgraph_mask_path_.empty())
  {
    return true;
  }
  std::cout << "[route] ERROR rwgraph-mask is disabled; graph must be immutable\n";
  return false;
}

bool RouteEnginePathfinder::LoadRwHintsIfNeeded()
{
  if (rw_hints_loaded_ && rw_hints_path_ == config_.rw_hints_path)
  {
    return rw_hints_ok_;
  }

  rw_hints_loaded_ = true;
  rw_hints_ok_ = false;
  rw_hints_path_ = config_.rw_hints_path;
  rw_hints_max_int_y_ = -1;
  rw_hints_sll_length_ = 0;
  rw_hints_int_y_to_slr_.clear();
  rw_hints_next_laguna_column_.clear();
  rw_hints_prev_laguna_column_.clear();

  if (rw_hints_path_.empty())
  {
    if (rwgraph_loaded_)
    {
      rw_hints_int_y_to_slr_ = rwgraph_.inty_to_slr;
      rw_hints_next_laguna_column_ = rwgraph_.next_laguna_column;
      rw_hints_prev_laguna_column_ = rwgraph_.prev_laguna_column;
      rw_hints_max_int_y_ =
          rw_hints_int_y_to_slr_.empty()
              ? -1
              : static_cast<int>(rw_hints_int_y_to_slr_.size() - 1);
      int sll_len = 0;
      for (const auto &node : rwgraph_.nodes)
      {
        if (node.type == kRwTypeSuperLongLine && node.length > sll_len)
        {
          sll_len = node.length;
        }
      }
      rw_hints_sll_length_ = sll_len;
      rw_hints_ok_ = !rw_hints_int_y_to_slr_.empty();
      std::cout << "[route] pf-rw-hints=rwgraph rw_hints_ok="
                << (rw_hints_ok_ ? 1 : 0)
                << " sll_len=" << rw_hints_sll_length_ << "\n";
      return rw_hints_ok_;
    }
    std::cout << "[route] pf-rw-hints=none rw_hints_ok=0\n";
    return false;
  }

  std::string error;
  if (LoadRwHintsFile(rw_hints_path_, &error))
  {
    rw_hints_ok_ = true;
  }
  else
  {
    rw_hints_ok_ = false;
  }

  std::cout << "[route] pf-rw-hints=" << rw_hints_path_
            << " rw_hints_ok=" << (rw_hints_ok_ ? 1 : 0) << "\n";
  if (!rw_hints_ok_)
  {
    std::cout << "[route] WARNING rw_hints: "
              << (error.empty() ? "parse failed" : error) << "\n";
  }
  return rw_hints_ok_;
}

bool RouteEnginePathfinder::LoadRwHintsFile(const std::string &path,
                                            std::string *error)
{
  if (error)
  {
    error->clear();
  }

  std::ifstream input(path);
  if (!input)
  {
    if (error)
    {
      *error = "failed to open " + path;
    }
    return false;
  }

  bool seen_max_int_y = false;
  bool seen_int_y_to_slr = false;
  bool seen_next_laguna = false;
  bool seen_prev_laguna = false;
  bool seen_sll = false;

  int max_int_y = -1;
  int sll_length = 0;
  std::vector<int> int_y_to_slr;
  std::vector<int> next_laguna;
  std::vector<int> prev_laguna;

  std::string line;
  int line_no = 0;
  while (std::getline(input, line))
  {
    ++line_no;
    std::string trimmed = Trim(line);
    if (trimmed.empty())
    {
      continue;
    }
    std::size_t eq = trimmed.find('=');
    if (eq == std::string::npos)
    {
      if (error)
      {
        *error = "line " + std::to_string(line_no) + ": missing '='";
      }
      return false;
    }
    std::string key = Trim(trimmed.substr(0, eq));
    std::string value = Trim(trimmed.substr(eq + 1));
    if (key == "maxIntY")
    {
      if (seen_max_int_y)
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": duplicate maxIntY";
        }
        return false;
      }
      int parsed = 0;
      if (!ParseIntStrict(value, &parsed))
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": invalid maxIntY";
        }
        return false;
      }
      max_int_y = parsed;
      seen_max_int_y = true;
    }
    else if (key == "intYToSlr")
    {
      if (seen_int_y_to_slr)
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": duplicate intYToSlr";
        }
        return false;
      }
      std::string parse_error;
      if (!ParseCsvInts(value, &int_y_to_slr, &parse_error))
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": intYToSlr " + parse_error;
        }
        return false;
      }
      seen_int_y_to_slr = true;
    }
    else if (key == "nextLagunaColumn")
    {
      if (seen_next_laguna)
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": duplicate nextLagunaColumn";
        }
        return false;
      }
      std::string parse_error;
      if (!ParseCsvInts(value, &next_laguna, &parse_error))
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": nextLagunaColumn " + parse_error;
        }
        return false;
      }
      seen_next_laguna = true;
    }
    else if (key == "prevLagunaColumn")
    {
      if (seen_prev_laguna)
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": duplicate prevLagunaColumn";
        }
        return false;
      }
      std::string parse_error;
      if (!ParseCsvInts(value, &prev_laguna, &parse_error))
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": prevLagunaColumn " + parse_error;
        }
        return false;
      }
      seen_prev_laguna = true;
    }
    else if (key == "sllLength")
    {
      if (seen_sll)
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": duplicate sllLength";
        }
        return false;
      }
      int parsed = 0;
      if (!ParseIntStrict(value, &parsed))
      {
        if (error)
        {
          *error = "line " + std::to_string(line_no) +
                   ": invalid sllLength";
        }
        return false;
      }
      sll_length = parsed;
      seen_sll = true;
    }
    else
    {
      if (error)
      {
        *error = "line " + std::to_string(line_no) +
                 ": unknown key '" + key + "'";
      }
      return false;
    }
  }

  if (!seen_max_int_y || !seen_int_y_to_slr || !seen_next_laguna ||
      !seen_prev_laguna || !seen_sll)
  {
    if (error)
    {
      *error = "missing required keys";
    }
    return false;
  }

  if (max_int_y < 0)
  {
    if (error)
    {
      *error = "maxIntY must be >= 0";
    }
    return false;
  }
  std::size_t expected_int_y = static_cast<std::size_t>(max_int_y + 1);
  if (int_y_to_slr.size() != expected_int_y)
  {
    if (error)
    {
      *error = "intYToSlr length mismatch: expected " +
               std::to_string(expected_int_y) + ", got " +
               std::to_string(int_y_to_slr.size());
    }
    return false;
  }
  if (next_laguna.empty() || prev_laguna.empty())
  {
    if (error)
    {
      *error = "laguna column arrays must be non-empty";
    }
    return false;
  }
  if (next_laguna.size() != prev_laguna.size())
  {
    if (error)
    {
      *error = "laguna column length mismatch";
    }
    return false;
  }
  if (sll_length <= 0)
  {
    if (error)
    {
      *error = "sllLength must be > 0";
    }
    return false;
  }

  rw_hints_max_int_y_ = max_int_y;
  rw_hints_sll_length_ = sll_length;
  rw_hints_int_y_to_slr_ = std::move(int_y_to_slr);
  rw_hints_next_laguna_column_ = std::move(next_laguna);
  rw_hints_prev_laguna_column_ = std::move(prev_laguna);
  return true;
}

bool RouteEnginePathfinder::LoadRwGraphConnsFile(const std::string &path,
                                                 std::string *error)
{
  if (error)
  {
    error->clear();
  }
  if (!rwgraph_loaded_)
  {
    if (error)
    {
      *error = "rwgraph not loaded";
    }
    return false;
  }

  std::ifstream in(path);
  if (!in)
  {
    if (error)
    {
      *error = "failed to open";
    }
    return false;
  }

  std::string line;
  std::vector<std::string> fields;
  std::size_t total = 0;
  std::size_t parsed = 0;
  std::size_t invalid = 0;
  std::size_t missing_node = 0;
  std::size_t missing_sink = 0;
  std::size_t dup_keys = 0;
  std::size_t bbox_ok = 0;
  std::size_t bbox_bad = 0;
  std::size_t center_ok = 0;
  std::size_t center_bad = 0;
  std::size_t alt_total = 0;
  std::size_t alt_parsed = 0;
  std::size_t alt_invalid = 0;
  std::size_t alt_missing_node = 0;

  while (std::getline(in, line))
  {
    line = TrimLine(line);
    if (line.empty())
    {
      continue;
    }
    ++total;
    if (line.rfind("conn_id", 0) == 0)
    {
      continue;
    }
    SplitCsvLine(line, &fields);
    if (fields.size() < 19)
    {
      ++invalid;
      continue;
    }
    int conn_id = -1;
    int net_id = -1;
    int net_conn_count = 0;
    ParseInt(fields[0], &conn_id);
    ParseInt(fields[1], &net_id);
    ParseInt(fields[3], &net_conn_count);
    const std::string &net_name = fields[2];
    if (net_name.empty())
    {
      ++invalid;
      continue;
    }

    int src_id = -1;
    int sink_id = -1;
    if (!ParseInt(fields[7], &src_id) || !ParseInt(fields[8], &sink_id))
    {
      ++invalid;
      continue;
    }
    if (src_id < 0 || sink_id < 0 ||
        static_cast<std::size_t>(src_id) >= rwgraph_.nodes.size() ||
        static_cast<std::size_t>(sink_id) >= rwgraph_.nodes.size())
    {
      ++missing_node;
      continue;
    }
    std::uint32_t src_node = static_cast<std::uint32_t>(src_id);
    std::uint32_t sink_node = static_cast<std::uint32_t>(sink_id);
    if (src_node == kInvalidNodeId ||
        sink_node == kInvalidNodeId)
    {
      ++missing_node;
      continue;
    }

    double net_x_center = 0.0;
    double net_y_center = 0.0;
    double net_double_hpwl = 0.0;
    bool net_center_ok =
        ParseDouble(fields[4], &net_x_center) &&
        ParseDouble(fields[5], &net_y_center) &&
        ParseDouble(fields[6], &net_double_hpwl);
    if (net_center_ok)
    {
      ++center_ok;
    }
    else
    {
      ++center_bad;
    }

    int bbox_xmin = 0;
    int bbox_xmax = 0;
    int bbox_ymin = 0;
    int bbox_ymax = 0;
    bool bbox_parsed = ParseInt(fields[9], &bbox_xmin) &&
                       ParseInt(fields[10], &bbox_xmax) &&
                       ParseInt(fields[11], &bbox_ymin) &&
                       ParseInt(fields[12], &bbox_ymax);
    if (bbox_parsed)
    {
      ++bbox_ok;
    }
    else
    {
      ++bbox_bad;
    }

    int sink_type = -1;
    int sink_intent = -1;
    ParseInt(fields[13], &sink_type);
    ParseInt(fields[14], &sink_intent);

    RwGraphConnInfo info;
    info.conn_id = conn_id;
    info.net_id = net_id;
    info.net_conn_count = net_conn_count;
    info.source_node = src_node;
    info.sink_node = sink_node;
    info.bbox_valid = bbox_parsed;
    info.bbox_xmin = bbox_xmin;
    info.bbox_xmax = bbox_xmax;
    info.bbox_ymin = bbox_ymin;
    info.bbox_ymax = bbox_ymax;
    info.sink_type = sink_type;
    info.sink_intent = sink_intent;

    if (fields.size() > 20)
    {
      const std::string &alt_ids = fields[20];
      if (!alt_ids.empty())
      {
        ++alt_total;
        std::size_t start = 0;
        while (start < alt_ids.size())
        {
          std::size_t end = alt_ids.find(';', start);
          std::string token = (end == std::string::npos)
                                  ? alt_ids.substr(start)
                                  : alt_ids.substr(start, end - start);
          if (!token.empty())
          {
            int alt_id = -1;
            if (!ParseInt(token, &alt_id))
            {
              ++alt_invalid;
            }
            else if (alt_id < 0 ||
                     static_cast<std::size_t>(alt_id) >= rwgraph_.nodes.size())
            {
              ++alt_missing_node;
            }
            else
            {
              std::uint32_t alt_node =
                  static_cast<std::uint32_t>(alt_id);
              if (alt_node == kInvalidNodeId)
              {
                ++alt_missing_node;
              }
              else
              {
                if (std::find(info.alt_sink_nodes.begin(),
                              info.alt_sink_nodes.end(),
                              alt_node) == info.alt_sink_nodes.end())
                {
                  info.alt_sink_nodes.push_back(alt_node);
                  ++alt_parsed;
                }
              }
            }
          }
          if (end == std::string::npos)
          {
            break;
          }
          start = end + 1;
        }
      }
    }

    const std::string &sink_site = fields[17];
    const std::string &sink_pin = fields[18];
    if (sink_site.empty() || sink_pin.empty())
    {
      ++missing_sink;
    }
    else
    {
      std::string key = MakeFilterKey(net_name, sink_site, sink_pin);
      auto &vec = rwgraph_conns_by_sink_[key];
      if (!vec.empty())
      {
        ++dup_keys;
      }
      vec.push_back(info);
    }

    rwgraph_nets_.insert(net_name);
    auto &geom = rwgraph_net_geoms_[net_name];
    if (net_center_ok && !geom.ok)
    {
      geom.ok = (net_double_hpwl > 0.0 && std::isfinite(net_double_hpwl));
      geom.x_center = net_x_center;
      geom.y_center = net_y_center;
      geom.double_hpwl = net_double_hpwl;
      geom.inv_double_hpwl =
          (geom.ok && net_double_hpwl > 0.0) ? (1.0 / net_double_hpwl) : 0.0;
    }
    if (bbox_parsed)
    {
      if (!geom.bbox_ok)
      {
        geom.x_min = bbox_xmin;
        geom.x_max = bbox_xmax;
        geom.y_min = bbox_ymin;
        geom.y_max = bbox_ymax;
        geom.bbox_ok = true;
      }
      else
      {
        geom.x_min = std::min(geom.x_min, bbox_xmin);
        geom.x_max = std::max(geom.x_max, bbox_xmax);
        geom.y_min = std::min(geom.y_min, bbox_ymin);
        geom.y_max = std::max(geom.y_max, bbox_ymax);
      }
    }

    ++parsed;
  }

  std::cout << "[route] rwgraph-conns ok path=" << path
            << " total=" << total
            << " parsed=" << parsed
            << " invalid=" << invalid
            << " missing_node=" << missing_node
            << " missing_sink=" << missing_sink
            << " dup_keys=" << dup_keys
            << " net_geom=" << rwgraph_net_geoms_.size()
            << " bbox_ok=" << bbox_ok
            << " bbox_bad=" << bbox_bad
            << " center_ok=" << center_ok
            << " center_bad=" << center_bad
            << " alt_total=" << alt_total
            << " alt_parsed=" << alt_parsed
            << " alt_invalid=" << alt_invalid
            << " alt_missing_node=" << alt_missing_node
            << "\n";

  return parsed > 0;
}

bool RouteEnginePathfinder::BuildConnListFromRwGraphConns()
{
  if (rwgraph_conns_by_sink_.empty())
  {
    return false;
  }

  std::unordered_set<std::string> filter_keys;
  std::unordered_set<std::string> filter_nets;
  bool filter_active = false;
  if (!config_.conn_filter_path.empty())
  {
    std::string filter_error;
    if (ReadConnFilterFile(config_.conn_filter_path, &filter_keys, &filter_nets,
                           &filter_error))
    {
      filter_active = true;
      std::cout << "[route] conn_filter enabled path="
                << config_.conn_filter_path
                << " nets=" << filter_nets.size()
                << " entries=" << filter_keys.size() << "\n";
    }
    else
    {
      std::cout << "[route] conn_filter load failed path="
                << config_.conn_filter_path
                << " reason=" << filter_error
                << " (disabled)\n";
    }
  }

  std::unordered_map<std::string, int> net_id_by_name;
  std::unordered_map<int, std::string> net_name_by_id;
  std::unordered_map<int, std::uint32_t> fanout_by_id;
  int max_net_id = -1;
  std::size_t bad_net_id = 0;
  std::size_t bad_conn_id = 0;
  std::size_t net_id_mismatch = 0;
  for (const auto &entry : rwgraph_conns_by_sink_)
  {
    std::string net_name;
    std::string site;
    std::string pin;
    if (!SplitFilterKey(entry.first, &net_name, &site, &pin))
    {
      continue;
    }
    for (const auto &info : entry.second)
    {
      if (info.net_id < 0)
      {
        ++bad_net_id;
        continue;
      }
      if (info.conn_id < 0)
      {
        ++bad_conn_id;
        continue;
      }
      auto it = net_id_by_name.find(net_name);
      if (it == net_id_by_name.end())
      {
        net_id_by_name.emplace(net_name, info.net_id);
      }
      else if (it->second != info.net_id)
      {
        ++net_id_mismatch;
      }
      auto it2 = net_name_by_id.find(info.net_id);
      if (it2 == net_name_by_id.end())
      {
        net_name_by_id.emplace(info.net_id, net_name);
      }
      else if (it2->second != net_name)
      {
        ++net_id_mismatch;
      }
      if (info.net_id > max_net_id)
      {
        max_net_id = info.net_id;
      }
      fanout_by_id[info.net_id] += 1;
    }
  }

  if (max_net_id < 0)
  {
    net_geoms_.clear();
  }
  else
  {
    net_geoms_.assign(static_cast<std::size_t>(max_net_id + 1), NetGeom());
  }

  std::size_t net_geom_used = 0;
  std::size_t net_geom_missing = 0;
  for (const auto &entry : rwgraph_net_geoms_)
  {
    auto it = net_id_by_name.find(entry.first);
    if (it == net_id_by_name.end())
    {
      continue;
    }
    int net_id = it->second;
    if (net_id < 0 || net_id >= static_cast<int>(net_geoms_.size()))
    {
      continue;
    }
    const RwGraphNetGeom &rw_geom = entry.second;
    NetGeom &geom = net_geoms_[static_cast<std::size_t>(net_id)];
    if (rw_geom.bbox_ok)
    {
      geom.x_min = rw_geom.x_min;
      geom.x_max = rw_geom.x_max;
      geom.y_min = rw_geom.y_min;
      geom.y_max = rw_geom.y_max;
    }
    geom.ok = rw_geom.ok;
    geom.x_center = rw_geom.x_center;
    geom.y_center = rw_geom.y_center;
    geom.double_hpwl = rw_geom.double_hpwl;
    geom.inv_double_hpwl = rw_geom.inv_double_hpwl;
    if (geom.ok)
    {
      ++net_geom_used;
    }
    else
    {
      ++net_geom_missing;
    }
  }
  if (net_geom_missing != 0)
  {
    std::cout << "[route] ERROR net_geom_missing=" << net_geom_missing
              << " require rwgraph-conns net center/hpwl\n";
    return false;
  }

  std::size_t total = 0;
  for (const auto &entry : rwgraph_conns_by_sink_)
  {
    total += entry.second.size();
  }
  conns_.reserve(total);

  std::size_t missing_node = 0;
  std::size_t missing_bbox = 0;
  std::size_t filtered = 0;
  bool ok = true;
  if (bad_net_id > 0 || bad_conn_id > 0 || net_id_mismatch > 0)
  {
    ok = false;
  }

  for (const auto &entry : rwgraph_conns_by_sink_)
  {
    const std::string &key = entry.first;
    std::string net_name;
    std::string sink_site;
    std::string sink_pin;
    if (!SplitFilterKey(key, &net_name, &sink_site, &sink_pin))
    {
      continue;
    }
    if (filter_active)
    {
      if (filter_nets.find(net_name) == filter_nets.end())
      {
        ++filtered;
        continue;
      }
      if (!filter_keys.empty() && filter_keys.find(key) == filter_keys.end())
      {
        ++filtered;
        continue;
      }
    }
    for (const auto &info : entry.second)
    {
      if (info.net_id < 0 || info.conn_id < 0)
      {
        ok = false;
        continue;
      }
      auto net_it = net_name_by_id.find(info.net_id);
      if (net_it == net_name_by_id.end())
      {
        ok = false;
        continue;
      }
      if (info.source_node == kInvalidNodeId ||
          info.sink_node == kInvalidNodeId)
      {
        ++missing_node;
        ok = false;
        continue;
      }
      if (rwgraph_loaded_)
      {
        if (info.source_node >= rw_node_present_.size() ||
            info.sink_node >= rw_node_present_.size() ||
            !rw_node_present_[info.source_node] ||
            !rw_node_present_[info.sink_node])
        {
          ++missing_node;
          ok = false;
          continue;
        }
      }

      std::uint32_t net_index = static_cast<std::uint32_t>(info.net_id);
      std::uint32_t stub_index = static_cast<std::uint32_t>(info.conn_id);
      std::uint32_t fanout = 0;
      auto fan_it = fanout_by_id.find(info.net_id);
      if (fan_it != fanout_by_id.end())
      {
        fanout = fan_it->second;
      }
      if (fanout == 0)
      {
        fanout = static_cast<std::uint32_t>(entry.second.size());
      }
      if (info.net_conn_count > 0)
      {
        fanout = static_cast<std::uint32_t>(info.net_conn_count);
      }

      RoutedConn conn;
      conn.key = ConnKey{net_index, stub_index};
      conn.net_name = net_name;
      conn.fanout = fanout;
      conn.hpwl = std::numeric_limits<std::uint16_t>::max();
      conn.source_node = info.source_node;
      conn.alt_source_node = kInvalidNodeId;
      conn.target_node = info.sink_node;
      conn.is_fixed = false;
      conn.is_direct = false;
      conn.abandoned = false;
      conn.source_fallback_used = false;
      conn.last_failed = false;
      conn.endpoint_ok = true;
      conn.prefilled_exclusive_sink = false;
      conn.selected_target_node = kInvalidNodeId;
      conn.selected_target_is_alt = false;
      conn.source_bbox_valid = false;
      conn.target_bbox_valid = false;
      conn.sink_name_valid = false;
      conn.source_bbox_x = 0;
      conn.source_bbox_y = 0;
      conn.target_bbox_x = 0;
      conn.target_bbox_y = 0;
      conn.sink_name_x = 0;
      conn.sink_name_y = 0;
      conn.alt_target_bbox_x.clear();
      conn.alt_target_bbox_y.clear();
      conn.alt_target_bbox_valid.clear();

      conn.sink_coords_valid =
          GetNodeEndXY(conn.target_node, &conn.sink_x, &conn.sink_y);
      int sink_name_x = 0;
      int sink_name_y = 0;
      if (GetNodeNameXY(conn.target_node, &sink_name_x, &sink_name_y))
      {
        conn.sink_name_valid = true;
        conn.sink_name_x = sink_name_x;
        conn.sink_name_y = sink_name_y;
      }

      LocalSinkType sink_type = LocalSinkType::NONE;
      if (info.sink_type == kRwTypeExclusiveSinkEast)
      {
        sink_type = LocalSinkType::EXCLUSIVE_EAST;
        ForceNodeType(conn.target_node,
                      RwRouteNodeType::EXCLUSIVE_SINK_EAST);
      }
      else if (info.sink_type == kRwTypeExclusiveSinkWest)
      {
        sink_type = LocalSinkType::EXCLUSIVE_WEST;
        ForceNodeType(conn.target_node,
                      RwRouteNodeType::EXCLUSIVE_SINK_WEST);
      }
      else if (info.sink_type == kRwTypeExclusiveSinkBoth)
      {
        sink_type = LocalSinkType::EXCLUSIVE_BOTH;
        ForceNodeType(conn.target_node,
                      RwRouteNodeType::EXCLUSIVE_SINK_BOTH);
      }
      else
      {
        RwRouteNodeInfo node_info = GetNodeInfo(conn.target_node);
        switch (node_info.local_type)
        {
        case LocalType::EAST:
          sink_type = LocalSinkType::EXCLUSIVE_EAST;
          break;
        case LocalType::WEST:
          sink_type = LocalSinkType::EXCLUSIVE_WEST;
          break;
        case LocalType::BOTH:
          sink_type = LocalSinkType::EXCLUSIVE_BOTH;
          break;
        default:
          sink_type = LocalSinkType::NONE;
          break;
        }
        if (sink_type == LocalSinkType::EXCLUSIVE_BOTH &&
            !IsCtrlSinkNode(conn.target_node))
        {
          sink_type = LocalSinkType::NONE;
        }
      }
      conn.sink_type = sink_type;
      if (!conn.sink_coords_valid)
      {
        conn.sink_type = LocalSinkType::NONE;
      }

      conn.alt_target_nodes = info.alt_sink_nodes;
      if (!config_.lut_pin_swap)
      {
        conn.alt_target_nodes.clear();
      }
      if (rwgraph_loaded_ && !conn.alt_target_nodes.empty())
      {
        std::vector<std::uint32_t> filtered_nodes;
        filtered_nodes.reserve(conn.alt_target_nodes.size());
        for (std::uint32_t node_id : conn.alt_target_nodes)
        {
          if (node_id >= rw_node_present_.size() ||
              !rw_node_present_[node_id])
          {
            continue;
          }
          filtered_nodes.push_back(node_id);
        }
        conn.alt_target_nodes.swap(filtered_nodes);
      }
      int sx = 0;
      int sy = 0;
      int tx = 0;
      int ty = 0;
      if (GetNodeBBoxXY(conn.source_node, &sx, &sy))
      {
        conn.source_bbox_valid = true;
        conn.source_bbox_x = sx;
        conn.source_bbox_y = sy;
      }
      if (GetNodeBBoxXY(conn.target_node, &tx, &ty))
      {
        conn.target_bbox_valid = true;
        conn.target_bbox_x = tx;
        conn.target_bbox_y = ty;
      }
      if (conn.source_bbox_valid && conn.target_bbox_valid)
      {
        int dx = std::abs(sx - tx);
        int dy = std::abs(sy - ty);
        int hpwl = (dx + 1) + (dy + 1);
        if (hpwl >= 0 &&
            hpwl <= static_cast<int>(std::numeric_limits<std::uint16_t>::max()))
        {
          conn.hpwl = static_cast<std::uint16_t>(hpwl);
        }
      }

      if (!info.bbox_valid)
      {
        ++missing_bbox;
        ok = false;
        continue;
      }
      conn.bbox.valid = true;
      conn.bbox.minx = info.bbox_xmin;
      conn.bbox.maxx = info.bbox_xmax;
      conn.bbox.miny = info.bbox_ymin;
      conn.bbox.maxy = info.bbox_ymax;

      conn.prefilled_exclusive_sink =
          (conn.sink_type != LocalSinkType::NONE &&
           conn.alt_target_nodes.empty() &&
           !IsExclusiveSinkDisabled());

      TouchNode(conn.source_node);
      TouchNode(conn.target_node);
      for (std::uint32_t alt_node : conn.alt_target_nodes)
      {
        if (alt_node != kInvalidNodeId)
        {
          TouchNode(alt_node);
        }
      }

      conns_.push_back(std::move(conn));
    }
  }

  std::cout << "[route] connlist rwgraph_conns=1 total=" << total
            << " built=" << conns_.size()
            << " bad_net_id=" << bad_net_id
            << " bad_conn_id=" << bad_conn_id
            << " net_id_mismatch=" << net_id_mismatch
            << " missing_node=" << missing_node
            << " missing_bbox=" << missing_bbox
            << " filtered=" << filtered
            << " net_geom_used=" << net_geom_used
            << " net_geom_missing=" << net_geom_missing
            << "\n";

  if (conns_.empty())
  {
    ok = false;
  }
  return ok;
}

bool RouteEnginePathfinder::LoadRwGraphMaskFile(const std::string &path,
                                                std::string *error)
{
  if (error)
  {
    error->clear();
  }
  if (!rwgraph_loaded_)
  {
    if (error)
    {
      *error = "rwgraph not loaded";
    }
    return false;
  }

  std::ifstream in(path);
  if (!in)
  {
    if (error)
    {
      *error = "failed to open";
    }
    return false;
  }

  const std::size_t node_count = rwgraph_.nodes.size();
  std::vector<std::uint8_t> mask(node_count, 0);
  if (rw_tilewire_to_node_.empty())
  {
    BuildRwTileWireIndex();
  }

  std::string line;
  std::vector<std::string> fields;
  std::size_t total = 0;
  std::size_t parsed = 0;
  std::size_t invalid = 0;
  std::size_t missing_tile = 0;
  std::size_t missing_wire = 0;
  std::size_t missing_node = 0;

  while (std::getline(in, line))
  {
    line = TrimLine(line);
    if (line.empty())
    {
      continue;
    }
    if (line[0] == '#')
    {
      continue;
    }
    ++total;
    if (line.rfind("tile_name", 0) == 0)
    {
      continue;
    }
    SplitCsvLine(line, &fields);
    if (fields.size() < 2)
    {
      ++invalid;
      continue;
    }
    const std::string &tile_name = fields[0];
    if (tile_name.empty())
    {
      ++invalid;
      continue;
    }
    int wire_index = 0;
    if (!ParseInt(fields[1], &wire_index))
    {
      ++invalid;
      continue;
    }
    if (wire_index < 0)
    {
      ++missing_wire;
      continue;
    }
    std::uint32_t node_id = LookupRwTileWireNode(tile_name, wire_index);
    if (node_id == kInvalidNodeId)
    {
      ++missing_node;
      continue;
    }
    if (node_id >= mask.size())
    {
      ++missing_node;
      continue;
    }
    mask[node_id] = 1;
    ++parsed;
  }

  if (parsed == 0)
  {
    std::cout << "[route] rwgraph-mask parsed=0 invalid=" << invalid
              << " missing_tile=" << missing_tile
              << " missing_wire=" << missing_wire
              << " missing_node=" << missing_node
              << " path=" << path << "\n";
    if (error)
    {
      *error = "no entries parsed";
    }
    return false;
  }

  std::size_t present_before = 0;
  std::size_t present_after = 0;
  std::size_t removed = 0;
  std::size_t extra_in_mask = 0;
  for (std::size_t node_id = 0; node_id < rw_node_present_.size(); ++node_id)
  {
    const bool in_rwgraph = (rw_node_present_[node_id] != 0);
    if (in_rwgraph)
    {
      present_before++;
    }
    const bool in_mask = (node_id < mask.size() && mask[node_id] != 0);
    if (in_rwgraph && !in_mask)
    {
      rw_node_present_[node_id] = 0;
      removed++;
      continue;
    }
    if (in_rwgraph && in_mask)
    {
      present_after++;
    }
    else if (!in_rwgraph && in_mask)
    {
      extra_in_mask++;
    }
  }

  std::cout << "[route] rwgraph-mask ok path=" << path
            << " total=" << total
            << " parsed=" << parsed
            << " invalid=" << invalid
            << " missing_tile=" << missing_tile
            << " missing_wire=" << missing_wire
            << " missing_node=" << missing_node
            << " present_before=" << present_before
            << " present_after=" << present_after
            << " removed=" << removed
            << " extra_in_mask=" << extra_in_mask
            << "\n";

  return true;
}

bool RouteEnginePathfinder::BuildRwTileWireIndex()
{
  rw_tilewire_to_node_.clear();
  if (!rwgraph_loaded_ || rwgraph_.tile_names.empty())
  {
    return false;
  }
  rw_tilewire_to_node_.reserve(rwgraph_.nodes.size());
  for (std::size_t i = 0; i < rwgraph_.nodes.size(); ++i)
  {
    const auto &node = rwgraph_.nodes[i];
    if (node.tile_name_idx < 0 ||
        static_cast<std::size_t>(node.tile_name_idx) >= rwgraph_.tile_names.size())
    {
      continue;
    }
    if (node.wire_index < 0)
    {
      continue;
    }
    const std::string &tile_name =
        rwgraph_.tile_names[static_cast<std::size_t>(node.tile_name_idx)];
    if (tile_name.empty())
    {
      continue;
    }
    std::string key = tile_name + "|" + std::to_string(node.wire_index);
    rw_tilewire_to_node_.emplace(std::move(key), static_cast<std::uint32_t>(i));
  }
  return !rw_tilewire_to_node_.empty();
}

std::uint32_t RouteEnginePathfinder::LookupRwTileWireNode(
    const std::string &tile_name,
    int wire_index) const
{
  if (tile_name.empty() || wire_index < 0)
  {
    return kInvalidNodeId;
  }
  std::string key = tile_name + "|" + std::to_string(wire_index);
  auto it = rw_tilewire_to_node_.find(key);
  if (it == rw_tilewire_to_node_.end())
  {
    return kInvalidNodeId;
  }
  return it->second;
}

int RouteEnginePathfinder::GetSlrIdForY(int y) const
{
  if (!rw_hints_ok_)
  {
    return kInvalidSlr;
  }
  if (y < 0)
  {
    return kInvalidSlr;
  }
  if (y >= static_cast<int>(rw_hints_int_y_to_slr_.size()))
  {
    return kInvalidSlr;
  }
  int slr = rw_hints_int_y_to_slr_[y];
  if (slr < 0)
  {
    return kInvalidSlr;
  }
  return slr;
}

int RouteEnginePathfinder::ComputeLagunaDetourX(int child_x,
                                                int sink_x) const
{
  if (!rw_hints_ok_)
  {
    return -1;
  }
  if (child_x < 0)
  {
    return -1;
  }
  if (child_x >= static_cast<int>(rw_hints_next_laguna_column_.size()))
  {
    return -1;
  }
  int next_laguna = rw_hints_next_laguna_column_[child_x];
  int prev_laguna = rw_hints_prev_laguna_column_[child_x];
  int best = std::numeric_limits<int>::max();
  if (next_laguna != std::numeric_limits<int>::max())
  {
    int delta = std::abs(next_laguna - child_x) +
                std::abs(sink_x - next_laguna);
    if (delta < best)
    {
      best = delta;
    }
  }
  if (prev_laguna != std::numeric_limits<int>::min())
  {
    int delta = std::abs(prev_laguna - child_x) +
                std::abs(sink_x - prev_laguna);
    if (delta < best)
    {
      best = delta;
    }
  }
  if (best == std::numeric_limits<int>::max())
  {
    return -1;
  }
  return best;
}

void RouteEnginePathfinder::DumpConnections() const
{
  return;
}

void RouteEnginePathfinder::DumpNodes() const
{
  if (config_.dump_nodes_path.empty())
  {
    return;
  }

  std::ofstream out(config_.dump_nodes_path);
  if (!out)
  {
    std::cout << "[route] ERROR dump_nodes open failed: "
              << config_.dump_nodes_path << "\n";
    return;
  }

  out << "# pres_fac=" << last_iter_pres_fac_
      << " hist_fac=" << last_iter_hist_fac_ << "\n";
  out << "type,net_id,conn_id,step_idx,node_id,occ,cap,same,overuse,present,hist,"
         "tile_x,tile_y,tile_name,wire_index\n";

  std::uint64_t lines = 0;
  const std::uint64_t max_lines = config_.dump_max_lines;

  for (const auto &conn : conns_)
  {
    if (conn.is_direct || conn.node_path.size() <= 1)
    {
      continue;
    }
    int step_idx = 0;
    for (std::uint32_t node_id : conn.node_path)
    {
      if (node_id >= nrs_.size())
      {
        ++step_idx;
        continue;
      }
      std::uint16_t occ = nrs_[node_id].occ;
      std::uint16_t cap = Capacity(node_id);
      std::uint16_t same = CountConnectionsOfUser(node_id, conn.key.net_index);

      int occ_for_present = static_cast<int>(occ);
      if (same > 0 && occ_for_present > 0)
      {
        occ_for_present -= 1;
      }
      int delta = occ_for_present + 1 - static_cast<int>(cap);
      if (delta < 0)
      {
        delta = 0;
      }
      double present = 1.0 + last_iter_pres_fac_ * static_cast<double>(delta);
      double hist = 1.0 + last_iter_hist_fac_ *
                              static_cast<double>(nrs_[node_id].hist);
      int overuse = (occ > cap) ? 1 : 0;

      int tile_x = 0;
      int tile_y = 0;
      bool tile_ok = GetRwNodeTileXY(node_id, &tile_x, &tile_y);
      int tile_name_idx = -1;
      std::string tile_name;
      if (GetRwNodeTileNameIdx(node_id, &tile_name_idx) &&
          tile_name_idx >= 0 &&
          tile_name_idx < static_cast<int>(rwgraph_.tile_names.size()))
      {
        tile_name = rwgraph_.tile_names[static_cast<std::size_t>(tile_name_idx)];
      }
      int wire_index = -1;
      if (rwgraph_loaded_ && node_id < rwgraph_.nodes.size())
      {
        wire_index = rwgraph_.nodes[node_id].wire_index;
      }

      out << "n," << conn.key.net_index << "," << conn.key.stub_index << ","
          << step_idx << "," << node_id << ","
          << occ << "," << cap << "," << same << "," << overuse << ","
          << present << "," << hist << ",";
      if (tile_ok)
      {
        out << tile_x << "," << tile_y << ",";
      }
      else
      {
        out << ",,";
      }
      out << tile_name << "," << wire_index << "\n";

      ++lines;
      if (max_lines != 0 && lines >= max_lines)
      {
        std::cout << "[route] dump_nodes truncated lines=" << lines
                  << " max=" << max_lines << "\n";
        std::cout << "[route] dump_nodes path=" << config_.dump_nodes_path
                  << "\n";
        return;
      }
      ++step_idx;
    }
  }
  std::cout << "[route] dump_nodes path=" << config_.dump_nodes_path
            << " lines=" << lines << "\n";
}

void RouteEnginePathfinder::DumpBBoxCompare(const RoutedConn &conn,
                                            const std::string &path) const
{
  (void)conn;
  (void)path;
  return;
}

bool RouteEnginePathfinder::ComputeTotalWirelength(
    std::uint64_t *out_total_wirelength,
    std::uint64_t *out_total_nodes,
    std::uint64_t *out_total_nets) const
{
  if (!out_total_wirelength)
  {
    return false;
  }
  *out_total_wirelength = 0;
  if (out_total_nodes)
  {
    *out_total_nodes = 0;
  }
  if (out_total_nets)
  {
    *out_total_nets = 0;
  }

  const std::size_t node_count = nrs_.size();
  const std::size_t net_count = net_geoms_.size();
  if (node_count == 0 || net_count == 0)
  {
    return true;
  }

  std::vector<std::vector<const RoutedConn *>> net_conns;
  net_conns.resize(net_count);
  for (const auto &conn : conns_)
  {
    if (conn.node_path.empty())
    {
      continue;
    }
    if (conn.key.net_index >= net_conns.size())
    {
      continue;
    }
    net_conns[conn.key.net_index].push_back(&conn);
  }

  std::vector<std::uint32_t> node_stamp(node_count, 0);
  std::uint32_t stamp = 1;

  for (const auto &net_list : net_conns)
  {
    if (net_list.empty())
    {
      continue;
    }
    if (out_total_nets)
    {
      *out_total_nets += 1;
    }
    if (stamp == 0)
    {
      std::fill(node_stamp.begin(), node_stamp.end(), 0);
      stamp = 1;
    }
    for (const auto *conn : net_list)
    {
      for (std::uint32_t node_id : conn->node_path)
      {
        if (node_id >= node_count)
        {
          continue;
        }
        if (node_stamp[node_id] == stamp)
        {
          continue;
        }
        node_stamp[node_id] = stamp;
        RwRouteNodeInfo info = GetNodeInfo(node_id);
        int len = static_cast<int>(info.length);
        if (len > 0)
        {
          *out_total_wirelength += static_cast<std::uint64_t>(len);
        }
        if (out_total_nodes)
        {
          *out_total_nodes += 1;
        }
      }
    }
    ++stamp;
  }

  return true;
}

// ---------------------------------------------------------------------------
// ComputeNetWirelengths — critical path wirelength proxy
// ---------------------------------------------------------------------------
bool RouteEnginePathfinder::ComputeNetWirelengths(
    std::uint64_t *out_max_net_wl,
    std::uint64_t *out_max_conn_wl,
    std::string *out_max_net_name,
    std::string *out_max_conn_net_name) const
{
  if (out_max_net_wl)
    *out_max_net_wl = 0;
  if (out_max_conn_wl)
    *out_max_conn_wl = 0;
  if (out_max_net_name)
    out_max_net_name->clear();
  if (out_max_conn_net_name)
    out_max_conn_net_name->clear();

  const std::size_t node_count = nrs_.size();
  const std::size_t net_count = net_geoms_.size();
  if (node_count == 0 || net_count == 0)
    return true;

  // Group connections by net
  std::vector<std::vector<const RoutedConn *>> net_conns(net_count);
  for (const auto &conn : conns_)
  {
    if (conn.node_path.empty())
      continue;
    if (conn.key.net_index < net_count)
    {
      net_conns[conn.key.net_index].push_back(&conn);
    }
  }

  // Track max connection wirelength
  std::uint64_t max_conn_wl = 0;
  std::string max_conn_net_name;

  // Per-connection wirelength (sum of node lengths along the path)
  for (const auto &conn : conns_)
  {
    if (conn.node_path.size() <= 1)
      continue;
    std::uint64_t conn_wl = 0;
    for (std::uint32_t node_id : conn.node_path)
    {
      if (node_id < node_count)
      {
        int len = static_cast<int>(node_meta_[node_id].length);
        if (len > 0)
          conn_wl += static_cast<std::uint64_t>(len);
      }
    }
    if (conn_wl > max_conn_wl)
    {
      max_conn_wl = conn_wl;
      max_conn_net_name = conn.net_name;
    }
  }

  // Per-net wirelength (unique node lengths)
  std::vector<std::uint32_t> node_stamp(node_count, 0);
  std::uint32_t stamp = 1;
  std::uint64_t max_net_wl = 0;
  std::string max_net_name;

  // Top-N tracking
  struct NetWL
  {
    std::uint64_t wl;
    std::uint32_t net_idx;
    std::string name;
  };
  std::vector<NetWL> top_nets;
  top_nets.reserve(16);

  for (std::uint32_t net_idx = 0; net_idx < net_count; ++net_idx)
  {
    const auto &conns = net_conns[net_idx];
    if (conns.empty())
      continue;

    if (stamp == 0)
    {
      std::fill(node_stamp.begin(), node_stamp.end(), 0);
      stamp = 1;
    }

    std::uint64_t net_wl = 0;
    for (const auto *conn : conns)
    {
      for (std::uint32_t node_id : conn->node_path)
      {
        if (node_id >= node_count)
          continue;
        if (node_stamp[node_id] == stamp)
          continue;
        node_stamp[node_id] = stamp;
        int len = static_cast<int>(node_meta_[node_id].length);
        if (len > 0)
          net_wl += static_cast<std::uint64_t>(len);
      }
    }
    ++stamp;

    if (net_wl > max_net_wl)
    {
      max_net_wl = net_wl;
      max_net_name = conns[0]->net_name;
    }

    // Maintain top-10
    if (top_nets.size() < 10 || net_wl > top_nets.back().wl)
    {
      top_nets.push_back({net_wl, net_idx, conns[0]->net_name});
      std::sort(top_nets.begin(), top_nets.end(),
                [](const NetWL &a, const NetWL &b)
                { return a.wl > b.wl; });
      if (top_nets.size() > 10)
        top_nets.resize(10);
    }
  }

  // Output results
  std::cout << "[route] net_wirelength max_net_wl=" << max_net_wl
            << " max_net=\"" << max_net_name << "\""
            << " max_conn_wl=" << max_conn_wl
            << " max_conn_net=\"" << max_conn_net_name << "\"\n";

  if (!top_nets.empty())
  {
    std::cout << "[route] top-10 net wirelengths:\n";
    for (std::size_t i = 0; i < top_nets.size(); ++i)
    {
      std::cout << "[route]   #" << (i + 1)
                << " wl=" << top_nets[i].wl
                << " net=\"" << top_nets[i].name << "\"\n";
    }
  }

  if (out_max_net_wl)
    *out_max_net_wl = max_net_wl;
  if (out_max_conn_wl)
    *out_max_conn_wl = max_conn_wl;
  if (out_max_net_name)
    *out_max_net_name = max_net_name;
  if (out_max_conn_net_name)
    *out_max_conn_net_name = max_conn_net_name;
  return true;
}

// ---------------------------------------------------------------------------
// ValidateRoutingSolution — post-route legality check
// ---------------------------------------------------------------------------
bool RouteEnginePathfinder::ValidateRoutingSolution(bool verbose) const
{
  const std::size_t node_count = nrs_.size();
  bool legal = true;
  std::uint32_t unrouted_count = 0;
  std::uint32_t invalid_source_count = 0;
  std::uint32_t invalid_target_count = 0;
  std::uint32_t invalid_edge_count = 0;
  std::uint32_t overlap_node_count = 0;
  std::uint64_t overlap_sum = 0;

  // === Check 1: All non-direct connections have valid paths ===
  for (const auto &conn : conns_)
  {
    if (conn.is_direct || conn.abandoned)
      continue;

    if (conn.node_path.size() <= 1)
    {
      ++unrouted_count;
      if (verbose && unrouted_count <= 5)
      {
        std::cout << "[validate] UNROUTED net=\"" << conn.net_name
                  << "\" key=(net=" << conn.key.net_index
                  << ",stub=" << conn.key.stub_index << ")\n";
      }
      continue;
    }

    // Check source: path[0] should be the source node
    if (conn.source_node != kInvalidNodeId &&
        conn.node_path[0] != conn.source_node)
    {
      ++invalid_source_count;
      if (verbose && invalid_source_count <= 3)
      {
        std::cout << "[validate] BAD_SOURCE net=\"" << conn.net_name
                  << "\" path[0]=" << conn.node_path[0]
                  << " expected=" << conn.source_node << "\n";
      }
    }

    // Check target: path[last] should be a valid target node
    std::uint32_t path_end = conn.node_path.back();
    bool target_ok = (path_end == conn.target_node ||
                      path_end == conn.selected_target_node);
    if (!target_ok)
    {
      for (std::uint32_t alt : conn.alt_target_nodes)
      {
        if (path_end == alt)
        {
          target_ok = true;
          break;
        }
      }
    }
    if (!target_ok)
    {
      ++invalid_target_count;
      if (verbose && invalid_target_count <= 3)
      {
        std::cout << "[validate] BAD_TARGET net=\"" << conn.net_name
                  << "\" path_end=" << path_end
                  << " target=" << conn.target_node
                  << " selected=" << conn.selected_target_node << "\n";
      }
    }

    // Check edge connectivity: each (path[i], path[i+1]) must be a valid edge
    for (std::size_t i = 0; i + 1 < conn.node_path.size(); ++i)
    {
      std::uint32_t from = conn.node_path[i];
      std::uint32_t to = conn.node_path[i + 1];
      if (from >= rwgraph_.edge_offsets.size() ||
          from + 1 >= rwgraph_.edge_offsets.size())
      {
        ++invalid_edge_count;
        continue;
      }
      std::uint32_t edge_begin = rwgraph_.edge_offsets[from];
      std::uint32_t edge_end = rwgraph_.edge_offsets[from + 1];
      bool found = false;
      for (std::uint32_t e = edge_begin; e < edge_end; ++e)
      {
        if (rwgraph_.edge_to[e] == to)
        {
          found = true;
          break;
        }
      }
      if (!found)
      {
        ++invalid_edge_count;
        if (verbose && invalid_edge_count <= 3)
        {
          std::cout << "[validate] BAD_EDGE net=\"" << conn.net_name
                    << "\" step " << i << ": " << from << " -> " << to
                    << " (not in rwgraph adjacency)\n";
        }
      }
    }
  }

  // === Check 2: Rebuild occupancy from scratch and check for overlaps ===
  // Count unique (node, net) pairs from all connection paths
  std::unordered_map<std::uint64_t, std::uint16_t> rebuilt_users;
  std::vector<std::uint16_t> rebuilt_occ(node_count, 0);

  for (const auto &conn : conns_)
  {
    if (conn.node_path.size() <= 1)
      continue;
    for (std::size_t i = 1; i < conn.node_path.size(); ++i)
    {
      std::uint32_t node = conn.node_path[i];
      if (node >= node_count)
        continue;
      std::uint64_t key = (static_cast<std::uint64_t>(node) << 32) |
                          static_cast<std::uint64_t>(conn.key.net_index);
      auto it = rebuilt_users.find(key);
      if (it == rebuilt_users.end())
      {
        rebuilt_users[key] = 1;
        rebuilt_occ[node] += 1;
      }
    }
  }

  for (std::uint32_t node = 0; node < node_count; ++node)
  {
    if (rebuilt_occ[node] > 1)
    {
      ++overlap_node_count;
      overlap_sum += (rebuilt_occ[node] - 1);
      if (verbose && overlap_node_count <= 5)
      {
        std::cout << "[validate] OVERLAP node=" << node
                  << " occ=" << rebuilt_occ[node]
                  << " (capacity=1)\n";
      }
    }
  }

  // === Check 3: Verify incrementally-maintained occ matches rebuilt occ ===
  std::uint32_t occ_mismatch_count = 0;
  for (std::uint32_t node = 0; node < node_count; ++node)
  {
    if (nrs_[node].occ != rebuilt_occ[node])
    {
      ++occ_mismatch_count;
      if (verbose && occ_mismatch_count <= 3)
      {
        std::cout << "[validate] OCC_MISMATCH node=" << node
                  << " incremental=" << nrs_[node].occ
                  << " rebuilt=" << rebuilt_occ[node] << "\n";
      }
    }
  }

  // === Summary ===
  if (unrouted_count > 0)
    legal = false;
  if (overlap_node_count > 0)
    legal = false;
  if (invalid_edge_count > 0)
    legal = false;

  std::cout << "[validate] result=" << (legal ? "LEGAL" : "ILLEGAL")
            << " unrouted=" << unrouted_count
            << " overlaps=" << overlap_node_count
            << " overlap_sum=" << overlap_sum
            << " bad_source=" << invalid_source_count
            << " bad_target=" << invalid_target_count
            << " bad_edge=" << invalid_edge_count
            << " occ_mismatch=" << occ_mismatch_count
            << "\n";

  if (!legal && verbose)
  {
    std::cout << "[validate] WARNING: routing solution is NOT legal!\n";
    if (unrouted_count > 0)
      std::cout << "[validate]   - " << unrouted_count << " connections have no route\n";
    if (overlap_node_count > 0)
      std::cout << "[validate]   - " << overlap_node_count
                << " nodes used by multiple nets (total excess=" << overlap_sum << ")\n";
    if (invalid_edge_count > 0)
      std::cout << "[validate]   - " << invalid_edge_count
                << " path steps use invalid edges (not in rwgraph)\n";
  }

  return legal;
}

void RouteEnginePathfinder::DumpNodeUsers() const
{
  return;
}

void RouteEnginePathfinder::DumpNodeConnections() const
{
  return;
}

void RouteEnginePathfinder::DumpAltSinkChoices() const
{
  return;
}

void RouteEnginePathfinder::DumpLocalTileUsage(
    const std::string &nodes_path) const
{
  (void)nodes_path;
  return;
}

bool RouteEnginePathfinder::WriteRouteOut(const std::string &path,
                                          std::uint32_t *out_ok,
                                          std::uint32_t *out_fail) const
{
  if (out_ok)
  {
    *out_ok = 0;
  }
  if (out_fail)
  {
    *out_fail = 0;
  }
  if (path.empty())
  {
    return true;
  }

  std::ofstream out(path);
  if (!out)
  {
    std::cout << "[route] ERROR route_out open failed: " << path << "\n";
    return false;
  }

  out << "type,net_id,conn_id,step_count,step_idx,from_node,to_node,selected_node,selected_is_alt\n";

  // ---- Tree merge: build a single-predecessor tree per net ----
  // For each net, compute tree_parent[node] = predecessor node.
  // The first connection's path defines the trunk; subsequent connections
  // share existing edges and only add new branches.
  // This resolves intra-net conflicts where two connections reach the same
  // node from different directions (only the first predecessor is kept).

  // Step 1: Group connection indices by net_index
  std::unordered_map<std::uint32_t, std::vector<std::size_t>> net_conn_indices;
  for (std::size_t i = 0; i < conns_.size(); ++i)
  {
    const auto &conn = conns_[i];
    if (conn.node_path.size() > 1)
    {
      net_conn_indices[conn.key.net_index].push_back(i);
    }
  }

  // Step 2: Build tree_parent per net, rewrite connection paths using tree
  struct TreeMergedConn
  {
    std::vector<std::uint32_t> merged_path;
  };
  std::vector<TreeMergedConn> merged(conns_.size());

  std::uint64_t tree_merge_conflicts = 0;

  for (auto &[net_id, indices] : net_conn_indices)
  {
    // Build tree: node → parent (unique predecessor)
    std::unordered_map<std::uint32_t, std::uint32_t> tree_parent;

    for (std::size_t conn_idx : indices)
    {
      const auto &conn = conns_[conn_idx];
      const auto &np = conn.node_path;
      for (std::size_t j = 0; j + 1 < np.size(); ++j)
      {
        std::uint32_t from = np[j];
        std::uint32_t to = np[j + 1];
        auto it = tree_parent.find(to);
        if (it == tree_parent.end())
        {
          tree_parent[to] = from;
        }
        else if (it->second != from)
        {
          ++tree_merge_conflicts;
        }
      }
    }

    // For each connection, rebuild path using tree_parent edges
    for (std::size_t conn_idx : indices)
    {
      const auto &conn = conns_[conn_idx];
      const auto &np = conn.node_path;

      std::vector<std::uint32_t> tree_path;
      tree_path.reserve(np.size());

      std::uint32_t sink = np.back();
      std::uint32_t source = np.front();
      tree_path.push_back(sink);
      std::uint32_t current = sink;
      std::size_t max_depth = np.size() * 2;
      std::size_t depth = 0;
      while (current != source && depth < max_depth)
      {
        auto it = tree_parent.find(current);
        if (it == tree_parent.end())
        {
          break;
        }
        current = it->second;
        tree_path.push_back(current);
        ++depth;
      }
      std::reverse(tree_path.begin(), tree_path.end());
      merged[conn_idx].merged_path = std::move(tree_path);
    }
  }

  if (tree_merge_conflicts > 0)
  {
    std::cout << "[route] tree_merge: resolved " << tree_merge_conflicts
              << " intra-net predecessor conflicts\n";
  }

  // ---- Write route_out using tree-merged paths ----
  std::uint32_t routed = 0;
  std::uint32_t unrouted = 0;
  std::uint64_t total_steps = 0;

  for (std::size_t ci = 0; ci < conns_.size(); ++ci)
  {
    const auto &conn = conns_[ci];
    const auto &write_path = merged[ci].merged_path.size() > 1
                                 ? merged[ci].merged_path
                                 : conn.node_path;
    int step_count = 0;
    if (write_path.size() > 1)
    {
      step_count = static_cast<int>(write_path.size() - 1);
    }
    int selected_node = (conn.selected_target_node == kInvalidNodeId)
                            ? -1
                            : static_cast<int>(conn.selected_target_node);
    int selected_is_alt = conn.selected_target_is_alt ? 1 : 0;
    out << "c," << conn.key.net_index << "," << conn.key.stub_index << ","
        << step_count << ",-1,,,"
        << selected_node << "," << selected_is_alt << "\n";

    if (step_count == 0)
    {
      ++unrouted;
      continue;
    }
    ++routed;

    for (int i = 0; i < step_count; ++i)
    {
      std::uint32_t from_node = write_path[static_cast<std::size_t>(i)];
      std::uint32_t to_node = write_path[static_cast<std::size_t>(i + 1)];
      out << "p," << conn.key.net_index << "," << conn.key.stub_index << ","
          << step_count << "," << i << ","
          << from_node << "," << to_node << ",,\n";
      ++total_steps;
    }
  }

  std::cout << "[route] route_out path=" << path
            << " conns=" << conns_.size()
            << " routed=" << routed
            << " unrouted=" << unrouted
            << " steps=" << total_steps << "\n";
  if (out_ok)
  {
    *out_ok = routed;
  }
  if (out_fail)
  {
    *out_fail = unrouted;
  }
  return true;
}

bool RouteEnginePathfinder::InitFixedResources(FixedScanStats *out_stats, std::string *out_reason)
{
  if (out_stats)
  {
    *out_stats = FixedScanStats();
  }
  if (out_reason)
  {
    *out_reason = "disabled";
  }
  return true;
}

bool RouteEnginePathfinder::BuildConnList()
{
  conns_.clear();
  if (config_.rwgraph_conns_path.empty())
  {
    std::cout << "[route] ERROR rwgraph-conns path is empty; refusing fallback\n";
    return false;
  }
  const bool rwgraph_conns_ok = LoadRwGraphConnsIfNeeded();
  if (!rwgraph_conns_ok)
  {
    std::cout << "[route] ERROR rwgraph-conns load failed; refusing fallback\n";
    return false;
  }
  if (!BuildConnListFromRwGraphConns())
  {
    std::cout << "[route] ERROR rwgraph-conns build failed; refusing fallback\n";
    return false;
  }

  for (const auto &conn : conns_)
  {
    if (!conn.bbox.valid)
    {
      std::cout << "[route] ERROR conn bbox missing; Java must supply bbox for all connections\n";
      return false;
    }
  }

  std::size_t node_count = rwgraph_.nodes.size();
  endpoint_nodes_.assign(node_count, 0);
  for (const auto &conn : conns_)
  {
    if (!conn.endpoint_ok || conn.is_direct)
    {
      continue;
    }
    if (conn.source_node < endpoint_nodes_.size())
    {
      endpoint_nodes_[conn.source_node] = 1;
    }
    if (conn.target_node < endpoint_nodes_.size())
    {
      endpoint_nodes_[conn.target_node] = 1;
    }
    for (std::uint32_t alt_node : conn.alt_target_nodes)
    {
      if (alt_node < endpoint_nodes_.size())
      {
        endpoint_nodes_[alt_node] = 1;
      }
    }
  }
  sink_nodes_.assign(node_count, 0);
  std::size_t exclusive_sink_nodes = 0;
  if (!IsExclusiveSinkDisabled())
  {
    for (const auto &conn : conns_)
    {
      if (!conn.endpoint_ok || conn.is_direct)
      {
        continue;
      }
      if (conn.sink_type == LocalSinkType::NONE)
      {
        continue;
      }
      if (conn.target_node >= sink_nodes_.size())
      {
        continue;
      }
      if (!sink_nodes_[conn.target_node])
      {
        sink_nodes_[conn.target_node] = 1;
        exclusive_sink_nodes += 1;
      }
      for (std::uint32_t alt_node : conn.alt_target_nodes)
      {
        if (alt_node >= sink_nodes_.size())
        {
          continue;
        }
        if (!sink_nodes_[alt_node])
        {
          sink_nodes_[alt_node] = 1;
          exclusive_sink_nodes += 1;
        }
      }
    }
  }
  std::cout << "[route] exclusive_sink_filter_enabled="
            << (IsExclusiveSinkDisabled() ? 0 : 1)
            << " exclusive_sink_nodes=" << exclusive_sink_nodes << "\n";

  std::size_t prefill_exclusive_sinks = 0;
  if (!IsExclusiveSinkDisabled())
  {
    for (const auto &conn : conns_)
    {
      if (!conn.endpoint_ok || conn.is_direct)
      {
        continue;
      }
      if (conn.sink_type == LocalSinkType::NONE ||
          !conn.prefilled_exclusive_sink)
      {
        continue;
      }
      if (conn.target_node >= nrs_.size())
      {
        continue;
      }
      IncUser(conn.target_node, conn.key.net_index);
      prefill_exclusive_sinks += 1;
    }
  }
  if (prefill_exclusive_sinks != 0)
  {
    std::cout << "[route] prefill_exclusive_sinks="
              << prefill_exclusive_sinks << "\n";
  }

  ReserveVersalCtrlUphillNodes();

  BuildNodeEdgeAllowed();
  if (!conns_.empty())
  {
    std::size_t reserve_hint = conns_.size() * 4;
    user_counts_.Reserve(reserve_hint);
  }
  if (config_.sort_connections)
  {
    std::stable_sort(conns_.begin(), conns_.end(),
                     [](const RoutedConn &a, const RoutedConn &b)
                     {
                       if (a.fanout != b.fanout)
                       {
                         return a.fanout > b.fanout;
                       }
                       if (a.hpwl != b.hpwl)
                       {
                         return a.hpwl < b.hpwl;
                       }
                       return false;
                     });
  }

  std::size_t log_limit = std::min<std::size_t>(5, conns_.size());
  for (std::size_t i = 0; i < log_limit; ++i)
  {
    const auto &conn = conns_[i];
    std::cout << "[route] pf order i=" << i
              << " net=" << conn.net_name
              << " key=(net=" << conn.key.net_index
              << ",stub=" << conn.key.stub_index
              << ") fanout=" << conn.fanout
              << " hpwl=" << static_cast<unsigned int>(conn.hpwl)
              << " endpoint_ok=" << (conn.endpoint_ok ? 1 : 0)
              << "\n";
  }
  return true;
}

void RouteEnginePathfinder::ReserveVersalCtrlUphillNodes()
{
  return;
}

std::uint16_t RouteEnginePathfinder::Capacity(std::uint32_t node_id) const
{
  (void)node_id;
  return 1;
}

std::uint16_t RouteEnginePathfinder::CountConnectionsOfUser(
    std::uint32_t node_id,
    std::uint32_t net_index) const
{
  if (node_id >= nrs_.size())
  {
    return 0;
  }
  // Optimization: if total occupancy is 0, no net uses this node
  if (nrs_[node_id].occ == 0)
  {
    return 0;
  }
  std::uint64_t key = MakeUserKey(node_id, net_index);
  return user_counts_.Get(key);
}

void RouteEnginePathfinder::IncUser(std::uint32_t node_id,
                                    std::uint32_t net_index)
{
  if (node_id >= nrs_.size())
  {
    return;
  }
  std::uint64_t key = MakeUserKey(node_id, net_index);
  bool inserted = user_counts_.Inc(key);
  if (inserted && nrs_[node_id].occ < std::numeric_limits<std::uint16_t>::max())
  {
    nrs_[node_id].occ += 1;
  }
}

void RouteEnginePathfinder::DecUser(std::uint32_t node_id,
                                    std::uint32_t net_index)
{
  if (node_id >= nrs_.size())
  {
    return;
  }
  std::uint64_t key = MakeUserKey(node_id, net_index);
  bool removed = user_counts_.Dec(key);
  if (removed && nrs_[node_id].occ > 0)
  {
    nrs_[node_id].occ -= 1;
  }
}

void RouteEnginePathfinder::BuildNodeEdgeAllowed()
{
  std::size_t node_count = rwgraph_.nodes.size();
  node_edge_allowed_bits_.clear();
  node_edge_block_reason_.clear();
  prefilter_total_ = 0;
  prefilter_tile_ = 0;
  prefilter_pinfeed_ = 0;
  prefilter_uturn_ = 0;
  prefilter_inaccessible_ = 0;
  prefilter_other_ = 0;
  if (!rwgraph_loaded_ || rw_node_present_.empty())
  {
    return;
  }
  const std::size_t word_count = (node_count + 63) >> 6;
  node_edge_allowed_bits_.assign(word_count, ~0ULL);
  if (word_count != 0 && (node_count & 63))
  {
    node_edge_allowed_bits_[word_count - 1] &=
        ((1ULL << (node_count & 63)) - 1);
  }
  node_edge_block_reason_.assign(node_count, 0);
  for (std::size_t node_id = 0; node_id < node_count; ++node_id)
  {
    if (node_id >= rw_node_present_.size() || !rw_node_present_[node_id])
    {
      const std::size_t word = node_id >> 6;
      const std::uint64_t mask = (1ULL << (node_id & 63));
      if (word < node_edge_allowed_bits_.size())
      {
        node_edge_allowed_bits_[word] &= ~mask;
      }
      node_edge_block_reason_[node_id] = 5;
      prefilter_other_ += 1;
      prefilter_total_ += 1;
    }
  }
}

void RouteEnginePathfinder::BuildNodeNameCache()
{
  const std::size_t node_count = rwgraph_.nodes.size();
  node_name_x_.assign(node_count, 0);
  node_name_y_.assign(node_count, 0);
  node_name_xy_ok_.assign(node_count, 0);
  for (std::uint32_t node_id = 0; node_id < node_count; ++node_id)
  {
    const auto &node = rwgraph_.nodes[node_id];
    int x = node.tile_x;
    int y = node.tile_y;
    bool ok = (x >= 0 && y >= 0);
    if (!ok && node.tile_name_idx >= 0 &&
        static_cast<std::size_t>(node.tile_name_idx) < rwgraph_.tile_names.size())
    {
      const std::string &name = rwgraph_.tile_names[static_cast<std::size_t>(node.tile_name_idx)];
      ok = ParseTileNameXY(name, &x, &y);
    }
    if (!ok)
    {
      continue;
    }
    node_name_x_[node_id] = ClampI16(x);
    node_name_y_[node_id] = ClampI16(y);
    node_name_xy_ok_[node_id] = 1;
  }
}

void RouteEnginePathfinder::BuildTileNameRank()
{
  tile_name_rank_.clear();
  tile_name_rank_invalid_ = -1;
  if (rwgraph_.tile_names.empty())
  {
    return;
  }
  const std::size_t count = rwgraph_.tile_names.size();
  tile_name_rank_.assign(count, 0);
  std::vector<std::size_t> order(count);
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(),
            [&](std::size_t a, std::size_t b)
            {
              return rwgraph_.tile_names[a] < rwgraph_.tile_names[b];
            });
  int rank = 0;
  for (std::size_t i = 0; i < order.size(); ++i)
  {
    const std::size_t idx = order[i];
    const std::string &name = rwgraph_.tile_names[idx];
    if (i > 0)
    {
      const std::string &prev = rwgraph_.tile_names[order[i - 1]];
      if (name != prev)
      {
        rank += 1;
      }
    }
    tile_name_rank_[idx] = rank;
    if (name.empty())
    {
      tile_name_rank_invalid_ = rank;
    }
  }
}

void RouteEnginePathfinder::BuildNodeIntNameCache()
{
  const std::size_t node_count = rwgraph_.nodes.size();
  node_int_x_.assign(node_count, 0);
  node_int_y_.assign(node_count, 0);
  node_int_xy_ok_.assign(node_count, 0);
  for (std::uint32_t node_id = 0; node_id < node_count; ++node_id)
  {
    const auto &node = rwgraph_.nodes[node_id];
    int x = node.tile_x;
    int y = node.tile_y;
    bool ok = (x >= 0 && y >= 0);
    if (!ok && node_name_xy_ok_.size() > node_id && node_name_xy_ok_[node_id])
    {
      x = node_name_x_[node_id];
      y = node_name_y_[node_id];
      ok = true;
    }
    if (!ok)
    {
      x = node.end_x;
      y = node.end_y;
      ok = (x >= 0 && y >= 0);
    }
    if (!ok)
    {
      continue;
    }
    node_int_x_[node_id] = ClampI16(x);
    node_int_y_[node_id] = ClampI16(y);
    node_int_xy_ok_[node_id] = 1;
  }
}

void RouteEnginePathfinder::BuildNodeSlrCache()
{
  const std::size_t node_count = rwgraph_.nodes.size();
  node_end_slr_.assign(node_count, -1);
  node_name_slr_.assign(node_count, -1);
  if (!rw_hints_ok_)
  {
    return;
  }
  for (std::uint32_t node_id = 0; node_id < node_count; ++node_id)
  {
    int end_x = 0;
    int end_y = 0;
    if (GetNodeEndXY(node_id, &end_x, &end_y))
    {
      int slr = GetSlrIdForY(end_y);
      if (slr >= 0)
      {
        node_end_slr_[node_id] = static_cast<int16_t>(slr);
      }
    }
  }
  const std::size_t name_size = node_name_xy_ok_.size();
  for (std::uint32_t node_id = 0; node_id < name_size; ++node_id)
  {
    int slr = kInvalidSlr;
    if (node_id < node_int_xy_ok_.size() && node_int_xy_ok_[node_id])
    {
      slr = GetSlrIdForY(static_cast<int>(node_int_y_[node_id]));
    }
    else if (node_name_xy_ok_[node_id])
    {
      slr = GetSlrIdForY(static_cast<int>(node_name_y_[node_id]));
    }
    if (slr >= 0)
    {
      node_name_slr_[node_id] = static_cast<int16_t>(slr);
    }
  }
}

void RouteEnginePathfinder::BuildNodeMetaCache()
{
  const std::size_t node_count = rwgraph_.nodes.size();
  // Default-initialize all entries.
  NodeMeta default_meta{};
  default_meta.base_cost = 0.4f;
  default_meta.delay = 0.0f;
  default_meta.end_x = 0;
  default_meta.end_y = 0;
  default_meta.begin_x = 0;
  default_meta.begin_y = 0;
  default_meta.length = 0;
  default_meta.intent = static_cast<std::int16_t>(-1);
  default_meta.tile_type_id = kInvalidNodeId;
  default_meta.type = static_cast<std::uint8_t>(RwRouteNodeType::NON_LOCAL);
  default_meta.local_type = static_cast<std::uint8_t>(LocalType::NONE);
  default_meta.flags = 0;
  default_meta.padding_ = 0;
  default_meta.tile_rank = static_cast<std::int16_t>(tile_name_rank_invalid_);
  default_meta.wire_index = -1;
  for (auto &nd : node_data_)
    nd.meta = default_meta;
  RebuildNodeViews();

  for (std::uint32_t node_id = 0; node_id < node_count; ++node_id)
  {
    const auto &node = rwgraph_.nodes[node_id];
    RwRouteNodeType type = static_cast<RwRouteNodeType>(node.type);
    if (node_id < node_type_override_.size() && node_type_override_[node_id] >= 0)
    {
      type = static_cast<RwRouteNodeType>(node_type_override_[node_id]);
    }
    const RwRouteIntentKind intent =
        JavaIntentToRwRouteIntentKind(node.intent);
    const LocalType local_type = NodeTypeToLocalType(type);

    NodeMeta &m = node_meta_[node_id];
    m.type = static_cast<std::uint8_t>(type);
    m.local_type = static_cast<std::uint8_t>(local_type);
    m.intent = static_cast<std::int16_t>(intent); // store mapped C++ enum value
    m.end_x = ClampI16(node.end_x);
    m.end_y = ClampI16(node.end_y);
    m.begin_x = ClampI16(node.begin_x);
    m.begin_y = ClampI16(node.begin_y);
    m.length = ClampI16(node.length);
    m.base_cost = node.base_cost;
    m.delay = node.delay;
    m.tile_type_id =
        (node.tile_type >= 0) ? static_cast<std::uint32_t>(node.tile_type)
                              : kInvalidNodeId;
    m.flags = ComputeNodeMetaFlags(type, intent);
  }
}

void RouteEnginePathfinder::UpdateNodeMetaType(std::uint32_t node_id,
                                               RwRouteNodeType type)
{
  if (node_id >= node_meta_.size())
  {
    return;
  }
  NodeMeta &m = node_meta_[node_id];
  m.type = static_cast<std::uint8_t>(type);
  m.local_type = static_cast<std::uint8_t>(NodeTypeToLocalType(type));
  RwRouteIntentKind intent = RwRouteIntentKind::UNKNOWN;
  if (m.intent >= 0)
  {
    intent = static_cast<RwRouteIntentKind>(m.intent);
  }
  m.flags = ComputeNodeMetaFlags(type, intent);
}

RwRouteNodeInfo RouteEnginePathfinder::GetNodeInfo(std::uint32_t node_id) const
{
  RwRouteNodeInfo info;
  if (!rwgraph_loaded_ || node_id >= rwgraph_.nodes.size())
  {
    return info;
  }
  if (node_id < node_meta_.size())
  {
    const NodeMeta &m = node_meta_[node_id];
    info.type = static_cast<RwRouteNodeType>(m.type);
    info.local_type = static_cast<LocalType>(m.local_type);
    info.intent_code = m.intent;
    if (info.intent_code >= 0)
    {
      info.intent = static_cast<RwRouteIntentKind>(info.intent_code);
    }
    info.end_x = m.end_x;
    info.end_y = m.end_y;
    info.begin_x = m.begin_x;
    info.begin_y = m.begin_y;
    info.length = m.length;
    info.base_cost = m.base_cost;
    info.delay = m.delay;
    info.base_tile_id = kInvalidNodeId;
    info.base_tile_type_id = m.tile_type_id;
    return info;
  }

  // Fallback for early initialization phases before cache is built.
  const auto &node = rwgraph_.nodes[node_id];
  int override_type = -1;
  if (node_id < node_type_override_.size())
  {
    override_type = node_type_override_[node_id];
  }
  info.type = (override_type >= 0)
                  ? static_cast<RwRouteNodeType>(override_type)
                  : static_cast<RwRouteNodeType>(node.type);
  info.local_type = NodeTypeToLocalType(info.type);
  info.intent = static_cast<RwRouteIntentKind>(node.intent);
  info.intent_code = node.intent;
  info.end_x = ClampI16(node.end_x);
  info.end_y = ClampI16(node.end_y);
  info.begin_x = ClampI16(node.begin_x);
  info.begin_y = ClampI16(node.begin_y);
  info.length = ClampI16(node.length);
  info.base_cost = node.base_cost;
  info.delay = node.delay;
  info.base_tile_id = kInvalidNodeId;
  info.base_tile_type_id =
      (node.tile_type >= 0) ? static_cast<std::uint32_t>(node.tile_type)
                            : kInvalidNodeId;
  return info;
}

RwRouteNodeType RouteEnginePathfinder::GetNodeType(std::uint32_t node_id) const
{
  if (!rwgraph_loaded_ || node_id >= rwgraph_.nodes.size())
  {
    return RwRouteNodeType::NON_LOCAL;
  }
  if (node_id < node_meta_.size())
  {
    return static_cast<RwRouteNodeType>(node_meta_[node_id].type);
  }
  int override_type = -1;
  if (node_id < node_type_override_.size())
  {
    override_type = node_type_override_[node_id];
  }
  if (override_type >= 0)
  {
    return static_cast<RwRouteNodeType>(override_type);
  }
  return static_cast<RwRouteNodeType>(rwgraph_.nodes[node_id].type);
}

LocalType RouteEnginePathfinder::GetLocalType(std::uint32_t node_id) const
{
  if (node_id < node_meta_.size())
  {
    return static_cast<LocalType>(node_meta_[node_id].local_type);
  }
  return NodeTypeToLocalType(GetNodeType(node_id));
}

void RouteEnginePathfinder::ForceNodeType(std::uint32_t node_id,
                                          RwRouteNodeType type)
{
  if (node_id >= node_type_override_.size())
  {
    return;
  }
  node_type_override_[node_id] = static_cast<int>(type);
  UpdateNodeMetaType(node_id, type);
}

void RouteEnginePathfinder::TouchNode(std::uint32_t node_id)
{
  (void)node_id;
}

void RouteEnginePathfinder::LoadExclusiveSinkAllowlist()
{
  excl_allowlist_enabled_ = false;
  excl_allowlist_key_set_ = false;
  excl_allowlist_net_ = kInvalidNetIndex;
  excl_allowlist_stub_ = kInvalidNetIndex;
  excl_allowlist_.clear();
  excl_allowlist_path_.clear();

  std::string path;
  if (!GetEnvStr("ETROUTE_PF_EXCL_ALLOWLIST_PATH", &path))
  {
    return;
  }
  excl_allowlist_path_ = path;
  std::ifstream in(path);
  if (!in)
  {
    std::cout << "[route] excl_allowlist open failed: " << path << "\n";
    return;
  }
  std::string line;
  while (std::getline(in, line))
  {
    if (line.find("filter=exclusive_sink") == std::string::npos)
    {
      continue;
    }
    std::size_t pos = line.find("edge to=node ");
    if (pos == std::string::npos)
    {
      continue;
    }
    pos += std::strlen("edge to=node ");
    if (pos >= line.size())
    {
      continue;
    }
    std::size_t end = line.find(',', pos);
    if (end == std::string::npos)
    {
      end = line.find(' ', pos);
    }
    if (end == std::string::npos)
    {
      end = line.size();
    }
    if (end <= pos)
    {
      continue;
    }
    std::string name = line.substr(pos, end - pos);
    if (!name.empty())
    {
      excl_allowlist_.insert(name);
    }
  }
  if (excl_allowlist_.empty())
  {
    std::cout << "[route] excl_allowlist empty path=" << path << "\n";
    return;
  }
  std::uint32_t allow_net = kInvalidNetIndex;
  std::uint32_t allow_stub = kInvalidNetIndex;
  if (GetEnvU32("ETROUTE_PF_EXCL_ALLOWLIST_NET", &allow_net) &&
      GetEnvU32("ETROUTE_PF_EXCL_ALLOWLIST_STUB", &allow_stub))
  {
    excl_allowlist_key_set_ = true;
    excl_allowlist_net_ = allow_net;
    excl_allowlist_stub_ = allow_stub;
  }
  excl_allowlist_enabled_ = true;
  std::cout << "[route] excl_allowlist loaded count="
            << excl_allowlist_.size()
            << " path=" << path;
  if (excl_allowlist_key_set_)
  {
    std::cout << " key=(net=" << excl_allowlist_net_
              << ",stub=" << excl_allowlist_stub_ << ")";
  }
  std::cout << "\n";
}

bool RouteEnginePathfinder::IsInaccessibleNode(std::uint32_t node_id) const
{
  RwRouteNodeType type =
      const_cast<RouteEnginePathfinder *>(this)->GetNodeType(node_id);
  return type == RwRouteNodeType::INACCESSIBLE;
}

bool RouteEnginePathfinder::IsCtrlSinkNode(std::uint32_t node_id) const
{
  if (node_id == kInvalidNodeId)
  {
    return false;
  }
  RwRouteNodeInfo info = GetNodeInfo(node_id);
  return info.intent == RwRouteIntentKind::NODE_CLE_CTRL ||
         info.intent == RwRouteIntentKind::NODE_INTF_CTRL;
}

bool RouteEnginePathfinder::IsExclusiveSinkNode(std::uint32_t node_id) const
{
  if (node_id == kInvalidNodeId)
  {
    return false;
  }
  return RwIsAnyExclusiveSink(GetNodeType(node_id));
}

bool RouteEnginePathfinder::AllowLocalAccess(const RoutedConn &conn,
                                             std::uint32_t node_id) const
{
  return AllowLocalAccessImpl(conn, node_id, config_.filter_local_access);
}

bool RouteEnginePathfinder::AllowLocalAccessImpl(const RoutedConn &conn,
                                                 std::uint32_t node_id,
                                                 bool filter_enabled) const
{
  if (!filter_enabled)
  {
    return true;
  }
  if (node_id == kInvalidNodeId ||
      conn.target_node == kInvalidNodeId)
  {
    return true;
  }
  RwRouteNodeInfo child = GetNodeInfo(node_id);
  RwRouteNodeInfo sink = GetNodeInfo(conn.target_node);
  return AllowLocalAccessWithNodeInfo(conn,
                                      node_id,
                                      child,
                                      sink,
                                      filter_enabled);
}

bool RouteEnginePathfinder::AllowLocalAccessWithNodeInfo(
    const RoutedConn &conn,
    std::uint32_t node_id,
    const RwRouteNodeInfo &child,
    const RwRouteNodeInfo &sink,
    bool filter_enabled) const
{
  if (!filter_enabled)
  {
    return true;
  }
  if (node_id == kInvalidNodeId ||
      conn.target_node == kInvalidNodeId)
  {
    return true;
  }

  if (!RwIsAnyLocal(child.type) || config_.lut_routethru)
  {
    return true;
  }
  if (!RwIsAnyExclusiveSink(sink.type))
  {
    return true;
  }

  int child_x = 0;
  int child_y = 0;
  bool child_tile_ok = GetNodeTileXY(node_id, &child_x, &child_y);
  if (!child_tile_ok)
  {
    child_x = static_cast<int>(child.begin_x);
    child_y = static_cast<int>(child.begin_y);
  }
  int sink_x = 0;
  int sink_y = 0;
  bool sink_tile_ok = GetNodeTileXY(conn.target_node, &sink_x, &sink_y);
  if (!sink_tile_ok)
  {
    sink_x = static_cast<int>(sink.begin_x);
    sink_y = static_cast<int>(sink.begin_y);
  }

  if (conn.is_cross_slr && rw_hints_ok_)
  {
    int child_slr = GetSlrIdForY(child_tile_ok
                                     ? child_y
                                     : static_cast<int>(child.end_y));
    int sink_slr = GetSlrIdForY(sink_tile_ok
                                    ? sink_y
                                    : static_cast<int>(sink.end_y));
    if (child_slr >= 0 && sink_slr >= 0 && child_slr != sink_slr)
    {
      if (child_x >= 0 &&
          child_x < static_cast<int>(rw_hints_next_laguna_column_.size()) &&
          rw_hints_next_laguna_column_[child_x] == child_x)
      {
        return true;
      }
    }
  }

  bool at_sink_tile = (child_x == sink_x && child_y == sink_y);
  switch (sink.type)
  {
  case RwRouteNodeType::EXCLUSIVE_SINK_EAST:
    if (child.type == RwRouteNodeType::LOCAL_WEST ||
        child.type == RwRouteNodeType::LOCAL_RESERVED)
    {
      return false;
    }
    break;
  case RwRouteNodeType::EXCLUSIVE_SINK_WEST:
    if (child.type == RwRouteNodeType::LOCAL_EAST ||
        child.type == RwRouteNodeType::LOCAL_RESERVED)
    {
      return false;
    }
    break;
  case RwRouteNodeType::EXCLUSIVE_SINK_BOTH:
    if (rwgraph_is_versal_)
    {
      if (at_sink_tile)
      {
        if (child.type != RwRouteNodeType::LOCAL_RESERVED)
        {
          return false;
        }
      }
      else
      {
        if (child_y != sink_y || std::abs(child_x - sink_x) > 1)
        {
          return false;
        }
        if (rwgraph_int_tile_type_ >= 0 &&
            static_cast<int>(child.base_tile_type_id) != rwgraph_int_tile_type_)
        {
          return false;
        }
        if (!(child.intent == RwRouteIntentKind::NODE_INODE ||
              child.intent == RwRouteIntentKind::NODE_PINBOUNCE))
        {
          return false;
        }
        return true;
      }
    }
    else
    {
      if (!at_sink_tile)
      {
        return false;
      }
      if (child.type != RwRouteNodeType::LOCAL_BOTH)
      {
        return false;
      }
    }
    break;
  default:
    break;
  }

  if (at_sink_tile)
  {
    return true;
  }

  if (rwgraph_is_versal_)
  {
    switch (child.intent)
    {
    case RwRouteIntentKind::NODE_INODE:
      return false;
    case RwRouteIntentKind::NODE_CLE_BNODE:
    case RwRouteIntentKind::NODE_INTF_BNODE:
    case RwRouteIntentKind::NODE_CLE_CNODE:
    case RwRouteIntentKind::NODE_INTF_CNODE:
      return (child_y == sink_y && child.end_x == sink_x);
    case RwRouteIntentKind::NODE_PINBOUNCE:
    case RwRouteIntentKind::NODE_IMUX:
    case RwRouteIntentKind::NODE_PINFEED:
    case RwRouteIntentKind::NODE_CLE_CTRL:
    case RwRouteIntentKind::NODE_INTF_CTRL:
      return false;
    default:
      return false;
    }
  }

  return (child_x == sink_x && std::abs(child_y - sink_y) <= 1);
}

bool RouteEnginePathfinder::AllowExclusiveSinkAccess(const RoutedConn &conn,
                                                     std::uint32_t node_id) const
{
  if (IsExclusiveSinkDisabled() || IsExclusiveSinkRelaxed())
  {
    return true;
  }
  if (!IsExclusiveSinkNode(node_id))
  {
    return true;
  }
  if (IsConnTargetNode(conn, node_id))
  {
    return true;
  }
  const bool debug_match =
      excl_debug_enabled_ &&
      (!excl_debug_key_set_ ||
       (conn.key.net_index == excl_debug_net_ &&
        conn.key.stub_index == excl_debug_stub_));
  auto should_log = [&]() -> bool
  {
    return debug_match && (excl_debug_printed_ < excl_debug_max_);
  };

  RwRouteNodeInfo info = GetNodeInfo(node_id);
  bool is_pinbounce = (info.intent == RwRouteIntentKind::NODE_PINBOUNCE);
  bool is_pinfeed = (info.intent == RwRouteIntentKind::NODE_PINFEED);
  LocalType local_type = info.local_type;

  if (!is_pinbounce)
  {
    if (debug_match)
    {
      excl_debug_reject_not_pinbounce_ += 1;
    }
    if (should_log())
    {
      std::cout << "[route] excl_reject reason=not_pinbounce"
                << " net=" << conn.net_name
                << " key=(net=" << conn.key.net_index
                << ",stub=" << conn.key.stub_index << ")"
                << " node=" << node_id
                << " local=" << LocalTypeToString(local_type)
                << " is_pinfeed=" << (is_pinfeed ? 1 : 0)
                << " is_pinbounce=0"
                << " target_node=" << conn.target_node
                << " sink_type=" << static_cast<int>(conn.sink_type)
                << "\n";
      excl_debug_printed_ += 1;
    }
    return false;
  }

  std::uint16_t user_count = CountConnectionsOfUser(node_id, conn.key.net_index);
  if (user_count == 0)
  {
    if (debug_match)
    {
      excl_debug_reject_no_user_ += 1;
    }
    if (should_log())
    {
      std::cout << "[route] excl_reject reason=pinbounce_no_user"
                << " net=" << conn.net_name
                << " key=(net=" << conn.key.net_index
                << ",stub=" << conn.key.stub_index << ")"
                << " node=" << node_id
                << " local=" << LocalTypeToString(local_type)
                << " is_pinfeed=" << (is_pinfeed ? 1 : 0)
                << " is_pinbounce=1 user_count=0"
                << " target_node=" << conn.target_node
                << " sink_type=" << static_cast<int>(conn.sink_type)
                << "\n";
      excl_debug_printed_ += 1;
    }
    return false;
  }
  return true;
}

bool RouteEnginePathfinder::IsConnTargetNode(const RoutedConn &conn,
                                             std::uint32_t node_id) const
{
  if (node_id == conn.target_node)
  {
    return true;
  }
  for (std::uint32_t alt_node : conn.alt_target_nodes)
  {
    if (node_id == alt_node)
    {
      return true;
    }
  }
  return false;
}

bool RouteEnginePathfinder::GetNodeTileXY(std::uint32_t node_id,
                                          int *out_x,
                                          int *out_y) const
{
  return GetRwNodeTileXY(node_id, out_x, out_y);
}

bool RouteEnginePathfinder::GetNodeNameXY(std::uint32_t node_id,
                                          int *out_x,
                                          int *out_y) const
{
  if (out_x == nullptr || out_y == nullptr)
  {
    return false;
  }
  if (node_id < node_name_xy_ok_.size() && node_name_xy_ok_[node_id])
  {
    *out_x = static_cast<int>(node_name_x_[node_id]);
    *out_y = static_cast<int>(node_name_y_[node_id]);
    return true;
  }
  return GetRwNodeTileXY(node_id, out_x, out_y);
}

bool RouteEnginePathfinder::GetRwNodeTileXY(std::uint32_t node_id,
                                            int *out_x,
                                            int *out_y) const
{
  if (out_x == nullptr || out_y == nullptr)
  {
    return false;
  }
  if (!rwgraph_loaded_ || node_id >= rwgraph_.nodes.size())
  {
    return false;
  }
  *out_x = rwgraph_.nodes[node_id].tile_x;
  *out_y = rwgraph_.nodes[node_id].tile_y;
  return true;
}

bool RouteEnginePathfinder::GetRwNodeEndXY(std::uint32_t node_id,
                                           int *out_x,
                                           int *out_y) const
{
  if (out_x == nullptr || out_y == nullptr)
  {
    return false;
  }
  if (!rwgraph_loaded_ || node_id >= rwgraph_.nodes.size())
  {
    return false;
  }
  *out_x = rwgraph_.nodes[node_id].end_x;
  *out_y = rwgraph_.nodes[node_id].end_y;
  return true;
}

bool RouteEnginePathfinder::GetRwNodeTileNameIdx(std::uint32_t node_id,
                                                 int *out_idx) const
{
  if (out_idx == nullptr)
  {
    return false;
  }
  if (!rwgraph_loaded_ || node_id >= rwgraph_.nodes.size())
  {
    return false;
  }
  *out_idx = rwgraph_.nodes[node_id].tile_name_idx;
  return true;
}

bool RouteEnginePathfinder::GetNodeIntNameXY(std::uint32_t node_id,
                                             int *out_x,
                                             int *out_y) const
{
  if (out_x == nullptr || out_y == nullptr)
  {
    return false;
  }
  if (node_id < node_int_xy_ok_.size() && node_int_xy_ok_[node_id])
  {
    *out_x = static_cast<int>(node_int_x_[node_id]);
    *out_y = static_cast<int>(node_int_y_[node_id]);
    return true;
  }
  return GetNodeNameXY(node_id, out_x, out_y);
}

bool RouteEnginePathfinder::GetNodeEndNameXY(std::uint32_t node_id,
                                             int *out_x,
                                             int *out_y) const
{
  return GetRwNodeEndXY(node_id, out_x, out_y);
}

bool RouteEnginePathfinder::GetNodeBBoxXY(std::uint32_t node_id,
                                          int *out_x,
                                          int *out_y) const
{
  if (GetNodeEndXY(node_id, out_x, out_y))
  {
    return true;
  }
  return GetNodeTileXY(node_id, out_x, out_y);
}

bool RouteEnginePathfinder::GetNodeEndXY(std::uint32_t node_id,
                                         int *out_x,
                                         int *out_y) const
{
  if (out_x == nullptr || out_y == nullptr)
  {
    return false;
  }
  if (node_id == kInvalidNodeId)
  {
    return false;
  }
  if (node_id < node_meta_.size())
  {
    const NodeMeta &m = node_meta_[node_id];
    *out_x = static_cast<int>(m.end_x);
    *out_y = static_cast<int>(m.end_y);
    return true;
  }
  RwRouteNodeInfo info =
      const_cast<RouteEnginePathfinder *>(this)->GetNodeInfo(node_id);
  *out_x = info.end_x;
  *out_y = info.end_y;
  return true;
}

bool RouteEnginePathfinder::GetNodeBeginXY(std::uint32_t node_id,
                                           int *out_x,
                                           int *out_y) const
{
  if (out_x == nullptr || out_y == nullptr)
  {
    return false;
  }
  if (node_id == kInvalidNodeId)
  {
    return false;
  }
  if (node_id < node_meta_.size())
  {
    const NodeMeta &m = node_meta_[node_id];
    *out_x = static_cast<int>(m.begin_x);
    *out_y = static_cast<int>(m.begin_y);
    return true;
  }
  RwRouteNodeInfo info =
      const_cast<RouteEnginePathfinder *>(this)->GetNodeInfo(node_id);
  *out_x = info.begin_x;
  *out_y = info.begin_y;
  return true;
}

void RouteEnginePathfinder::ExpandConnBBoxForPath(
    RoutedConn *conn,
    const std::vector<std::uint32_t> &node_path) const
{
  if (conn == nullptr || !conn->bbox.valid || node_path.empty())
  {
    return;
  }
  for (std::uint32_t node_id : node_path)
  {
    int end_x = 0;
    int end_y = 0;
    if (!GetNodeEndXY(node_id, &end_x, &end_y))
    {
      bbox_missing_end_coords_ += 1;
      continue;
    }
    conn->bbox.minx = std::min(conn->bbox.minx, end_x - 1);
    conn->bbox.maxx = std::max(conn->bbox.maxx, end_x + 1);
    conn->bbox.miny = std::min(conn->bbox.miny, end_y - 1);
    conn->bbox.maxy = std::max(conn->bbox.maxy, end_y + 1);
  }
}

bool RouteEnginePathfinder::ComputeBBox(std::uint32_t source_node,
                                        std::uint32_t target_node,
                                        int margin,
                                        BBox *out_bbox) const
{
  if (out_bbox == nullptr)
  {
    return false;
  }
  int sx = 0;
  int sy = 0;
  int tx = 0;
  int ty = 0;
  if (!GetNodeBBoxXY(source_node, &sx, &sy))
  {
    out_bbox->valid = false;
    return false;
  }
  if (!GetNodeBBoxXY(target_node, &tx, &ty))
  {
    out_bbox->valid = false;
    return false;
  }
  out_bbox->minx = std::min(sx, tx) - margin;
  out_bbox->maxx = std::max(sx, tx) + margin;
  out_bbox->miny = std::min(sy, ty) - margin;
  out_bbox->maxy = std::max(sy, ty) + margin;
  out_bbox->valid = true;
  return true;
}

bool RouteEnginePathfinder::ComputeConnBBox(RoutedConn *conn) const
{
  if (conn == nullptr)
  {
    return false;
  }
  conn->is_cross_slr = false;
  BBox bbox;
  bbox.valid = false;
  if (!conn->endpoint_ok)
  {
    conn->bbox = bbox;
    return false;
  }

  int sx = 0;
  int sy = 0;
  int tx = 0;
  int ty = 0;
  if (!GetNodeBBoxXY(conn->source_node, &sx, &sy))
  {
    bbox_missing_end_coords_ += 1;
    conn->source_bbox_valid = false;
    conn->bbox = bbox;
    return false;
  }
  conn->source_bbox_valid = true;
  conn->source_bbox_x = sx;
  conn->source_bbox_y = sy;
  if (!GetNodeBBoxXY(conn->target_node, &tx, &ty))
  {
    bbox_missing_end_coords_ += 1;
    conn->target_bbox_valid = false;
    conn->bbox = bbox;
    return false;
  }
  conn->target_bbox_valid = true;
  conn->target_bbox_x = tx;
  conn->target_bbox_y = ty;

  int source_slr = GetSlrIdForY(sy);
  int target_slr = GetSlrIdForY(ty);
  if (source_slr != kInvalidSlr && target_slr != kInvalidSlr &&
      source_slr != target_slr)
  {
    conn->is_cross_slr = true;
  }

  int minx = std::min(sx, tx);
  int maxx = std::max(sx, tx);
  int miny = std::min(sy, ty);
  int maxy = std::max(sy, ty);
  conn->alt_target_bbox_x.assign(conn->alt_target_nodes.size(), 0);
  conn->alt_target_bbox_y.assign(conn->alt_target_nodes.size(), 0);
  conn->alt_target_bbox_valid.assign(conn->alt_target_nodes.size(), 0);
  for (std::size_t idx = 0; idx < conn->alt_target_nodes.size(); ++idx)
  {
    std::uint32_t alt_node = conn->alt_target_nodes[idx];
    int ax = 0;
    int ay = 0;
    if (!GetNodeBBoxXY(alt_node, &ax, &ay))
    {
      continue;
    }
    conn->alt_target_bbox_x[idx] = ax;
    conn->alt_target_bbox_y[idx] = ay;
    conn->alt_target_bbox_valid[idx] = 1;
    minx = std::min(minx, ax);
    maxx = std::max(maxx, ax);
    miny = std::min(miny, ay);
    maxy = std::max(maxy, ay);
    int alt_slr = GetSlrIdForY(ay);
    if (source_slr != kInvalidSlr && alt_slr != kInvalidSlr &&
        source_slr != alt_slr)
    {
      conn->is_cross_slr = true;
    }
  }

  if (conn->key.net_index < net_geoms_.size())
  {
    const NetGeom &geom = net_geoms_[conn->key.net_index];
    if (geom.ok)
    {
      int center_x = static_cast<int>(std::ceil(geom.x_center));
      int center_y = static_cast<int>(std::ceil(geom.y_center));
      minx = std::min(minx, center_x);
      maxx = std::max(maxx, center_x);
      miny = std::min(miny, center_y);
      maxy = std::max(maxy, center_y);
    }
  }

  if (conn->is_cross_slr && rw_hints_ok_)
  {
    int next_laguna = std::numeric_limits<int>::max();
    int prev_laguna = std::numeric_limits<int>::min();
    if (minx >= 0 &&
        minx < static_cast<int>(rw_hints_next_laguna_column_.size()))
    {
      next_laguna = rw_hints_next_laguna_column_[minx];
    }
    if (maxx >= 0 &&
        maxx < static_cast<int>(rw_hints_prev_laguna_column_.size()))
    {
      prev_laguna = rw_hints_prev_laguna_column_[maxx];
    }
    if (next_laguna != std::numeric_limits<int>::max())
    {
      maxx = std::max(maxx, next_laguna);
    }
    if (prev_laguna != std::numeric_limits<int>::min())
    {
      minx = std::min(minx, prev_laguna);
    }
  }

  int ext_x = config_.bbox_ext_x;
  int ext_y = config_.bbox_ext_y;
  if (ext_x < 0)
    ext_x = 0;
  if (ext_y < 0)
    ext_y = 0;

  int minx_i = minx - ext_x;
  int maxx_i = maxx + ext_x;
  int miny_i = miny - ext_y;
  int maxy_i = maxy + ext_y;
  if (conn->is_cross_slr && rw_hints_sll_length_ > 0)
  {
    int height_minus_sll = (maxy_i - miny_i - 1) - rw_hints_sll_length_;
    if (height_minus_sll < 0)
    {
      if (sy <= ty)
      {
        int new_maxy = miny + rw_hints_sll_length_ + 1;
        if (new_maxy > maxy_i)
        {
          maxy_i = new_maxy;
          bbox_sll_expand_ += 1;
        }
      }
      else
      {
        int new_miny = maxy - rw_hints_sll_length_ - 1;
        if (new_miny < miny_i)
        {
          miny_i = new_miny;
          bbox_sll_expand_ += 1;
        }
      }
    }
  }
  if (minx_i < 0)
    minx_i = -1;
  if (miny_i < 0)
    miny_i = -1;

  bbox.minx = minx_i;
  bbox.maxx = maxx_i;
  bbox.miny = miny_i;
  bbox.maxy = maxy_i;
  bbox.valid = true;
  conn->bbox = bbox;
  return true;
}

bool RouteEnginePathfinder::AllowNode(std::uint32_t node_id, const BBox &bbox) const
{
  if (!bbox.valid)
  {
    return true;
  }
  int x = 0;
  int y = 0;
  if (!GetNodeBBoxXY(node_id, &x, &y))
  {
    bbox_missing_end_coords_ += 1;
    return true;
  }
  return x > bbox.minx && x < bbox.maxx && y > bbox.miny && y < bbox.maxy;
}

double RouteEnginePathfinder::Heuristic(std::uint32_t node_id,
                                        std::uint32_t target_node_id,
                                        const BBox &bbox) const
{
  if (!bbox.valid)
  {
    return 0.0;
  }
  int nx = 0;
  int ny = 0;
  if (!GetNodeBBoxXY(node_id, &nx, &ny))
  {
    return 0.0;
  }
  int tx = 0;
  int ty = 0;
  if (!GetNodeBBoxXY(target_node_id, &tx, &ty))
  {
    return 0.0;
  }
  int dx = std::abs(nx - tx);
  int dy = std::abs(ny - ty);
  return static_cast<double>(dx + dy);
}

double RouteEnginePathfinder::HeuristicToTargets(const RoutedConn &conn,
                                                 std::uint32_t node_id,
                                                 const BBox &bbox) const
{
  double best = Heuristic(node_id, conn.target_node, bbox);
  for (std::uint32_t alt_node : conn.alt_target_nodes)
  {
    double cand = Heuristic(node_id, alt_node, bbox);
    if (cand < best)
    {
      best = cand;
    }
  }
  return best;
}

bool RouteEnginePathfinder::RunAStar(const RoutedConn &conn,
                                     double pres_fac_runtime,
                                     std::uint32_t explore_cap,
                                     std::vector<std::uint32_t> *out_node_path,
                                     PathfinderFailReason *reason,
                                     std::uint32_t *expansions,
                                     std::uint32_t *pop_count,
                                     std::uint32_t *push_count)
{
  if (reason)
  {
    *reason = PathfinderFailReason::INTERNAL;
  }
  if (expansions)
  {
    *expansions = 0;
  }
  if (pop_count)
  {
    *pop_count = 0;
  }
  if (push_count)
  {
    *push_count = 0;
  }
  if (out_node_path)
    out_node_path->clear();

  const std::uint32_t source_node = conn.source_node;
  const std::uint32_t target_node = conn.target_node;
  const std::uint32_t net_index = conn.key.net_index;
  const BBox &bbox = conn.bbox;
  const std::uint32_t stub_index = conn.key.stub_index;
  const std::string &net_name = conn.net_name;
  auto get_node_bbox_xy = [&](std::uint32_t node_id,
                              int *out_x,
                              int *out_y) -> bool
  {
    return GetNodeBBoxXY(node_id, out_x, out_y);
  };
  const bool has_alt_targets = !conn.alt_target_nodes.empty();
  auto is_target_node = [&](std::uint32_t node_id) -> bool
  {
    if (node_id == target_node)
    {
      return true;
    }
    if (!has_alt_targets)
    {
      return false;
    }
    for (std::uint32_t alt_node : conn.alt_target_nodes)
    {
      if (node_id == alt_node)
      {
        return true;
      }
    }
    return false;
  };
  struct TargetCoord
  {
    int x = 0;
    int y = 0;
    int slr = kInvalidSlr;
  };
  std::vector<TargetCoord> target_coords;
  target_coords.reserve(1 + conn.alt_target_nodes.size());
  auto add_target_coord = [&](std::uint32_t node_id)
  {
    int x = 0;
    int y = 0;
    if (!GetNodeBeginXY(node_id, &x, &y))
    {
      if (!get_node_bbox_xy(node_id, &x, &y))
      {
        return;
      }
    }
    int slr = kInvalidSlr;
    if (conn.is_cross_slr && node_id < node_end_slr_.size())
    {
      slr = static_cast<int>(node_end_slr_[node_id]);
    }
    if (slr < 0)
    {
      slr = GetSlrIdForY(y);
    }
    target_coords.push_back(TargetCoord{x, y, slr});
  };
  add_target_coord(target_node);
  for (std::size_t i = 0; i < conn.alt_target_nodes.size(); ++i)
  {
    add_target_coord(conn.alt_target_nodes[i]);
  }

  [[maybe_unused]] std::uint32_t trace_net = kInvalidNetIndex;
  [[maybe_unused]] std::uint32_t trace_stub = kInvalidNetIndex;
  const bool trace_active = kCompileTrace &&
                            ((GetEnvU32("ETROUTE_PF_TRACE_NET", &trace_net) &&
                              GetEnvU32("ETROUTE_PF_TRACE_STUB", &trace_stub) &&
                              trace_net == net_index && trace_stub == stub_index) ||
                             (trace_auto_key_set_ &&
                              trace_auto_net_ == net_index &&
                              trace_auto_stub_ == stub_index));
  [[maybe_unused]] std::uint32_t trace_max_expansions = 50;
  [[maybe_unused]] std::uint32_t trace_max_edges = 30;
  if constexpr (kCompileTrace)
  {
    GetEnvU32("ETROUTE_PF_TRACE_MAX_EXPANSIONS", &trace_max_expansions);
    GetEnvU32("ETROUTE_PF_TRACE_MAX_EDGES", &trace_max_edges);
  }
  [[maybe_unused]] std::uint32_t trace_expanded = 0;
  [[maybe_unused]] std::uint64_t trace_edges_total = 0;
  [[maybe_unused]] std::uint64_t trace_edges_accepted = 0;
  [[maybe_unused]] std::uint64_t trace_edges_filtered = 0;
  [[maybe_unused]] std::uint64_t trace_target_node_edges = 0;
  [[maybe_unused]] std::uint64_t trace_target_node_accepted = 0;
  [[maybe_unused]] std::uint64_t trace_target_node_filtered = 0;
  struct TraceState
  {
    std::unordered_map<std::string, std::uint64_t> filter_counts;
    std::unordered_map<std::string, std::uint64_t> prefilter_counts;
    std::unordered_map<std::string, std::uint64_t> target_filter_counts;
  };
  std::unique_ptr<TraceState> trace_state;
  if (trace_active)
  {
    trace_state = std::make_unique<TraceState>();
    trace_state->filter_counts.reserve(32);
    trace_state->prefilter_counts.reserve(16);
    trace_state->target_filter_counts.reserve(16);
  }

  [[maybe_unused]] std::uint32_t microbench_flag = 0;
  [[maybe_unused]] const bool microbench_enabled = kCompileMicrobench &&
                                                   GetEnvU32("ETROUTE_PF_MICROBENCH", &microbench_flag) &&
                                                   microbench_flag != 0;
  [[maybe_unused]] std::uint32_t microbench_net = kInvalidNetIndex;
  [[maybe_unused]] std::uint32_t microbench_stub = kInvalidNetIndex;
  [[maybe_unused]] const bool microbench_key_filter = kCompileMicrobench &&
                                                      GetEnvU32("ETROUTE_PF_MICROBENCH_NET", &microbench_net) &&
                                                      GetEnvU32("ETROUTE_PF_MICROBENCH_STUB", &microbench_stub);
  [[maybe_unused]] const bool microbench_active = kCompileMicrobench &&
                                                  microbench_enabled &&
                                                  (!microbench_key_filter ||
                                                   (microbench_net == net_index && microbench_stub == stub_index));
  struct MicrobenchState
  {
    std::uint64_t ns_total = 0;
    std::uint64_t ns_pop = 0;
    std::uint64_t ns_prefilter = 0;
    std::uint64_t ns_filter = 0;
    std::uint64_t ns_filter_early = 0;
    std::uint64_t ns_filter_bbox = 0;
    std::uint64_t ns_filter_blocked = 0;
    std::uint64_t ns_filter_local_access = 0;
    std::uint64_t ns_filter_uturn = 0;
    std::uint64_t ns_filter_laguna = 0;
    std::uint64_t ns_filter_prepare = 0;
    std::uint64_t ns_nodeinfo = 0;
    std::uint64_t ns_cost = 0;
    std::uint64_t ns_push = 0;
    std::uint64_t ns_other = 0;
    std::uint64_t expansions = 0;
    std::uint64_t edge_prefilter_checked = 0;
    std::uint64_t edge_prefilter_blocked = 0;
    std::uint64_t edge_process_calls = 0;
    std::uint64_t edge_filter_blocked = 0;
    std::uint64_t edge_filter_invalid = 0;
    std::uint64_t edge_filter_oob = 0;
    std::uint64_t edge_filter_visited = 0;
    std::uint64_t edge_filter_bbox = 0;
    std::uint64_t edge_filter_blocked_node = 0;
    std::uint64_t edge_filter_local_access = 0;
    std::uint64_t edge_filter_uturn = 0;
    std::uint64_t edge_filter_laguna = 0;
    std::uint64_t edge_filter_pass = 0;
    std::uint64_t edge_cost_evaluated = 0;
    std::uint64_t edge_pushed = 0;
  };
  [[maybe_unused]] MicrobenchState microbench;
  [[maybe_unused]] ScopedNsTimer microbench_total_timer(
      microbench_active ? &microbench.ns_total : nullptr);

  if (cache_same_enabled_)
  {
    same_cache_run_stamp_ += 1;
    if (same_cache_run_stamp_ == 0)
    {
      for (auto &nrs : nrs_)
      {
        nrs.same_cache_stamp = 0;
      }
      same_cache_run_stamp_ = 1;
    }
  }
  std::uint32_t expand_count = 0;
  auto get_node_name = [&](std::uint32_t node_id) -> std::string
  {
    if (node_id == kInvalidNodeId)
    {
      return "<invalid>";
    }
    return std::to_string(node_id);
  };

  auto log_node_coords = [&](const char *tag, std::uint32_t node_id)
  {
    if (!trace_active)
    {
      return;
    }
    int rc_x = 0;
    int rc_y = 0;
    int name_x = 0;
    int name_y = 0;
    int end_name_x = 0;
    int end_name_y = 0;
    bool rc_ok = GetNodeTileXY(node_id, &rc_x, &rc_y);
    bool name_ok = GetNodeNameXY(node_id, &name_x, &name_y);
    bool end_name_ok = GetNodeEndNameXY(node_id, &end_name_x, &end_name_y);
    std::cout << "[trace] coord " << (tag ? tag : "node")
              << " node=" << node_id;
    if (rc_ok)
    {
      std::cout << " tile_rc=(" << rc_x << "," << rc_y << ")";
    }
    if (name_ok)
    {
      std::cout << " name_xy=(" << name_x << "," << name_y << ")";
    }
    if (end_name_ok)
    {
      std::cout << " end_name_xy=(" << end_name_x << "," << end_name_y << ")";
    }
    std::cout << " name=" << get_node_name(node_id) << "\n";
  };

  auto get_node_tile_name_xy = [&](std::uint32_t node_id,
                                   int *out_x,
                                   int *out_y,
                                   std::string *out_name) -> bool
  {
    if (out_name)
    {
      *out_name = std::string();
    }
    return GetNodeTileXY(node_id, out_x, out_y);
  };
  auto get_node_wire_name = [&](std::uint32_t node_id) -> std::string
  {
    return get_node_name(node_id);
  };
  auto compute_net_geom_name_xy =
      [&](std::uint32_t net_index,
          NetGeom *out_geom,
          std::size_t *out_points_total,
          std::size_t *out_points_parsed) -> bool
  {
    (void)net_index;
    if (out_geom)
    {
      *out_geom = NetGeom();
    }
    if (out_points_total)
    {
      *out_points_total = 0;
    }
    if (out_points_parsed)
    {
      *out_points_parsed = 0;
    }
    return false;
  };
  auto note_target_counts = [&](const char *reason,
                                std::uint32_t node_id,
                                bool accepted)
  {
    if (!trace_active)
    {
      return;
    }
    if (node_id == kInvalidNodeId)
    {
      return;
    }
    const bool is_target = is_target_node(node_id);
    if (is_target)
    {
      if (accepted)
      {
        trace_target_node_accepted += 1;
      }
      else
      {
        trace_target_node_filtered += 1;
        if (reason)
        {
          trace_state->target_filter_counts[reason] += 1;
        }
      }
    }
  };

  auto dump_trace_summary = [&](const char *reason_str)
  {
    if (!trace_active)
    {
      return;
    }
    std::cout << "[trace] done reason=" << (reason_str ? reason_str : "UNKNOWN")
              << " expansions=" << expand_count
              << " edges_total=" << trace_edges_total
              << " edges_accepted=" << trace_edges_accepted
              << " edges_filtered=" << trace_edges_filtered << "\n";
    const char *kFilterNames[] = {
        "visited",
        "bbox",
        "pinfeed",
        "local_access",
        "uturn",
        "exclusive_sink",
        "laguna_pinfeed",
    };
    const char *kPrefilterNames[] = {
        "routing_edge",
        "rwgraph",
        "invalid_wire",
        "global_wire",
        "special_wire",
        "node_oob",
        "node_edge_allowed",
        "tile_filter",
        "tile_oob",
        "pinfeed_filter",
        "pinfeed_oob",
        "uturn_filter",
        "uturn_oob",
        "inaccessible",
    };
    auto is_known_filter = [&](const std::string &key) -> bool
    {
      for (const char *name : kFilterNames)
      {
        if (key == name)
        {
          return true;
        }
      }
      return false;
    };
    for (const char *name : kFilterNames)
    {
      std::uint64_t count = 0;
      auto it = trace_state->filter_counts.find(name);
      if (it != trace_state->filter_counts.end())
      {
        count = it->second;
      }
      std::cout << "[trace] filter " << name << " count=" << count << "\n";
    }
    for (const auto &kv : trace_state->filter_counts)
    {
      if (is_known_filter(kv.first))
      {
        continue;
      }
      std::cout << "[trace] filter " << kv.first
                << " count=" << kv.second << "\n";
    }
    for (const char *name : kPrefilterNames)
    {
      std::uint64_t count = 0;
      auto it = trace_state->prefilter_counts.find(name);
      if (it != trace_state->prefilter_counts.end())
      {
        count = it->second;
      }
      if (count != 0)
      {
        std::cout << "[trace] prefilter " << name << " count=" << count << "\n";
      }
    }
    for (const auto &kv : trace_state->prefilter_counts)
    {
      bool known = false;
      for (const char *name : kPrefilterNames)
      {
        if (kv.first == name)
        {
          known = true;
          break;
        }
      }
      if (known)
      {
        continue;
      }
      std::cout << "[trace] prefilter " << kv.first
                << " count=" << kv.second << "\n";
    }
    std::uint64_t prefilter_other = 0;
    if (prefilter_total_ >= (prefilter_tile_ + prefilter_pinfeed_ +
                             prefilter_uturn_ + prefilter_inaccessible_))
    {
      prefilter_other = prefilter_total_ - prefilter_tile_ -
                        prefilter_pinfeed_ - prefilter_uturn_ -
                        prefilter_inaccessible_;
    }
    std::cout << "[trace] prefilter_nodes total=" << prefilter_total_
              << " tile=" << prefilter_tile_
              << " pinfeed=" << prefilter_pinfeed_
              << " uturn=" << prefilter_uturn_
              << " inaccessible=" << prefilter_inaccessible_
              << " other=" << prefilter_other
              << "\n";
    std::cout << "[trace] target_node edges_total=" << trace_target_node_edges
              << " accepted=" << trace_target_node_accepted
              << " filtered=" << trace_target_node_filtered << "\n";
    for (const char *name : kFilterNames)
    {
      std::uint64_t count = 0;
      auto it = trace_state->target_filter_counts.find(name);
      if (it != trace_state->target_filter_counts.end())
      {
        count = it->second;
      }
      std::cout << "[trace] target_node filter " << name
                << " count=" << count << "\n";
    }
    for (const auto &kv : trace_state->target_filter_counts)
    {
      if (is_known_filter(kv.first))
      {
        continue;
      }
      std::cout << "[trace] target_node filter " << kv.first
                << " count=" << kv.second << "\n";
    }
  };

  auto dump_microbench = [&](const char *reason_str)
  {
    if (!microbench_active)
    {
      return;
    }
    microbench_total_timer.Stop();
    microbench.expansions = expand_count;
    const std::uint64_t known_ns =
        microbench.ns_pop + microbench.ns_prefilter + microbench.ns_filter +
        microbench.ns_nodeinfo + microbench.ns_cost + microbench.ns_push;
    microbench.ns_other =
        (microbench.ns_total > known_ns) ? (microbench.ns_total - known_ns) : 0;
    auto safe_ratio = [](double numer, double denom) -> double
    {
      return (denom > 0.0) ? (numer / denom) : 0.0;
    };
    auto ns_per = [&](std::uint64_t ns, std::uint64_t denom) -> double
    {
      return safe_ratio(static_cast<double>(ns), static_cast<double>(denom));
    };
    auto pct = [&](std::uint64_t ns) -> double
    {
      return 100.0 * safe_ratio(static_cast<double>(ns),
                                static_cast<double>(microbench.ns_total));
    };
    auto fmt3 = [](double value) -> std::string
    {
      std::ostringstream oss;
      oss.setf(std::ios::fixed);
      oss << std::setprecision(3) << value;
      return oss.str();
    };

    std::cout << "[micro] done reason=" << (reason_str ? reason_str : "UNKNOWN")
              << " net=" << net_index
              << " stub=" << stub_index
              << " exp=" << microbench.expansions
              << " pre_checked=" << microbench.edge_prefilter_checked
              << " pre_blocked=" << microbench.edge_prefilter_blocked
              << " proc_calls=" << microbench.edge_process_calls
              << " filter_blocked=" << microbench.edge_filter_blocked
              << " filter_invalid=" << microbench.edge_filter_invalid
              << " filter_oob=" << microbench.edge_filter_oob
              << " filter_visited=" << microbench.edge_filter_visited
              << " filter_bbox=" << microbench.edge_filter_bbox
              << " filter_blocked_node=" << microbench.edge_filter_blocked_node
              << " filter_local_access=" << microbench.edge_filter_local_access
              << " filter_uturn=" << microbench.edge_filter_uturn
              << " filter_laguna=" << microbench.edge_filter_laguna
              << " filter_pass=" << microbench.edge_filter_pass
              << " cost_edges=" << microbench.edge_cost_evaluated
              << " pushed=" << microbench.edge_pushed
              << "\n";
    std::cout << "[micro] ns total=" << microbench.ns_total
              << " pop=" << microbench.ns_pop
              << " prefilter=" << microbench.ns_prefilter
              << " filter=" << microbench.ns_filter
              << " filter_early=" << microbench.ns_filter_early
              << " filter_bbox=" << microbench.ns_filter_bbox
              << " filter_blocked=" << microbench.ns_filter_blocked
              << " filter_local_access=" << microbench.ns_filter_local_access
              << " filter_uturn=" << microbench.ns_filter_uturn
              << " filter_laguna=" << microbench.ns_filter_laguna
              << " filter_prepare=" << microbench.ns_filter_prepare
              << " nodeinfo=" << microbench.ns_nodeinfo
              << " cost=" << microbench.ns_cost
              << " push=" << microbench.ns_push
              << " other=" << microbench.ns_other
              << "\n";
    std::cout << "[micro] ns_per_exp total="
              << fmt3(ns_per(microbench.ns_total, microbench.expansions))
              << " pop=" << fmt3(ns_per(microbench.ns_pop, microbench.expansions))
              << " prefilter=" << fmt3(ns_per(microbench.ns_prefilter, microbench.expansions))
              << " filter=" << fmt3(ns_per(microbench.ns_filter, microbench.expansions))
              << " filter_early=" << fmt3(ns_per(microbench.ns_filter_early, microbench.expansions))
              << " filter_bbox=" << fmt3(ns_per(microbench.ns_filter_bbox, microbench.expansions))
              << " filter_blocked=" << fmt3(ns_per(microbench.ns_filter_blocked, microbench.expansions))
              << " filter_local_access=" << fmt3(ns_per(microbench.ns_filter_local_access, microbench.expansions))
              << " filter_uturn=" << fmt3(ns_per(microbench.ns_filter_uturn, microbench.expansions))
              << " filter_laguna=" << fmt3(ns_per(microbench.ns_filter_laguna, microbench.expansions))
              << " filter_prepare=" << fmt3(ns_per(microbench.ns_filter_prepare, microbench.expansions))
              << " nodeinfo=" << fmt3(ns_per(microbench.ns_nodeinfo, microbench.expansions))
              << " cost=" << fmt3(ns_per(microbench.ns_cost, microbench.expansions))
              << " push=" << fmt3(ns_per(microbench.ns_push, microbench.expansions))
              << " other=" << fmt3(ns_per(microbench.ns_other, microbench.expansions))
              << "\n";
    std::cout << "[micro] ns_per_edge prefilter="
              << fmt3(ns_per(microbench.ns_prefilter, microbench.edge_prefilter_checked))
              << " filter=" << fmt3(ns_per(microbench.ns_filter, microbench.edge_process_calls))
              << " filter_early=" << fmt3(ns_per(microbench.ns_filter_early, microbench.edge_process_calls))
              << " filter_bbox=" << fmt3(ns_per(microbench.ns_filter_bbox, microbench.edge_process_calls))
              << " filter_blocked=" << fmt3(ns_per(microbench.ns_filter_blocked, microbench.edge_process_calls))
              << " filter_local_access=" << fmt3(ns_per(microbench.ns_filter_local_access, microbench.edge_process_calls))
              << " filter_uturn=" << fmt3(ns_per(microbench.ns_filter_uturn, microbench.edge_process_calls))
              << " filter_laguna=" << fmt3(ns_per(microbench.ns_filter_laguna, microbench.edge_process_calls))
              << " filter_prepare=" << fmt3(ns_per(microbench.ns_filter_prepare, microbench.edge_process_calls))
              << " nodeinfo=" << fmt3(ns_per(microbench.ns_nodeinfo, microbench.edge_process_calls))
              << " cost=" << fmt3(ns_per(microbench.ns_cost, microbench.edge_cost_evaluated))
              << " push=" << fmt3(ns_per(microbench.ns_push, microbench.edge_pushed))
              << "\n";
    std::cout << "[micro] pct pop=" << fmt3(pct(microbench.ns_pop))
              << " prefilter=" << fmt3(pct(microbench.ns_prefilter))
              << " filter=" << fmt3(pct(microbench.ns_filter))
              << " filter_early=" << fmt3(pct(microbench.ns_filter_early))
              << " filter_bbox=" << fmt3(pct(microbench.ns_filter_bbox))
              << " filter_blocked=" << fmt3(pct(microbench.ns_filter_blocked))
              << " filter_local_access=" << fmt3(pct(microbench.ns_filter_local_access))
              << " filter_uturn=" << fmt3(pct(microbench.ns_filter_uturn))
              << " filter_laguna=" << fmt3(pct(microbench.ns_filter_laguna))
              << " filter_prepare=" << fmt3(pct(microbench.ns_filter_prepare))
              << " nodeinfo=" << fmt3(pct(microbench.ns_nodeinfo))
              << " cost=" << fmt3(pct(microbench.ns_cost))
              << " push=" << fmt3(pct(microbench.ns_push))
              << " other=" << fmt3(pct(microbench.ns_other))
              << "\n";
  };

  if (source_node == kInvalidNodeId ||
      target_node == kInvalidNodeId)
  {
    if (reason)
      *reason = PathfinderFailReason::NO_ENDPOINT;
    dump_trace_summary("NO_ENDPOINT");
    dump_microbench("NO_ENDPOINT");
    return false;
  }
  if (source_node >= nrs_.size() || target_node >= nrs_.size())
  {
    if (reason)
      *reason = PathfinderFailReason::NO_ENDPOINT;
    dump_trace_summary("NO_ENDPOINT");
    dump_microbench("NO_ENDPOINT");
    return false;
  }
  if (source_node == target_node)
  {
    if (reason)
      *reason = PathfinderFailReason::NO_PATH;
    dump_trace_summary("NO_PATH");
    dump_microbench("NO_PATH");
    return false;
  }

  if (trace_active)
  {
    std::cout << "[trace] conn net=" << net_index
              << " name=" << net_name
              << " stub=" << stub_index
              << " source_node=" << source_node
              << " target_node=" << target_node
              << " bbox=(" << bbox.minx << "," << bbox.miny << ")-("
              << bbox.maxx << "," << bbox.maxy << ")"
              << " explore_cap=" << explore_cap
              << " fanout=" << conn.fanout
              << " hpwl=" << conn.hpwl
              << "\n";
    RwRouteNodeInfo target_info =
        GetNodeInfo(target_node);
    std::cout << "[trace] target_node type="
              << RwNodeTypeToString(target_info.type)
              << " pinfeed="
              << (target_info.intent == RwRouteIntentKind::NODE_PINFEED ? 1 : 0)
              << " pinbounce="
              << (target_info.intent == RwRouteIntentKind::NODE_PINBOUNCE ? 1 : 0);
    if (target_node < endpoint_nodes_.size())
    {
      std::cout << " endpoint=" << (endpoint_nodes_[target_node] ? 1 : 0);
    }
    if (target_node < sink_nodes_.size())
    {
      std::cout << " sink_node=" << (sink_nodes_[target_node] ? 1 : 0);
    }
    if (!node_edge_allowed_bits_.empty())
    {
      const std::size_t word = static_cast<std::size_t>(target_node >> 6);
      if (word < node_edge_allowed_bits_.size())
      {
        const std::uint64_t mask = (1ULL << (target_node & 63));
        std::cout << " edge_allowed="
                  << ((node_edge_allowed_bits_[word] & mask) ? 1 : 0);
      }
    }
    if (target_node < node_edge_block_reason_.size())
    {
      std::cout << " block_reason="
                << static_cast<int>(node_edge_block_reason_[target_node]);
    }
    std::cout << "\n";
    log_node_coords("source", source_node);
    log_node_coords("target", target_node);
    for (std::size_t i = 0; i < conn.alt_target_nodes.size(); ++i)
    {
      log_node_coords("alt_target", conn.alt_target_nodes[i]);
    }
    auto get_node_rowcol = [&](std::uint32_t node_id,
                               int *out_x,
                               int *out_y) -> bool
    {
      if (GetNodeEndXY(node_id, out_x, out_y))
      {
        return true;
      }
      return GetNodeTileXY(node_id, out_x, out_y);
    };

    int src_row = 0;
    int src_col = 0;
    bool src_rowcol_ok = get_node_rowcol(source_node, &src_col, &src_row);
    int sink_row = 0;
    int sink_col = 0;
    bool sink_rowcol_ok = get_node_rowcol(target_node, &sink_col, &sink_row);
    int src_name_x = 0;
    int src_name_y = 0;
    std::string src_tile_name;
    bool src_name_ok =
        get_node_tile_name_xy(source_node, &src_name_x, &src_name_y, &src_tile_name);
    int sink_name_x = 0;
    int sink_name_y = 0;
    std::string sink_tile_name;
    bool sink_name_ok =
        get_node_tile_name_xy(target_node, &sink_name_x, &sink_name_y, &sink_tile_name);

    std::cout << "[trace] map source";
    std::cout << " tile=" << (src_name_ok ? src_tile_name : "<unknown>");
    if (src_rowcol_ok)
    {
      std::cout << " rowcol=(" << src_col << "," << src_row << ")";
    }
    else
    {
      std::cout << " rowcol=<na>";
    }
    if (src_name_ok)
    {
      std::cout << " name_xy=(" << src_name_x << "," << src_name_y << ")";
    }
    else
    {
      std::cout << " name_xy=<na>";
    }
    std::cout << "\n";

    std::cout << "[trace] map sink";
    std::cout << " tile=" << (sink_name_ok ? sink_tile_name : "<unknown>");
    if (sink_rowcol_ok)
    {
      std::cout << " rowcol=(" << sink_col << "," << sink_row << ")";
    }
    else
    {
      std::cout << " rowcol=<na>";
    }
    if (sink_name_ok)
    {
      std::cout << " name_xy=(" << sink_name_x << "," << sink_name_y << ")";
    }
    else
    {
      std::cout << " name_xy=<na>";
    }
    std::cout << "\n";

    std::cout << "[trace] map bbox_rowcol=(" << bbox.minx << "," << bbox.miny
              << ")-(" << bbox.maxx << "," << bbox.maxy << ")\n";

    NetGeom geom_name_xy;
    std::size_t geom_points_total = 0;
    std::size_t geom_points_parsed = 0;
    bool geom_name_ok = compute_net_geom_name_xy(
        net_index, &geom_name_xy, &geom_points_total, &geom_points_parsed);
    std::cout << "[trace] map net_geom_name_xy ok=" << (geom_name_ok ? 1 : 0)
              << " points=" << geom_points_parsed << "/" << geom_points_total;
    if (geom_name_ok)
    {
      std::cout << " center=(" << geom_name_xy.x_center << ","
                << geom_name_xy.y_center << ")"
                << " double_hpwl=" << geom_name_xy.double_hpwl
                << " bbox=(" << geom_name_xy.x_min << "," << geom_name_xy.y_min
                << ")-(" << geom_name_xy.x_max << "," << geom_name_xy.y_max << ")";
    }
    std::cout << "\n";

    if (src_name_ok && sink_name_ok)
    {
      int minx = std::min(src_name_x, sink_name_x);
      int maxx = std::max(src_name_x, sink_name_x);
      int miny = std::min(src_name_y, sink_name_y);
      int maxy = std::max(src_name_y, sink_name_y);
      if (geom_name_ok)
      {
        int center_x = static_cast<int>(std::ceil(geom_name_xy.x_center));
        int center_y = static_cast<int>(std::ceil(geom_name_xy.y_center));
        minx = std::min(minx, center_x);
        maxx = std::max(maxx, center_x);
        miny = std::min(miny, center_y);
        maxy = std::max(maxy, center_y);
      }
      int ext_x = config_.bbox_ext_x;
      int ext_y = config_.bbox_ext_y;
      if (ext_x < 0)
        ext_x = 0;
      if (ext_y < 0)
        ext_y = 0;
      int minx_i = minx - ext_x;
      int maxx_i = maxx + ext_x;
      int miny_i = miny - ext_y;
      int maxy_i = maxy + ext_y;
      if (minx_i < 0)
        minx_i = -1;
      if (miny_i < 0)
        miny_i = -1;
      std::cout << "[trace] map bbox_name_xy=(" << minx_i << "," << miny_i
                << ")-(" << maxx_i << "," << maxy_i << ")"
                << " ext=(" << ext_x << "," << ext_y << ")";
      if (conn.is_cross_slr && rw_hints_ok_)
      {
        std::cout << " note=cross_slr_no_laguna_adjust";
      }
      std::cout << "\n";
    }
  }

  if (++current_stamp_ == 0)
  {
    for (auto &nrs : nrs_)
    {
      nrs.stamp = 0;
    }
    current_stamp_ = 1;
  }

  const NetGeom *net_geom = nullptr;
  if (net_index < net_geoms_.size())
  {
    net_geom = &net_geoms_[net_index];
  }
  const float bias_weight = static_cast<float>(config_.bias_weight);
  const float hop_penalty = static_cast<float>(config_.hop_penalty);
  const bool use_bbox = config_.use_bbox;
  const bool filter_local_access = config_.filter_local_access;
  const bool is_cross_slr = conn.is_cross_slr;
  const bool local_access_reuse_sink = UseLocalAccessSinkReuse();
  RwRouteNodeInfo local_access_sink_info;
  bool local_access_sink_ok = false;
  if (local_access_reuse_sink &&
      filter_local_access &&
      conn.target_node != kInvalidNodeId)
  {
    local_access_sink_info = GetNodeInfo(conn.target_node);
    local_access_sink_ok = true;
  }
  [[maybe_unused]] const bool iter_stats = kCompileIterStats && iter_filter_stats_enabled_;
  const float pres_fac = static_cast<float>(pres_fac_runtime);
  const float hist_fac = static_cast<float>(runtime_hist_fac_);
  bool net_geom_ok = (net_geom != nullptr && net_geom->ok &&
                      std::isfinite(net_geom->double_hpwl) &&
                      net_geom->double_hpwl > 0.0 &&
                      bias_weight != 0.0f);
  float fanout = static_cast<float>(conn.fanout);
  if (fanout < 1.0f)
  {
    fanout = 1.0f;
  }
  const float inv_fanout = 1.0f / fanout;
  float wl_weight = static_cast<float>(config_.wirelength_weight);
  if (wl_weight < 0.0f)
    wl_weight = 0.0f;
  if (wl_weight > 1.0f)
    wl_weight = 1.0f;
  float bias_scale = 0.0f;
  if (net_geom_ok)
  {
    bias_scale = bias_weight * inv_fanout *
                 static_cast<float>(net_geom->inv_double_hpwl);
  }

  // Pre-compute share_weight once per connection (optimization: avoid pow() per edge)
  // share_weight = pow(rnode_cost_weight, share_exponent)
  // rnode_cost_weight = 1 - criticality (non timing-driven: criticality=0, so rnode_cost_weight=1.0)
  float rnode_cost_weight = 1.0f - static_cast<float>(conn.criticality);
  if (rnode_cost_weight < 0.0f)
    rnode_cost_weight = 0.0f;
  if (rnode_cost_weight > 1.0f)
    rnode_cost_weight = 1.0f;
  // Optimization: skip pow() when rnode_cost_weight is 1.0 (common in non-timing-driven mode)
  float share_weight = (rnode_cost_weight == 1.0f) ? 1.0f
                                                   : static_cast<float>(
                                                         std::pow(static_cast<double>(rnode_cost_weight),
                                                                  config_.share_exponent));
  float rnode_wl_weight = rnode_cost_weight * (1.0f - wl_weight);
  float est_wl_weight = rnode_cost_weight * wl_weight;

  // Weighted A*: inflate heuristic in early iterations (reduces expansions)
  float astar_fac_effective = 1.0f;
  if (config_.astar_fac > 1.0)
  {
    astar_fac_effective = static_cast<float>(
        config_.astar_fac - config_.astar_fac_decay * static_cast<double>(routing_iter_));
    if (astar_fac_effective < 1.0f)
      astar_fac_effective = 1.0f;
  }
  float h_weight = est_wl_weight * astar_fac_effective;

  // (GV now uses sink reordering only — no per-expansion overhead)

  static thread_local DaryPriorityQueue<4, QueueEntry, QueueCompare> queue;
  queue.clear();
  std::size_t reserve_hint = 4096;
  if (explore_cap != 0)
  {
    reserve_hint = explore_cap;
  }
  else if (conn.hpwl > 0)
  {
    std::size_t hpwl = static_cast<std::size_t>(conn.hpwl);
    reserve_hint = hpwl * hpwl;
  }
  if (reserve_hint < 4096)
  {
    reserve_hint = 4096;
  }
  if (reserve_hint > 1000000)
  {
    reserve_hint = 1000000;
  }
  queue.reserve(reserve_hint);
  nrs_[source_node].stamp = current_stamp_;
  nrs_[source_node].best_g = 0.0f;
  nrs_[source_node].prev_node = kInvalidNodeId;

  auto fill_queue_entry = [&](QueueEntry *entry, std::uint32_t node_id, float f)
  {
    entry->node = node_id;
    entry->f = f;
    // Pack sort_key: higher value = higher priority = smaller f.
    // For non-negative IEEE-754 floats, bit pattern sorts identically to float value.
    std::uint32_t f_bits;
    std::memcpy(&f_bits, &f, sizeof(f_bits));
    std::uint32_t inv_f = ~f_bits; // smaller f → bigger inv_f → higher priority
    std::int16_t rank_val = 0;
    std::int16_t wire_val = -1;
    if (node_id < node_meta_.size())
    {
      const NodeMeta &m = node_meta_[node_id];
      rank_val = m.tile_rank;
      wire_val = m.wire_index;
    }
    else
    {
      rank_val = static_cast<std::int16_t>(
          std::max(std::min(tile_name_rank_invalid_, 32767), -32768));
    }
    // Convert signed int16 → unsigned (preserving sort order), then invert.
    std::uint16_t inv_rank = static_cast<std::uint16_t>(
        ~static_cast<std::uint16_t>(static_cast<std::int32_t>(rank_val) + 32768));
    std::uint16_t inv_wire = static_cast<std::uint16_t>(
        ~static_cast<std::uint16_t>(static_cast<std::int32_t>(wire_val) + 32768));
    entry->sort_key = (static_cast<std::uint64_t>(inv_f) << 32) |
                      (static_cast<std::uint64_t>(inv_rank) << 16) |
                      static_cast<std::uint64_t>(inv_wire);
  };

  QueueEntry start;
  fill_queue_entry(&start, source_node, 0.0f);
  nrs_[source_node].best_f = start.f;
  queue.push(start);
  std::uint32_t local_pops = 0;
  std::uint32_t local_pushes = 1; // source node already pushed

  int sink_begin_x = 0;
  int sink_begin_y = 0;
  bool sink_begin_ok = false;
  sink_begin_ok = GetNodeBeginXY(target_node, &sink_begin_x, &sink_begin_y);
  if (!sink_begin_ok)
  {
    sink_begin_ok = get_node_bbox_xy(target_node, &sink_begin_x, &sink_begin_y);
  }
  int sink_slr = kInvalidSlr;
  if (conn.is_cross_slr && sink_begin_ok)
  {
    if (target_node < node_end_slr_.size())
    {
      sink_slr = static_cast<int>(node_end_slr_[target_node]);
    }
    if (sink_slr < 0)
    {
      sink_slr = GetSlrIdForY(sink_begin_y);
    }
  }

  // Topo filter: pre-fetch sink embedding and sink coordinates
  // Always compute soft penalty (useful guidance even in early iters).
  // Hard floor only triggers for extreme negative scores (threshold=-0.40).
  const bool topo_filter_active = topo_active_ && topo_emb_.Enabled() &&
                                  target_node < static_cast<std::uint32_t>(topo_emb_.Size());
  TopoEmbEntry topo_sink_emb = {};
  int topo_sink_x = 0, topo_sink_y = 0;
  // Corridor filter: raw connection bbox without extension
  int corr_min_x = 0, corr_max_x = 0, corr_min_y = 0, corr_max_y = 0;
  if (topo_filter_active)
  {
    topo_sink_emb = topo_emb_.Get(target_node);
    topo_sink_x = sink_begin_ok ? sink_begin_x : 0;
    topo_sink_y = sink_begin_ok ? sink_begin_y : 0;
    // Corridor: raw source-to-sink coordinate range
    corr_min_x = std::min(conn.source_bbox_x, conn.target_bbox_x);
    corr_max_x = std::max(conn.source_bbox_x, conn.target_bbox_x);
    corr_min_y = std::min(conn.source_bbox_y, conn.target_bbox_y);
    corr_max_y = std::max(conn.source_bbox_y, conn.target_bbox_y);
  }

  auto finish_path = [&](std::uint32_t finish_node) -> bool
  {
    std::vector<std::uint32_t> node_rev;
    node_rev.reserve(512);

    std::uint32_t node = finish_node;
    node_rev.push_back(node);
    while (node != source_node)
    {
      if (node >= nrs_.size())
      {
        if (reason)
          *reason = PathfinderFailReason::INTERNAL;
        return false;
      }
      std::uint32_t prev = nrs_[node].prev_node;
      if (prev == kInvalidNodeId)
      {
        if (reason)
          *reason = PathfinderFailReason::INTERNAL;
        return false;
      }
      node = prev;
      node_rev.push_back(node);
    }

    std::reverse(node_rev.begin(), node_rev.end());

    if (out_node_path)
    {
      *out_node_path = std::move(node_rev);
    }
    if (expansions)
    {
      *expansions = expand_count;
    }
    return true;
  };

  while (!queue.empty())
  {
    ScopedNsTimer pop_timer(microbench_active ? &microbench.ns_pop : nullptr);
    QueueEntry current;
    {
      current = queue.top();
      queue.pop();
    }
    ++local_pops;
    if (current.node >= nrs_.size()) [[unlikely]]
    {
      continue;
    }
    if (nrs_[current.node].stamp != current_stamp_) [[unlikely]]
    {
      continue;
    }
    float current_g = nrs_[current.node].best_g;
    int current_end_y = 0;
    bool current_end_y_ok = false;
    {
      ScopedNsTimer nodeinfo_timer(
          microbench_active ? &microbench.ns_nodeinfo : nullptr);
      if (current.node < node_meta_.size())
      {
        current_end_y = static_cast<int>(node_meta_[current.node].end_y);
        current_end_y_ok = true;
      }
      else if (rwgraph_loaded_ && current.node < rwgraph_.nodes.size())
      {
        current_end_y = static_cast<int>(rwgraph_.nodes[current.node].end_y);
        current_end_y_ok = true;
      }
      else
      {
        RwRouteNodeInfo current_info = GetNodeInfo(current.node);
        current_end_y = static_cast<int>(current_info.end_y);
        current_end_y_ok = true;
      }
    }

    if (trace_active && trace_expanded < trace_max_expansions)
    {
      int pop_x = 0;
      int pop_y = 0;
      bool pop_xy_ok = GetNodeEndXY(current.node, &pop_x, &pop_y) ||
                       GetNodeTileXY(current.node, &pop_x, &pop_y);
      std::cout << "[trace] pop node=" << current.node;
      if (pop_xy_ok)
      {
        std::cout << " xy=(" << pop_x << "," << pop_y << ")";
      }
      std::cout << " g=" << current_g
                << " f=" << current.f
                << " queue=" << queue.size()
                << "\n";
      log_node_coords("pop", current.node);
    }

    pop_timer.Stop();

    if (is_target_node(current.node)) [[unlikely]]
    {
      if (pop_count)
        *pop_count = local_pops;
      if (push_count)
        *push_count = local_pushes;
      bool ok = finish_path(current.node);
      dump_trace_summary(ok ? "SUCCESS_POP" : "INTERNAL");
      dump_microbench(ok ? "SUCCESS_POP" : "INTERNAL");
      return ok;
    }

    if (explore_cap != 0 && expand_count >= explore_cap) [[unlikely]]
    {
      if (pop_count)
        *pop_count = local_pops;
      if (push_count)
        *push_count = local_pushes;
      if (reason)
        *reason = PathfinderFailReason::OVER_BUDGET;
      if (expansions)
        *expansions = expand_count;
      if (trace_active)
      {
        std::cout << "[trace] hit explore_cap=" << explore_cap
                  << " expansions=" << expand_count << "\n";
      }
      dump_trace_summary("OVER_BUDGET");
      dump_microbench("OVER_BUDGET");
      return false;
    }

    ++expand_count;
    if (microbench_active)
    {
      microbench.expansions += 1;
    }
    if (trace_active)
    {
      trace_expanded += 1;
    }

    bool early_exit = false;
    [[maybe_unused]] std::uint32_t trace_edges_logged = 0;
    auto process_edge = [&](std::uint32_t next_node)
    {
      if (microbench_active)
      {
        microbench.edge_process_calls += 1;
      }
      ScopedNsTimer filter_timer(microbench_active ? &microbench.ns_filter : nullptr);
      if (early_exit) [[unlikely]]
      {
        return;
      }
      if (iter_stats)
      {
        iter_filter_stats_.edges_total += 1;
      }
      if (next_node == kInvalidNodeId) [[unlikely]]
      {
        if (microbench_active)
        {
          microbench.edge_filter_blocked += 1;
          microbench.edge_filter_invalid += 1;
        }
        if (iter_stats)
        {
          iter_filter_stats_.edges_filtered += 1;
          iter_filter_stats_.next_invalid += 1;
        }
        if (trace_active)
        {
          trace_edges_filtered += 1;
          trace_state->filter_counts["next_invalid"] += 1;
          note_target_counts("next_invalid", next_node, false);
          if (trace_expanded <= trace_max_expansions &&
              trace_edges_logged < trace_max_edges)
          {
            std::cout << "[trace] edge to=invalid filter=next_invalid\n";
            trace_edges_logged += 1;
          }
        }
        if (microbench_active)
        {
          microbench.ns_filter_early += filter_timer.Stop();
        }
        return;
      }
      if (next_node >= nrs_.size()) [[unlikely]]
      {
        if (microbench_active)
        {
          microbench.edge_filter_blocked += 1;
          microbench.edge_filter_oob += 1;
        }
        if (iter_stats)
        {
          iter_filter_stats_.edges_filtered += 1;
          iter_filter_stats_.next_oob += 1;
        }
        if (trace_active)
        {
          trace_edges_filtered += 1;
          trace_state->filter_counts["next_oob"] += 1;
          note_target_counts("next_oob", next_node, false);
          if (trace_expanded <= trace_max_expansions &&
              trace_edges_logged < trace_max_edges)
          {
            std::cout << "[trace] edge to=" << next_node
                      << " filter=next_oob"
                      << " name=" << get_node_wire_name(next_node)
                      << "\n";
            trace_edges_logged += 1;
          }
        }
        if (microbench_active)
        {
          microbench.ns_filter_early += filter_timer.Stop();
        }
        return;
      }
      if (nrs_[next_node].stamp == current_stamp_)
      {
        if (microbench_active)
        {
          microbench.edge_filter_blocked += 1;
          microbench.edge_filter_visited += 1;
        }
        if (iter_stats)
        {
          iter_filter_stats_.edges_filtered += 1;
          iter_filter_stats_.visited += 1;
        }
        if (trace_active)
        {
          trace_edges_filtered += 1;
          trace_state->filter_counts["visited"] += 1;
          note_target_counts("visited", next_node, false);
          if (trace_expanded <= trace_max_expansions &&
              trace_edges_logged < trace_max_edges)
          {
            std::cout << "[trace] edge to=" << next_node
                      << " filter=visited"
                      << " name=" << get_node_wire_name(next_node)
                      << "\n";
            trace_edges_logged += 1;
          }
        }
        if (microbench_active)
        {
          microbench.ns_filter_early += filter_timer.Stop();
        }
        return;
      }

      int end_x = 0;
      int end_y = 0;
      bool end_xy_ok = false;
      bool end_xy_computed = false;
      LocalType next_local = LocalType::NONE;
      RwRouteNodeType next_type = RwRouteNodeType::NON_LOCAL;
      RwRouteIntentKind next_intent = RwRouteIntentKind::UNKNOWN;
      float next_delay = 0.0f;
      float next_base_cost = 0.0f;
      int next_length = 0;
      int next_begin_x = 0;
      int next_begin_y = 0;
      int next_end_x = 0;
      int next_end_y = 0;
      std::uint32_t next_tile_type_id = kInvalidNodeId;
      std::uint8_t next_flags = 0;
      {
        ScopedNsTimer nodeinfo_timer(
            microbench_active ? &microbench.ns_nodeinfo : nullptr);
        if (next_node < node_meta_.size())
        {
          // AoS: single cache-line read for all metadata fields.
          const NodeMeta &m = node_meta_[next_node];
          next_type = static_cast<RwRouteNodeType>(m.type);
          next_local = static_cast<LocalType>(m.local_type);
          if (m.intent >= 0)
          {
            next_intent = static_cast<RwRouteIntentKind>(m.intent);
          }
          next_delay = m.delay;
          next_base_cost = m.base_cost;
          next_length = static_cast<int>(m.length);
          next_begin_x = static_cast<int>(m.begin_x);
          next_begin_y = static_cast<int>(m.begin_y);
          next_end_x = static_cast<int>(m.end_x);
          next_end_y = static_cast<int>(m.end_y);
          next_tile_type_id = m.tile_type_id;
          next_flags = m.flags;
        }
        else
        {
          RwRouteNodeInfo info = GetNodeInfo(next_node);
          next_type = info.type;
          next_local = info.local_type;
          next_intent = info.intent;
          next_delay = info.delay;
          next_base_cost = info.base_cost;
          next_length = static_cast<int>(info.length);
          next_begin_x = static_cast<int>(info.begin_x);
          next_begin_y = static_cast<int>(info.begin_y);
          next_end_x = static_cast<int>(info.end_x);
          next_end_y = static_cast<int>(info.end_y);
          next_tile_type_id = info.base_tile_type_id;
          next_flags = ComputeNodeMetaFlags(next_type, next_intent);
        }
      }
      auto ensure_end_xy = [&]()
      {
        if (end_xy_computed)
        {
          return;
        }
        end_xy_computed = true;
        end_x = next_end_x;
        end_y = next_end_y;
        if (next_type == RwRouteNodeType::SUPER_LONG_LINE &&
            current_end_y_ok && current_end_y == end_y)
        {
          end_y = next_begin_y;
        }
        end_xy_ok = true;
      };

      const bool is_target = is_target_node(next_node);

      if (use_bbox && !is_target)
      {
        ensure_end_xy();
        if (end_xy_ok)
        {
          if (!(end_x > bbox.minx && end_x < bbox.maxx &&
                end_y > bbox.miny && end_y < bbox.maxy))
          {
            if (microbench_active)
            {
              microbench.edge_filter_blocked += 1;
              microbench.edge_filter_bbox += 1;
            }
            if (iter_stats)
            {
              iter_filter_stats_.edges_filtered += 1;
              iter_filter_stats_.bbox += 1;
            }
            if (trace_active)
            {
              trace_edges_filtered += 1;
              trace_state->filter_counts["bbox"] += 1;
              note_target_counts("bbox", next_node, false);
              if (trace_expanded <= trace_max_expansions &&
                  trace_edges_logged < trace_max_edges)
              {
                std::cout << "[trace] edge to=" << next_node
                          << " filter=bbox"
                          << " name=" << get_node_wire_name(next_node)
                          << "\n";
                trace_edges_logged += 1;
              }
            }
            if (microbench_active)
            {
              microbench.ns_filter_bbox += filter_timer.Stop();
            }
            return;
          }
        }
        else
        {
          bbox_missing_end_coords_ += 1;
          if (iter_stats)
          {
            iter_filter_stats_.bbox_missing_end += 1;
          }
        }
      }
      if (nrs_[next_node].blocked)
      {
        std::uint32_t owner = kConflictNetIndex;
        if (next_node < blocked_node_owner_.size())
        {
          owner = blocked_node_owner_[next_node];
        }
        bool allow_same_net = (owner == net_index);
        if (allow_same_net)
        {
          same_net_reuse_ += 1;
        }
        else
        {
          if (iter_stats)
          {
            iter_filter_stats_.edges_filtered += 1;
            iter_filter_stats_.blocked += 1;
          }
          if (microbench_active)
          {
            microbench.edge_filter_blocked += 1;
            microbench.edge_filter_blocked_node += 1;
          }
          if (trace_active)
          {
            trace_edges_filtered += 1;
            trace_state->filter_counts["blocked"] += 1;
            note_target_counts("blocked", next_node, false);
            if (trace_expanded <= trace_max_expansions &&
                trace_edges_logged < trace_max_edges)
            {
              std::cout << "[trace] edge to=" << next_node
                        << " filter=blocked"
                        << " name=" << get_node_wire_name(next_node)
                        << "\n";
              trace_edges_logged += 1;
            }
          }
          if (microbench_active)
          {
            microbench.ns_filter_blocked += filter_timer.Stop();
          }
          return;
        }
      }
      const bool next_is_pinfeed =
          (next_flags & kNodeMetaFlagPinfeedIntent) != 0;
      const bool next_is_laguna_pinfeed =
          (next_flags & kNodeMetaFlagLagunaPinfeed) != 0;
      const bool next_is_non_local =
          (next_flags & kNodeMetaFlagNonLocal) != 0;
      const bool next_is_sll =
          (next_flags & kNodeMetaFlagSuperLongLine) != 0;
      const bool is_exclusive_sink =
          (next_flags & kNodeMetaFlagExclusiveSink) != 0;
      const bool is_local_child = (next_local != LocalType::NONE);
      if (is_exclusive_sink && excl_debug_enabled_)
      {
        (void)AllowExclusiveSinkAccess(conn, next_node);
      }
      if (!is_target && !is_exclusive_sink &&
          (is_local_child || next_is_non_local) && filter_local_access)
      {
        bool allow_local_access = true;
        if (local_access_reuse_sink && local_access_sink_ok)
        {
          RwRouteNodeInfo child_info;
          child_info.type = next_type;
          child_info.intent = next_intent;
          child_info.end_x = static_cast<std::int16_t>(next_end_x);
          child_info.end_y = static_cast<std::int16_t>(next_end_y);
          child_info.begin_x = static_cast<std::int16_t>(next_begin_x);
          child_info.begin_y = static_cast<std::int16_t>(next_begin_y);
          child_info.local_type = next_local;
          child_info.base_tile_type_id = next_tile_type_id;
          allow_local_access =
              AllowLocalAccessWithNodeInfo(conn,
                                           next_node,
                                           child_info,
                                           local_access_sink_info,
                                           filter_local_access);
        }
        else
        {
          allow_local_access = AllowLocalAccess(conn, next_node);
        }
        if (!allow_local_access)
        {
          if (microbench_active)
          {
            microbench.edge_filter_blocked += 1;
            microbench.edge_filter_local_access += 1;
          }
          local_access_filtered_ += 1;
          if (iter_stats)
          {
            iter_filter_stats_.edges_filtered += 1;
            iter_filter_stats_.local_access += 1;
          }
          if (trace_active)
          {
            trace_edges_filtered += 1;
            trace_state->filter_counts["local_access"] += 1;
            note_target_counts("local_access", next_node, false);
            if (trace_expanded <= trace_max_expansions &&
                trace_edges_logged < trace_max_edges)
            {
              std::cout << "[trace] edge to=" << next_node
                        << " filter=local_access"
                        << " name=" << get_node_wire_name(next_node)
                        << "\n";
              trace_edges_logged += 1;
            }
          }
          if (microbench_active)
          {
            microbench.ns_filter_local_access += filter_timer.Stop();
          }
          return;
        }
      }
      if (!is_target && next_is_non_local && !config_.use_uturn_nodes &&
          next_delay > 10000.0f)
      {
        if (microbench_active)
        {
          microbench.edge_filter_blocked += 1;
          microbench.edge_filter_uturn += 1;
        }
        if (iter_stats)
        {
          iter_filter_stats_.edges_filtered += 1;
        }
        if (trace_active)
        {
          trace_edges_filtered += 1;
          trace_state->filter_counts["uturn"] += 1;
          note_target_counts("uturn", next_node, false);
          if (trace_expanded <= trace_max_expansions &&
              trace_edges_logged < trace_max_edges)
          {
            std::cout << "[trace] edge to=" << next_node
                      << " filter=uturn"
                      << " name=" << get_node_wire_name(next_node)
                      << "\n";
            trace_edges_logged += 1;
          }
        }
        if (microbench_active)
        {
          microbench.ns_filter_uturn += filter_timer.Stop();
        }
        return;
      }
      if (!is_target && next_is_laguna_pinfeed)
      {
        bool allow_laguna = true;
        if (!is_cross_slr || sink_slr == kInvalidSlr)
        {
          allow_laguna = false;
        }
        else
        {
          int child_y = 0;
          ensure_end_xy();
          if (end_xy_ok)
          {
            child_y = end_y;
          }
          int child_slr = GetSlrIdForY(child_y);
          if (child_slr == kInvalidSlr || child_slr == sink_slr)
          {
            allow_laguna = false;
          }
        }
        if (!allow_laguna)
        {
          if (microbench_active)
          {
            microbench.edge_filter_blocked += 1;
            microbench.edge_filter_laguna += 1;
          }
          if (iter_stats)
          {
            iter_filter_stats_.edges_filtered += 1;
            iter_filter_stats_.laguna_pinfeed += 1;
          }
          if (trace_active)
          {
            trace_edges_filtered += 1;
            trace_state->filter_counts["laguna_pinfeed"] += 1;
            note_target_counts("laguna_pinfeed", next_node, false);
            if (trace_expanded <= trace_max_expansions &&
                trace_edges_logged < trace_max_edges)
            {
              std::cout << "[trace] edge to=" << next_node
                        << " filter=laguna_pinfeed"
                        << " name=" << get_node_wire_name(next_node)
                        << "\n";
              trace_edges_logged += 1;
            }
          }
          if (microbench_active)
          {
            microbench.ns_filter_laguna += filter_timer.Stop();
          }
          return;
        }
      }
      // === Topo embedding: phased hard-prune / soft-penalty filter ===
      // kHard: fast struct-only prune (no DirScore, no penalty)
      // kSoft: full combined score with soft A* cost penalty
      float topo_penalty = 0.0f;
      if (topo_filter_active && !is_target && sink_begin_ok)
      {
        // Only filter wire-type nodes (directional routing wires)
        bool is_wire_intent =
            next_intent == RwRouteIntentKind::NODE_HSINGLE ||
            next_intent == RwRouteIntentKind::NODE_VSINGLE ||
            next_intent == RwRouteIntentKind::NODE_HDOUBLE ||
            next_intent == RwRouteIntentKind::NODE_VDOUBLE ||
            next_intent == RwRouteIntentKind::NODE_HLONG ||
            next_intent == RwRouteIntentKind::NODE_VLONG ||
            next_intent == RwRouteIntentKind::NODE_HQUAD ||
            next_intent == RwRouteIntentKind::NODE_VQUAD ||
            next_intent == RwRouteIntentKind::NODE_SINGLE ||
            next_intent == RwRouteIntentKind::NODE_DOUBLE ||
            next_intent == RwRouteIntentKind::NODE_HLONG6 ||
            next_intent == RwRouteIntentKind::NODE_HLONG10 ||
            next_intent == RwRouteIntentKind::NODE_VLONG7 ||
            next_intent == RwRouteIntentKind::NODE_VLONG12;
        if (is_wire_intent)
        {
          if (topo_mode_ == TopoMode::kHard)
          {
            // Corridor filter: prune wire nodes whose orthogonal offset
            // from the source-sink corridor exceeds per-intent limits
            // derived from embedding-space analysis.
            // Only active in early iters where search space is largest;
            // later iters need full flexibility for rerouting.
            // Controlled by config_.topo_corridor_max_iter (0 = disabled).
            if (config_.topo_corridor_max_iter > 0 &&
                routing_iter_ <= static_cast<std::uint32_t>(config_.topo_corridor_max_iter))
            {
              if (!end_xy_computed)
              {
                ensure_end_xy();
              }
              if (!TopoEmbedding::CorridorCheck(next_intent, end_x, end_y,
                                                corr_min_x, corr_max_x,
                                                corr_min_y, corr_max_y))
              {
                topo_filter_count_++;
                if (trace_active)
                {
                  trace_edges_filtered += 1;
                  if (trace_expanded <= trace_max_expansions &&
                      trace_edges_logged < trace_max_edges)
                  {
                    std::cout << "[trace] edge to=" << next_node
                              << " filter=corridor"
                              << " intent=" << static_cast<int>(next_intent)
                              << " end=(" << end_x << "," << end_y << ")"
                              << " corr=[" << corr_min_x << "," << corr_max_x
                              << "]x[" << corr_min_y << "," << corr_max_y << "]"
                              << " name=" << get_node_wire_name(next_node)
                              << "\n";
                    trace_edges_logged += 1;
                  }
                }
                if (microbench_active)
                  microbench.edge_filter_blocked += 1;
                return;
              }
            }

            // HARD mode: direction-based A* cost penalty.
            // Penalizes edges whose wire direction moves AWAY from the sink.
            // No embedding table access → no 160MB cache pollution.
            int intent_dx = 0, intent_dy = 0;
            TopoEmbedding::IntentDirection(static_cast<int>(next_intent),
                                           next_begin_x, next_begin_y,
                                           end_x, end_y,
                                           &intent_dx, &intent_dy);
            int delta_x = topo_sink_x - end_x;
            int delta_y = topo_sink_y - end_y;
            int dist = std::abs(delta_x) + std::abs(delta_y);
            if (dist > 0)
            {
              float align = static_cast<float>(intent_dx * delta_x + intent_dy * delta_y) / static_cast<float>(dist);
              if (align < 0.0f)
              {
                // Wire moves away from sink → penalize proportionally
                topo_penalty += (-align) * config_.topo_penalty_weight;
              }
            }
            topo_pass_count_++;
          }
          else // kSoft
          {
            // SOFT mode: full combined score with embedding + direction + soft penalty
            float struct_dot = TopoEmbedding::NormDot(topo_emb_.Get(next_node), topo_sink_emb);
            if (!end_xy_computed)
            {
              ensure_end_xy();
            }
            int intent_dx = 0, intent_dy = 0;
            TopoEmbedding::IntentDirection(static_cast<int>(next_intent),
                                           next_begin_x, next_begin_y,
                                           end_x, end_y,
                                           &intent_dx, &intent_dy);
            float dir_score = TopoEmbedding::DirScore(end_x, end_y,
                                                      topo_sink_x, topo_sink_y,
                                                      intent_dx, intent_dy);

            float score = TopoEmbedding::CombinedScore(struct_dot, dir_score,
                                                       config_.topo_lambda);

            // Conservative hard floor
            if (score < topo_threshold_)
            {
              topo_filter_count_++;
              if (trace_active)
              {
                trace_edges_filtered += 1;
                if (trace_expanded <= trace_max_expansions &&
                    trace_edges_logged < trace_max_edges)
                {
                  std::cout << "[trace] edge to=" << next_node
                            << " filter=topo score=" << score
                            << " thresh=" << topo_threshold_
                            << " struct=" << struct_dot
                            << " dir=" << dir_score
                            << " name=" << get_node_wire_name(next_node)
                            << "\n";
                  trace_edges_logged += 1;
                }
              }
              if (microbench_active)
                microbench.edge_filter_blocked += 1;
              return;
            }
            // Soft penalty for negative combined score
            if (score < 0.0f)
            {
              topo_penalty = (-score) * config_.topo_penalty_weight;
            }
            topo_pass_count_++;
          }
        }
      }
      std::uint16_t cap = Capacity(next_node);
      std::uint16_t same = 0;
      if (cache_same_enabled_)
      {
        NodeRouteState &nrs = nrs_[next_node];
        if (nrs.same_cache_stamp == same_cache_run_stamp_)
        {
          same = nrs.same_cache_value;
        }
        else
        {
          same = CountConnectionsOfUser(next_node, net_index);
          nrs.same_cache_stamp = same_cache_run_stamp_;
          nrs.same_cache_value = same;
        }
      }
      else
      {
        same = CountConnectionsOfUser(next_node, net_index);
      }

      // Use pre-computed share_weight (optimization: moved outside loop to avoid pow() per edge)
      std::uint16_t share_same = same;
      if (!rwgraph_loaded_ && !is_target && next_is_pinfeed)
      {
        if (share_same > 1)
        {
          share_same = 1;
        }
      }
      float sharing_factor =
          1.0f + share_weight * static_cast<float>(share_same);
      float inv_share = 1.0f / sharing_factor;

      // RWRoute-aligned willOverUse check:
      // willOverUse = occ > capacity || (occ == capacity && countSourceUses == 0)
      int current_occ = static_cast<int>(nrs_[next_node].occ);
      bool will_overuse = (current_occ > static_cast<int>(cap)) ||
                          (current_occ == static_cast<int>(cap) && same == 0);

      int occ_for_present = current_occ;
      if (same > 0 && occ_for_present > 0)
      {
        occ_for_present -= 1;
      }
      int delta = occ_for_present + 1 - static_cast<int>(cap);
      if (delta < 0)
      {
        delta = 0;
      }
      float present = 1.0f + pres_fac * static_cast<float>(delta);
      float hist = 1.0f + hist_fac * static_cast<float>(nrs_[next_node].hist);
      float base_cost = next_base_cost;
      int len = next_length;
      if (len < 0)
      {
        len = 0;
      }
      if (base_cost < 0.0f)
      {
        base_cost = 0.0f;
      }

      if ((net_geom_ok && !is_target && !next_is_sll) ||
          !target_coords.empty())
      {
        ensure_end_xy();
      }

      [[maybe_unused]] std::uint64_t filter_pass_ns = filter_timer.Stop();
      if (microbench_active)
      {
        microbench.edge_filter_pass += 1;
        microbench.ns_filter_prepare += filter_pass_ns;
      }

      float new_g = 0.0f;
      float dist_to_sink = 0.0f;
      float new_f = 0.0f;
      {
        ScopedNsTimer cost_timer(microbench_active ? &microbench.ns_cost : nullptr);
        float node_cost = base_cost * present * hist * inv_share;
        float bias_cost = 0.0f;
        if (net_geom_ok &&
            !is_target &&
            !next_is_sll &&
            end_xy_ok)
        {
          float dx = std::abs(static_cast<float>(end_x) -
                              static_cast<float>(net_geom->x_center));
          float dy = std::abs(static_cast<float>(end_y) -
                              static_cast<float>(net_geom->y_center));
          float dist = dx + dy;
          float bias = base_cost * bias_scale * dist;
          if (!std::isfinite(bias))
          {
            bias = 0.0f;
          }
          bias_cost = bias;
        }
        // GV field discount: reduce congestion cost for nodes inside
        // the Steiner corridor to guide A* towards tree-aligned paths.
        float gv_disc = 1.0f;
        if (gv_active_ && gv_field_.Active() && end_xy_ok && !is_target)
        {
          gv_disc = gv_field_.GetDiscount(end_x, end_y,
                                          static_cast<int16_t>(next_intent), gv_params_);
          if (gv_disc < 1.0f)
            gv_discount_count_++;
        }

        float node_cost_total = rnode_cost_weight * (node_cost * gv_disc + bias_cost);

        // Topo soft penalty: adds cost for edges with negative combined score
        float topo_cost = topo_penalty * base_cost;

        float length_cost =
            rnode_wl_weight * static_cast<float>(len) * inv_share;
        new_g = current_g + node_cost_total + length_cost + hop_penalty + topo_cost;
        if (end_xy_ok && !target_coords.empty())
        {
          int best = std::numeric_limits<int>::max();
          int child_slr = kInvalidSlr;
          if (is_cross_slr)
          {
            if (next_node < node_end_slr_.size())
            {
              child_slr = static_cast<int>(node_end_slr_[next_node]);
            }
            if (child_slr < 0)
            {
              child_slr = GetSlrIdForY(end_y);
            }
          }
          for (const auto &target : target_coords)
          {
            int delta_x = std::abs(end_x - target.x);
            int delta_y = std::abs(end_y - target.y);
            if (is_cross_slr)
            {
              int target_slr = target.slr;
              if (target_slr != kInvalidSlr && child_slr != kInvalidSlr)
              {
                int delta_slr = std::abs(target_slr - child_slr);
                if (delta_slr != 0)
                {
                  if (delta_slr == 1 && rw_hints_sll_length_ > 0)
                  {
                    int overshoot_by = delta_y - rw_hints_sll_length_;
                    if (overshoot_by < 0)
                    {
                      delta_y = rw_hints_sll_length_ - overshoot_by;
                    }
                  }
                  int detour = ComputeLagunaDetourX(end_x, target.x);
                  if (detour >= 0 && detour > delta_x)
                  {
                    delta_x = detour;
                  }
                }
              }
            }
            int dist = delta_x + delta_y;
            if (dist < best)
            {
              best = dist;
            }
          }
          if (best != std::numeric_limits<int>::max())
          {
            dist_to_sink = static_cast<float>(best);
          }
        }
        new_f = new_g + h_weight * dist_to_sink * inv_share;
      }
      if (microbench_active)
      {
        microbench.edge_cost_evaluated += 1;
      }
      if (trace_active &&
          trace_expanded <= trace_max_expansions &&
          trace_edges_logged < trace_max_edges)
      {
        if (!end_xy_computed)
        {
          ensure_end_xy();
        }
        std::cout << "[trace] edge to=" << next_node
                  << " xy=(" << end_x << "," << end_y << ")"
                  << " g=" << new_g
                  << " f=" << new_f
                  << " base=" << base_cost
                  << " present=" << present
                  << " hist=" << hist
                  << " occ=" << current_occ
                  << " cap=" << cap
                  << " share=" << sharing_factor
                  << " same=" << same
                  << " len=" << len
                  << " dist=" << dist_to_sink
                  << " will_overuse=" << (will_overuse ? 1 : 0)
                  << " name=" << get_node_wire_name(next_node)
                  << "\n";
        trace_edges_logged += 1;
      }
      if (nrs_[next_node].stamp != current_stamp_)
      {
        NodeRouteState &nrs_next = nrs_[next_node];
        nrs_next.stamp = current_stamp_;
        nrs_next.best_g = new_g;
        nrs_next.best_f = new_f;
        nrs_next.prev_node = current.node;

        const bool target_is_exclusive =
            (conn.sink_type != LocalSinkType::NONE &&
             conn.prefilled_exclusive_sink);
        // Use RWRoute-aligned will_overuse computed above
        if (is_target &&
            (target_is_exclusive || !will_overuse))
        {
          if (!early_exit)
          {
            early_exit = true;
            queue.clear(); // RWRoute behavior: keep only the chosen target
            if (trace_active)
            {
              std::cout << "[trace] early_exit target node=" << next_node
                        << " will_overuse=" << (will_overuse ? 1 : 0) << "\n";
            }
          }
        }

        {
          ScopedNsTimer push_timer(microbench_active ? &microbench.ns_push : nullptr);
          QueueEntry next;
          fill_queue_entry(&next, next_node, new_f);
          queue.push(next);
        }
        if (microbench_active)
        {
          microbench.edge_pushed += 1;
        }
        ++local_pushes;
        if (trace_active)
        {
          trace_edges_accepted += 1;
          note_target_counts("accepted", next_node, true);
        }
      }
    };

    if (current.node + 1 < rwgraph_.edge_offsets.size())
    {
      std::uint32_t edge_begin = rwgraph_.edge_offsets[current.node];
      std::uint32_t edge_end = rwgraph_.edge_offsets[current.node + 1];
      if (edge_begin < edge_end)
      {
        __builtin_prefetch(&rwgraph_.edge_to[edge_begin], 0, 1);
        std::uint32_t edge_next = edge_begin + 16;
        if (edge_next < edge_end)
        {
          __builtin_prefetch(&rwgraph_.edge_to[edge_next], 0, 1);
        }
      }
      for (std::uint32_t edge_idx = edge_begin;
           edge_idx < edge_end;
           ++edge_idx)
      {
        if (early_exit) [[unlikely]]
        {
          break;
        }
        std::uint32_t next_node = rwgraph_.edge_to[edge_idx];
        // Prefetch per-node data for the NEXT edge while processing
        // the current one. With the merged NodePair layout, one prefetch
        // brings BOTH nrs (stamp check) AND meta (cost computation) into
        // the same 64-byte cache line — halving L3 misses per edge.
        if (edge_idx + 1 < edge_end)
        {
          std::uint32_t pf_node = rwgraph_.edge_to[edge_idx + 1];
          __builtin_prefetch(&node_data_[pf_node], 0, 0);
        }
        if (microbench_active)
        {
          microbench.edge_prefilter_checked += 1;
        }
        const char *edge_reason = nullptr;
        bool route_edge_ok = false;
        {
          ScopedNsTimer prefilter_timer(
              microbench_active ? &microbench.ns_prefilter : nullptr);
          route_edge_ok =
              IsRoutingEdge(next_node, trace_active ? &edge_reason : nullptr);
        }
        if (!route_edge_ok)
        {
          if (microbench_active)
          {
            microbench.edge_prefilter_blocked += 1;
          }
          if (trace_active)
          {
            if (edge_reason)
            {
              trace_state->prefilter_counts[edge_reason] += 1;
            }
            else
            {
              trace_state->prefilter_counts["routing_edge"] += 1;
            }
          }
          continue;
        }
        if (trace_active)
        {
          const bool edge_is_target = is_target_node(next_node);
          trace_edges_total += 1;
          if (edge_is_target)
          {
            trace_target_node_edges += 1;
          }
        }
        process_edge(next_node);
      }
    }
  }

  if (pop_count)
    *pop_count = local_pops;
  if (push_count)
    *push_count = local_pushes;
  if (reason)
  {
    *reason = PathfinderFailReason::NO_PATH;
  }
  if (expansions)
  {
    *expansions = expand_count;
  }
  dump_trace_summary("NO_PATH");
  dump_microbench("NO_PATH");
  return false;
}

bool RouteEnginePathfinder::RouteOneConnection(RoutedConn *conn,
                                               double pres_fac_runtime,
                                               PathfinderFailReason *reason,
                                               std::uint32_t *expansions,
                                               std::uint32_t *pop_count,
                                               std::uint32_t *push_count)
{
  if (conn == nullptr)
  {
    if (reason)
      *reason = PathfinderFailReason::INTERNAL;
    return false;
  }
  if (!conn->endpoint_ok)
  {
    if (reason)
      *reason = PathfinderFailReason::NO_ENDPOINT;
    return false;
  }

  std::uint32_t explore_cap = config_.max_explore_nodes;
  if (explore_cap != 0)
  {
    std::uint64_t scaled = explore_cap;
    if (conn->bbox.valid)
    {
      int w = conn->bbox.maxx - conn->bbox.minx + 1;
      int h = conn->bbox.maxy - conn->bbox.miny + 1;
      if (w > 0 && h > 0)
      {
        std::uint64_t area = static_cast<std::uint64_t>(w) *
                             static_cast<std::uint64_t>(h);
        scaled = area * 8;
      }
    }
    if (conn->hpwl > 0)
    {
      std::uint64_t hpwl = conn->hpwl;
      std::uint64_t hpwl_cap = hpwl * hpwl;
      if (hpwl_cap > scaled)
      {
        scaled = hpwl_cap;
      }
    }
    if (scaled > explore_cap)
    {
      scaled = explore_cap;
    }
    explore_cap = static_cast<std::uint32_t>(scaled);
  }
  conn->last_cap = explore_cap;

  // --- GV: per-net Steiner field building ---
  // Build potential field once per net (when net_index changes).
  // Collects all sink coordinates for this net, constructs Steiner tree,
  // and rasterizes directional corridors onto the field grid.
  if (gv_active_ && conn->key.net_index != gv_last_net_)
  {
    gv_last_net_ = conn->key.net_index;
    gv_field_ = SteinerField(); // reset

    std::uint32_t ni = conn->key.net_index;
    bool build_ok = false;
    if (ni < gv_net_conn_indices_.size())
    {
      auto &conn_indices = gv_net_conn_indices_[ni];
      int num_sinks = static_cast<int>(conn_indices.size());
      if (num_sinks >= gv_params_.min_sinks &&
          num_sinks <= gv_params_.max_sinks &&
          conn->fanout <= static_cast<std::uint32_t>(config_.gv_fanout_limit) &&
          !conn->is_cross_slr)
      {
        // Collect source + sink coordinates
        bool has_source = false;
        int src_x = 0, src_y = 0;
        std::vector<int> sink_xs, sink_ys;
        sink_xs.reserve(num_sinks);
        sink_ys.reserve(num_sinks);
        for (std::uint32_t ci : conn_indices)
        {
          auto &c = conns_[ci];
          if (!has_source && c.source_bbox_valid)
          {
            src_x = c.source_bbox_x;
            src_y = c.source_bbox_y;
            has_source = true;
          }
          if (c.target_bbox_valid)
          {
            sink_xs.push_back(c.target_bbox_x);
            sink_ys.push_back(c.target_bbox_y);
          }
        }
        if (has_source && !sink_xs.empty())
        {
          gv_field_.Build(src_x, src_y,
                          sink_xs.data(), sink_ys.data(),
                          static_cast<int>(sink_xs.size()),
                          static_cast<int>(routing_iter_),
                          gv_params_, &gv_manager_);
          build_ok = true;
          gv_build_count_++;
        }
      }
    }
    if (!build_ok)
    {
      gv_skip_count_++;
    }
  }

  std::vector<std::uint32_t> node_path;
  bool ok = false;

  // --- DBB: per-connection bbox tightening for early iterations ---
  // Save original bbox and compute tighter version with reduced ext margins.
  // This reduces search space in early low-congestion iterations.
  const BBox original_bbox = conn->bbox;
  const bool dbb_active = dbb_runtime_enabled_ &&
                          config_.dbb_enabled &&
                          config_.use_bbox &&
                          conn->bbox.valid &&
                          !conn->is_cross_slr &&
                          conn->fanout <= static_cast<std::uint32_t>(config_.dbb_fanout_limit) &&
                          (config_.dbb_max_active_iter == 0 ||
                           routing_iter_ <= static_cast<std::uint32_t>(config_.dbb_max_active_iter)) &&
                          conn->source_bbox_valid &&
                          conn->target_bbox_valid;

  if (dbb_active)
  {
    // Adaptive DBB relaxation: when congestion persists (iter>=5, overused>100),
    // double the relax rate to let DBB exit faster and avoid long tails.
    int effective_relax = config_.dbb_relax_per_iter;
    if (routing_iter_ >= 5 && smart_last_overused_ > 100)
      effective_relax *= 2;

    // Compute tight ext values: start from dbb_margin and relax by iteration
    int tight_ext_x = config_.dbb_margin_x +
                      effective_relax * static_cast<int>(routing_iter_);
    int tight_ext_y = config_.dbb_margin_y +
                      effective_relax * static_cast<int>(routing_iter_);
    // Don't exceed original ext values (no point)
    tight_ext_x = std::min(tight_ext_x, config_.bbox_ext_x);
    tight_ext_y = std::min(tight_ext_y, config_.bbox_ext_y);

    // Only tighten if actually smaller than original ext
    if (tight_ext_x < config_.bbox_ext_x || tight_ext_y < config_.bbox_ext_y)
    {
      // Recompute core bbox from source + target + alt_target coords
      int core_minx = std::min(conn->source_bbox_x, conn->target_bbox_x);
      int core_maxx = std::max(conn->source_bbox_x, conn->target_bbox_x);
      int core_miny = std::min(conn->source_bbox_y, conn->target_bbox_y);
      int core_maxy = std::max(conn->source_bbox_y, conn->target_bbox_y);
      for (std::size_t aidx = 0; aidx < conn->alt_target_nodes.size(); ++aidx)
      {
        if (aidx < conn->alt_target_bbox_valid.size() &&
            conn->alt_target_bbox_valid[aidx])
        {
          core_minx = std::min(core_minx, conn->alt_target_bbox_x[aidx]);
          core_maxx = std::max(core_maxx, conn->alt_target_bbox_x[aidx]);
          core_miny = std::min(core_miny, conn->alt_target_bbox_y[aidx]);
          core_maxy = std::max(core_maxy, conn->alt_target_bbox_y[aidx]);
        }
      }
      // Include net center if available
      if (conn->key.net_index < net_geoms_.size())
      {
        const NetGeom &geom = net_geoms_[conn->key.net_index];
        if (geom.ok)
        {
          int cx = static_cast<int>(std::ceil(geom.x_center));
          int cy = static_cast<int>(std::ceil(geom.y_center));
          core_minx = std::min(core_minx, cx);
          core_maxx = std::max(core_maxx, cx);
          core_miny = std::min(core_miny, cy);
          core_maxy = std::max(core_maxy, cy);
        }
      }
      conn->bbox.minx = core_minx - tight_ext_x;
      conn->bbox.maxx = core_maxx + tight_ext_x;
      conn->bbox.miny = core_miny - tight_ext_y;
      conn->bbox.maxy = core_maxy + tight_ext_y;
      if (conn->bbox.minx < -1)
        conn->bbox.minx = -1;
      if (conn->bbox.miny < -1)
        conn->bbox.miny = -1;
    }
  }

  {
    ScopedTimer astar_timer(&astar_iter_sec_);
    ok = RunAStar(*conn, pres_fac_runtime, explore_cap,
                  &node_path, reason, expansions,
                  pop_count, push_count);
  }
  astar_iter_expansions_ += expansions ? *expansions : 0;

  // Stage 2: tight bbox failed → retry with original full bbox
  if (!ok && dbb_active)
  {
    conn->bbox = original_bbox;
    node_path.clear();
    std::uint32_t fb_exp = 0, fb_pop = 0, fb_push = 0;
    {
      ScopedTimer astar_timer2(&astar_iter_sec_);
      ok = RunAStar(*conn, pres_fac_runtime, explore_cap,
                    &node_path, reason, &fb_exp, &fb_pop, &fb_push);
    }
    astar_iter_expansions_ += fb_exp;
    if (expansions)
      *expansions += fb_exp;
    if (pop_count)
      *pop_count += fb_pop;
    if (push_count)
      *push_count += fb_push;
    if (ok)
    {
      dbb_fallback_count_ += 1;
    }
  }
  // Stage 3: full bbox also failed → retry with bbox disabled
  if (!ok && config_.use_bbox)
  {
    conn->bbox = original_bbox;
    bool saved_bbox = config_.use_bbox;
    config_.use_bbox = false;
    node_path.clear();
    std::uint32_t fb_exp = 0, fb_pop = 0, fb_push = 0;
    {
      ScopedTimer astar_timer3(&astar_iter_sec_);
      ok = RunAStar(*conn, pres_fac_runtime, 0 /* unlimited */,
                    &node_path, reason, &fb_exp, &fb_pop, &fb_push);
    }
    astar_iter_expansions_ += fb_exp;
    if (expansions)
      *expansions += fb_exp;
    if (pop_count)
      *pop_count += fb_pop;
    if (push_count)
      *push_count += fb_push;
    config_.use_bbox = saved_bbox;
  }

  // Restore original bbox for future iterations
  conn->bbox = original_bbox;

  if (!ok)
  {
    return false;
  }
  conn->node_path = std::move(node_path);
  if (!conn->node_path.empty())
  {
    conn->selected_target_node = conn->node_path.back();
    conn->selected_target_is_alt =
        (conn->selected_target_node != conn->target_node);
    conn->selected_target_pin = RoutedConn::AltTargetPin();
    if (conn->selected_target_is_alt)
    {
      for (std::size_t i = 0; i < conn->alt_target_nodes.size(); ++i)
      {
        if (conn->alt_target_nodes[i] == conn->selected_target_node)
        {
          if (i < conn->alt_target_pins.size())
          {
            conn->selected_target_pin = conn->alt_target_pins[i];
          }
          break;
        }
      }
    }
  }
  return true;
}

bool RouteEnginePathfinder::PathTouchesOveruse(
    const RoutedConn &conn,
    const std::vector<std::uint32_t> &overused_stamp,
    std::uint32_t stamp_value) const
{
  if (conn.node_path.size() < 2)
  {
    return false;
  }
  for (std::size_t i = 1; i < conn.node_path.size(); ++i)
  {
    std::uint32_t node = conn.node_path[i];
    if (node < overused_stamp.size() &&
        overused_stamp[node] == stamp_value)
    {
      return true;
    }
  }
  return false;
}

bool RouteEnginePathfinder::RouteAllNets(PathfinderStats *out_stats)
{
  auto start_time = std::chrono::steady_clock::now();

  bbox_sll_expand_ = 0;
  LoadRwHintsIfNeeded();
  LoadRwGraphConnsIfNeeded();
  if (!LoadRwGraphMaskIfNeeded())
  {
    return false;
  }
  BuildNodeSlrCache();

  trace_auto_overused_ = false;
  trace_auto_key_set_ = false;
  trace_auto_net_ = kInvalidNetIndex;
  trace_auto_stub_ = kInvalidNetIndex;
  trace_env_key_set_ =
      GetEnvU32("ETROUTE_PF_TRACE_NET", &trace_env_net_) &&
      GetEnvU32("ETROUTE_PF_TRACE_STUB", &trace_env_stub_);
  if (trace_env_key_set_)
  {
    std::cout << "[route] pf-trace-key net=" << trace_env_net_
              << " stub=" << trace_env_stub_ << "\n";
  }
  trace_endpoints_ = false;
  std::uint32_t trace_endpoints_flag = 0;
  if (GetEnvU32("ETROUTE_PF_TRACE_ENDPOINTS", &trace_endpoints_flag))
  {
    trace_endpoints_ = (trace_endpoints_flag != 0);
  }
  if (trace_endpoints_)
  {
    std::cout << "[route] pf-trace-endpoints=1\n";
  }
  excl_debug_enabled_ = false;
  excl_debug_key_set_ = false;
  excl_debug_net_ = kInvalidNetIndex;
  excl_debug_stub_ = kInvalidNetIndex;
  excl_debug_printed_ = 0;
  excl_debug_reject_not_pinbounce_ = 0;
  excl_debug_reject_no_user_ = 0;
  std::uint32_t excl_debug_flag = 0;
  if (GetEnvU32("ETROUTE_PF_EXCL_DEBUG", &excl_debug_flag))
  {
    excl_debug_enabled_ = (excl_debug_flag != 0);
  }
  std::uint32_t excl_net = kInvalidNetIndex;
  std::uint32_t excl_stub = kInvalidNetIndex;
  if (GetEnvU32("ETROUTE_PF_EXCL_DEBUG_NET", &excl_net) &&
      GetEnvU32("ETROUTE_PF_EXCL_DEBUG_STUB", &excl_stub))
  {
    excl_debug_key_set_ = true;
    excl_debug_net_ = excl_net;
    excl_debug_stub_ = excl_stub;
  }
  else if (trace_env_key_set_)
  {
    excl_debug_key_set_ = true;
    excl_debug_net_ = trace_env_net_;
    excl_debug_stub_ = trace_env_stub_;
  }
  GetEnvU32("ETROUTE_PF_EXCL_DEBUG_MAX", &excl_debug_max_);
  if (excl_debug_enabled_)
  {
    std::cout << "[route] pf-excl-debug=1"
              << " key="
              << (excl_debug_key_set_ ? "1" : "0")
              << " net=" << excl_debug_net_
              << " stub=" << excl_debug_stub_
              << " max=" << excl_debug_max_
              << "\n";
  }
  LoadExclusiveSinkAllowlist();
  if (IsExclusiveSinkRelaxed())
  {
    std::cout << "[route] relax_exclusive_sink=1\n";
  }
  std::uint32_t trace_auto = 0;
  if (GetEnvU32("ETROUTE_PF_TRACE_AUTO_OVERUSED", &trace_auto))
  {
    trace_auto_overused_ = (trace_auto != 0);
  }
  if (trace_auto_overused_)
  {
    std::cout << "[route] pf-trace-auto-overused=1\n";
  }

  iter_filter_stats_enabled_ = false;
  std::uint32_t iter_filter_stats_flag = 0;
  if (GetEnvU32("ETROUTE_PF_ITER_FILTER_STATS", &iter_filter_stats_flag))
  {
    iter_filter_stats_enabled_ = (iter_filter_stats_flag != 0);
  }
  if (iter_filter_stats_enabled_)
  {
    std::cout << "[route] pf-iter-filter-stats=1\n";
  }

  bool net_stats_enabled = false;
  std::uint32_t net_stats_flag = 0;
  if (GetEnvU32("ETROUTE_PF_NET_STATS", &net_stats_flag))
  {
    net_stats_enabled = (net_stats_flag != 0);
  }
  std::uint32_t net_stats_top = 20;
  GetEnvU32("ETROUTE_PF_NET_STATS_TOP", &net_stats_top);
  if (net_stats_enabled)
  {
    std::cout << "[route] pf-net-stats=1 top=" << net_stats_top << "\n";
  }

  if (!BuildConnList())
  {
    std::cout << "[route] ERROR build conn list failed\n";
    return false;
  }

  // --- GV: build net→conn index for O(1) sink lookup ---
  if (config_.gv_enabled)
  {
    gv_net_conn_indices_.clear();
    for (std::uint32_t ci = 0; ci < conns_.size(); ++ci)
    {
      std::uint32_t ni = conns_[ci].key.net_index;
      if (ni >= gv_net_conn_indices_.size())
        gv_net_conn_indices_.resize(ni + 1);
      gv_net_conn_indices_[ni].push_back(ci);
    }

    // Save original connection order for potential adaptive rollback
    if (config_.gv_rollback_iter > 0)
    {
      gv_original_conn_keys_.resize(conns_.size());
      for (size_t i = 0; i < conns_.size(); ++i)
      {
        gv_original_conn_keys_[i] = {conns_[i].key.net_index,
                                     conns_[i].key.stub_index};
      }
      gv_rolled_back_ = false;
      gv_overused_history_.clear();
    }

    // --- GV Sink Reordering: Closest-to-Source-First (Manhattan) ---
    // For each multi-sink net, reorder connections so that sinks closest
    // to the source (shortest Manhattan distance) are routed first.
    // Short connections are more constrained; routing them first gives
    // PathFinder better congestion signals for subsequent long connections.
    // Uses direct Manhattan distance — no Steiner tree overhead.
    // Budget cap prevents over-disruption on large circuits.
    std::uint32_t reorder_count = 0;
    const std::uint32_t reorder_budget =
        static_cast<std::uint32_t>(config_.gv_build_budget);
    for (std::uint32_t ni = 0; ni < gv_net_conn_indices_.size(); ++ni)
    {
      if (reorder_count >= reorder_budget)
        break;
      auto &conn_indices = gv_net_conn_indices_[ni];
      if (conn_indices.size() < static_cast<size_t>(gv_params_.min_sinks))
        continue;
      if (conn_indices.size() > static_cast<size_t>(gv_params_.max_sinks))
        continue;

      // Get source coordinate
      bool has_source = false;
      int src_x = 0, src_y = 0;
      for (std::uint32_t ci : conn_indices)
      {
        auto &c = conns_[ci];
        if (c.source_bbox_valid)
        {
          src_x = c.source_bbox_x;
          src_y = c.source_bbox_y;
          has_source = true;
          break;
        }
      }
      if (!has_source)
        continue;

      // Collect valid sink connections with their Manhattan distance to source
      struct SinkDist
      {
        std::uint32_t conn_idx;
        int manhattan;
      };
      std::vector<SinkDist> valid_sinks;
      valid_sinks.reserve(conn_indices.size());
      for (std::uint32_t ci : conn_indices)
      {
        auto &c = conns_[ci];
        if (c.target_bbox_valid && !c.is_cross_slr)
        {
          int md = std::abs(c.target_bbox_x - src_x) +
                   std::abs(c.target_bbox_y - src_y);
          valid_sinks.push_back({ci, md});
        }
      }
      if (valid_sinks.size() < 2)
        continue;

      // Sort: closest to source first (ascending Manhattan distance)
      std::sort(valid_sinks.begin(), valid_sinks.end(),
                [](const SinkDist &a, const SinkDist &b)
                {
                  return a.manhattan < b.manhattan;
                });

      // Rewrite connections in the new order
      std::vector<RoutedConn> temp_conns;
      temp_conns.reserve(conn_indices.size());

      std::unordered_set<std::uint32_t> placed_set;
      placed_set.reserve(valid_sinks.size());
      // First: valid connections in sorted order (closest first)
      for (const auto &sd : valid_sinks)
      {
        temp_conns.push_back(std::move(conns_[sd.conn_idx]));
        placed_set.insert(sd.conn_idx);
      }
      // Then: non-valid connections (cross-SLR, no bbox) in original order
      for (std::uint32_t ci : conn_indices)
      {
        if (placed_set.find(ci) == placed_set.end())
        {
          temp_conns.push_back(std::move(conns_[ci]));
        }
      }

      // Write back to conns_
      for (size_t i = 0; i < conn_indices.size(); ++i)
      {
        conns_[conn_indices[i]] = std::move(temp_conns[i]);
      }
      reorder_count++;
    }

    // Rebuild net→conn index after reordering
    gv_net_conn_indices_.clear();
    for (std::uint32_t ci = 0; ci < conns_.size(); ++ci)
    {
      std::uint32_t ni = conns_[ci].key.net_index;
      if (ni >= gv_net_conn_indices_.size())
        gv_net_conn_indices_.resize(ni + 1);
      gv_net_conn_indices_[ni].push_back(ci);
    }

    std::cout << "[route] gv sink reorder: " << reorder_count << " nets reordered"
              << " (min_sinks=" << gv_params_.min_sinks
              << " max_sinks=" << gv_params_.max_sinks
              << " budget=" << reorder_budget
              << " rollback_iter=" << config_.gv_rollback_iter
              << " rollback_tol=" << config_.gv_rollback_tol << ")\n";
    gv_reorder_count_ = reorder_count;
  }

  std::size_t tile_filter_nodes = 0;
  std::size_t tile_filter_allowed_types = 0;
  std::cout << "[route] tile_filter_enabled="
            << (config_.filter_tile_types ? 1 : 0)
            << " allow_intf_tiles=" << (config_.allow_intf_tiles ? 1 : 0)
            << " tile_filter_nodes=" << tile_filter_nodes
            << " tile_filter_allowed_types=" << tile_filter_allowed_types
            << "\n";
  std::cout << "[route] uturn_filter_enabled="
            << (config_.use_uturn_nodes ? 0 : 1)
            << " uturn_nodes=" << 0
            << "\n";
  std::uint64_t prefilter_other = 0;
  if (prefilter_total_ >= (prefilter_tile_ + prefilter_pinfeed_ +
                           prefilter_uturn_ + prefilter_inaccessible_))
  {
    prefilter_other = prefilter_total_ - prefilter_tile_ -
                      prefilter_pinfeed_ - prefilter_uturn_ -
                      prefilter_inaccessible_;
  }
  std::cout << "[route] prefilter_nodes total=" << prefilter_total_
            << " tile=" << prefilter_tile_
            << " pinfeed=" << prefilter_pinfeed_
            << " uturn=" << prefilter_uturn_
            << " inaccessible=" << prefilter_inaccessible_
            << " other=" << prefilter_other
            << "\n";
  DumpConnections();
  std::uint32_t dump_only_flag = 0;
  if (GetEnvU32("ETROUTE_PF_DUMP_CONNS_ONLY", &dump_only_flag) &&
      dump_only_flag != 0)
  {
    std::cout << "[route] dump_conns_only=1 skip routing\n";
    return true;
  }
  bbox_missing_end_coords_ = 0;
  std::size_t node_count = rwgraph_.nodes.size();
  if (node_data_.size() != node_count)
  {
    NodePair np_default{};
    np_default.nrs.prev_node = kInvalidNodeId;
    node_data_.assign(node_count, np_default);
    RebuildNodeViews();
    user_counts_.Clear();
  }

  bool stop_all = false;
  std::uint32_t iter_count = 0;
  std::uint32_t final_overused = 0;
  std::uint32_t abandoned_total = 0;
  double total_core_sec = 0.0;
  astar_total_sec_ = 0.0;
  astar_total_expansions_ = 0;
  std::uint64_t all_iter_total_pops = 0;
  std::uint64_t all_iter_total_pushes = 0;
  double pres_fac_runtime = config_.initial_pres_fac;
  if (pres_fac_runtime > config_.max_pres_fac)
  {
    pres_fac_runtime = config_.max_pres_fac;
  }

  // Initialize HUS (Hybrid Updating Strategy) runtime state
  hus_initial_congested_ = false;
  hus_activated_ = false;
  runtime_pres_mult_ = config_.pres_mult;
  runtime_hist_fac_ = config_.hist_fac;
  last_iter_pres_fac_ = pres_fac_runtime;
  last_iter_hist_fac_ = runtime_hist_fac_;

  // Load topo embeddings if configured
  topo_active_ = false;
  topo_mode_ = TopoMode::kOff;
  topo_threshold_ = config_.topo_threshold;
  topo_small_design_ = false;
  topo_filter_count_ = 0;
  topo_pass_count_ = 0;
  if (!config_.topo_emb_path.empty())
  {
    // Detect design size for phased strategy tuning
    topo_small_design_ =
        (static_cast<int>(conns_.size()) < config_.topo_small_design_conns);

    std::string topo_error;
    if (topo_emb_.Load(config_.topo_emb_path, &topo_error))
    {
      // Build per-node table from role embeddings + rwgraph (v3: tile map embedded)
      std::string build_error;
      if (topo_emb_.BuildPerNodeTable(rwgraph_, &build_error))
      {
        topo_active_ = true;
        std::cout << "[topo] embeddings ready: " << topo_emb_.Size()
                  << " rwgraph nodes, hard_threshold=" << config_.topo_hard_threshold
                  << " soft_floor=" << config_.topo_threshold
                  << " penalty_weight=" << config_.topo_penalty_weight
                  << " lambda=" << config_.topo_lambda
                  << " max_active_iter=" << config_.topo_max_active_iter
                  << " corridor_max_iter=" << config_.topo_corridor_max_iter
                  << " small_design=" << (topo_small_design_ ? 1 : 0)
                  << " conns=" << conns_.size() << "\n";
      }
      else
      {
        std::cerr << "[topo] WARNING: BuildPerNodeTable failed: " << build_error << "; disabling\n";
        topo_active_ = false;
      }
    }
    else
    {
      std::cerr << "[topo] WARNING: load failed: " << topo_error << "; disabling\n";
      topo_active_ = false;
    }
  }

  std::uint32_t only_net = kInvalidNetIndex;
  std::uint32_t only_stub = kInvalidNetIndex;
  const bool only_key_active =
      GetEnvU32("ETROUTE_PF_ONLY_NET", &only_net) &&
      GetEnvU32("ETROUTE_PF_ONLY_STUB", &only_stub);
  std::uint32_t reroute_all_flag = 0;
  bool reroute_all = false;
  if (GetEnvU32("ETROUTE_PF_REROUTE_ALL", &reroute_all_flag))
  {
    reroute_all = (reroute_all_flag != 0);
  }
  std::cout << "[route] pf-reroute-all=" << (reroute_all ? 1 : 0) << "\n";
  if (only_key_active)
  {
    std::cout << "[route] pf-only-key net=" << only_net
              << " stub=" << only_stub << "\n";
  }

  std::uint32_t bbox_compare_flag = 0;
  const bool bbox_compare_active =
      GetEnvU32("ETROUTE_PF_BBOX_COMPARE", &bbox_compare_flag) &&
      bbox_compare_flag != 0;
  std::uint32_t bbox_compare_only_flag = 0;
  const bool bbox_compare_only =
      GetEnvU32("ETROUTE_PF_BBOX_COMPARE_ONLY", &bbox_compare_only_flag) &&
      bbox_compare_only_flag != 0;
  std::uint32_t bbox_compare_net = kInvalidNetIndex;
  std::uint32_t bbox_compare_stub = kInvalidNetIndex;
  const bool bbox_compare_key_active =
      GetEnvU32("ETROUTE_PF_BBOX_COMPARE_NET", &bbox_compare_net) &&
      GetEnvU32("ETROUTE_PF_BBOX_COMPARE_STUB", &bbox_compare_stub);
  const char *bbox_compare_net_name_env =
      std::getenv("ETROUTE_PF_BBOX_COMPARE_NET_NAME");
  const char *bbox_compare_sink_site_env =
      std::getenv("ETROUTE_PF_BBOX_COMPARE_SINK_SITE");
  const char *bbox_compare_sink_pin_env =
      std::getenv("ETROUTE_PF_BBOX_COMPARE_SINK_PIN");
  const bool bbox_compare_name_active =
      (bbox_compare_net_name_env && *bbox_compare_net_name_env != '\0') ||
      (bbox_compare_sink_site_env && *bbox_compare_sink_site_env != '\0') ||
      (bbox_compare_sink_pin_env && *bbox_compare_sink_pin_env != '\0');
  const bool bbox_compare_sink_filter_active =
      (bbox_compare_sink_site_env && *bbox_compare_sink_site_env != '\0') ||
      (bbox_compare_sink_pin_env && *bbox_compare_sink_pin_env != '\0');
  const char *bbox_compare_path_env =
      std::getenv("ETROUTE_PF_BBOX_COMPARE_PATH");
  if (bbox_compare_active)
  {
    if (bbox_compare_sink_filter_active)
    {
      std::cout << "[route] pf-bbox-compare sink filter ignored (phys detached)\n";
    }
    if (bbox_compare_key_active)
    {
      std::cout << "[route] pf-bbox-compare-key net=" << bbox_compare_net
                << " stub=" << bbox_compare_stub << "\n";
    }
    else if (bbox_compare_name_active)
    {
      std::cout << "[route] pf-bbox-compare-name net=\""
                << (bbox_compare_net_name_env
                        ? bbox_compare_net_name_env
                        : "")
                << "\" site=\""
                << (bbox_compare_sink_site_env
                        ? bbox_compare_sink_site_env
                        : "")
                << "\" pin=\""
                << (bbox_compare_sink_pin_env
                        ? bbox_compare_sink_pin_env
                        : "")
                << "\"\n";
    }
    else
    {
      std::cout << "[route] pf-bbox-compare-key=auto\n";
    }
  }

  auto find_conn_index = [&](std::uint32_t net, std::uint32_t stub)
      -> std::size_t
  {
    for (std::size_t idx = 0; idx < conns_.size(); ++idx)
    {
      const auto &conn = conns_[idx];
      if (conn.key.net_index == net && conn.key.stub_index == stub)
      {
        return idx;
      }
    }
    return conns_.size();
  };

  if (bbox_compare_active)
  {
    std::size_t bbox_idx = conns_.size();
    if (bbox_compare_key_active)
    {
      bbox_idx = find_conn_index(bbox_compare_net, bbox_compare_stub);
    }
    else if (bbox_compare_name_active)
    {
      for (std::size_t idx = 0; idx < conns_.size(); ++idx)
      {
        const auto &conn = conns_[idx];
        if (!conn.endpoint_ok || conn.is_direct || !conn.bbox.valid)
        {
          continue;
        }
        if (bbox_compare_net_name_env &&
            *bbox_compare_net_name_env != '\0')
        {
          if (conn.net_name.find(bbox_compare_net_name_env) ==
              std::string::npos)
          {
            continue;
          }
        }
        bbox_idx = idx;
        break;
      }
    }
    else if (trace_env_key_set_)
    {
      bbox_idx = find_conn_index(trace_env_net_, trace_env_stub_);
    }
    else
    {
      for (std::size_t idx = 0; idx < conns_.size(); ++idx)
      {
        const auto &conn = conns_[idx];
        if (!conn.endpoint_ok || conn.is_direct || !conn.bbox.valid)
        {
          continue;
        }
        bbox_idx = idx;
        break;
      }
    }

    if (bbox_idx < conns_.size())
    {
      const auto &conn = conns_[bbox_idx];
      std::string out_path;
      if (bbox_compare_path_env && *bbox_compare_path_env != '\0')
      {
        out_path = bbox_compare_path_env;
      }
      else
      {
        out_path = "routers/tmp/bbox_compare_net" +
                   std::to_string(conn.key.net_index) +
                   "_stub" + std::to_string(conn.key.stub_index) + ".csv";
      }
      std::cout << "[route] bbox_compare net=" << conn.net_name
                << " net_idx=" << conn.key.net_index
                << " stub=" << conn.key.stub_index
                << " bbox=(" << conn.bbox.minx << "," << conn.bbox.miny
                << ")-(" << conn.bbox.maxx << "," << conn.bbox.maxy << ")"
                << " path=" << out_path << "\n";
      DumpBBoxCompare(conn, out_path);
      if (bbox_compare_only)
      {
        std::cout << "[route] bbox_compare_only=1 skip routing\n";
        return true;
      }
    }
    else
    {
      std::cout << "[route] bbox_compare skipped: connection not found\n";
    }
  }

  auto log_trace_endpoint = [&](const char *tag, const RoutedConn &conn)
  {
    std::cout << "[route] " << tag
              << " net=" << conn.net_name
              << " net_idx=" << conn.key.net_index
              << " stub=" << conn.key.stub_index;
    if (conn.sink_coords_valid)
    {
      std::cout << " sink_xy=(" << conn.sink_x << "," << conn.sink_y << ")";
    }
    std::cout << "\n";
  };

  if (trace_env_key_set_)
  {
    std::size_t trace_idx = find_conn_index(trace_env_net_, trace_env_stub_);
    if (trace_idx < conns_.size())
    {
      log_trace_endpoint("pf-trace-env", conns_[trace_idx]);
    }
    else
    {
      std::cout << "[route] pf-trace-env net_idx=" << trace_env_net_
                << " stub=" << trace_env_stub_ << " missing=1\n";
    }
  }
  std::uint32_t trace_longest = 0;
  if (GetEnvU32("ETROUTE_PF_TRACE_LONGEST", &trace_longest) &&
      trace_longest != 0 && !trace_env_key_set_)
  {
    std::size_t best_idx = conns_.size();
    int best_hpwl = -1;
    for (std::size_t idx = 0; idx < conns_.size(); ++idx)
    {
      const auto &conn = conns_[idx];
      if (conn.is_direct || !conn.endpoint_ok)
      {
        continue;
      }
      if (conn.hpwl == std::numeric_limits<std::uint16_t>::max())
      {
        continue;
      }
      int hpwl = static_cast<int>(conn.hpwl);
      if (hpwl > best_hpwl)
      {
        best_hpwl = hpwl;
        best_idx = idx;
      }
    }
    if (best_idx < conns_.size())
    {
      const auto &conn = conns_[best_idx];
      trace_env_key_set_ = true;
      trace_env_net_ = conn.key.net_index;
      trace_env_stub_ = conn.key.stub_index;
      std::cout << "[route] pf-trace-longest net=" << conn.net_name
                << " net_idx=" << conn.key.net_index
                << " stub=" << conn.key.stub_index
                << " hpwl=" << static_cast<unsigned int>(conn.hpwl)
                << " fanout=" << conn.fanout << "\n";
      log_trace_endpoint("pf-trace-env", conn);
    }
    else
    {
      std::cout << "[route] pf-trace-longest missing=1\n";
    }
  }

  for (std::uint32_t iter = 1; iter < config_.max_iters; ++iter)
  {
    routing_iter_ = iter;
    dbb_clip_count_ = 0;
    dbb_fallback_count_ = 0;
    gv_build_count_ = 0;
    gv_skip_count_ = 0;
    gv_discount_count_ = 0;
    gv_last_net_ = std::numeric_limits<std::uint32_t>::max();

    // === Phased DBB/GV Adaptive Strategy ===
    // Mode A (skip_probe=false): iter 1-2 neutral probe, then decide GV vs DBB
    // Mode B (skip_probe=true): GV from iter 1, bail on max_active_iter or bail_ratio
    // Emergency override: tail_stall_detector can kill all guidance at any time.
    gv_active_ = false;
    dbb_runtime_enabled_ = true; // default: DBB on
    if (tail_emergency_)
    {
      // Emergency mode: no GV, no DBB — pure pres_fac convergence
      gv_active_ = false;
      dbb_runtime_enabled_ = false;
    }
    else if (config_.gv_enabled && config_.gv_skip_probe)
    {
      // Mode B: GV from iter 1, no probe, no DBB
      dbb_runtime_enabled_ = false;
      if (gv_start_iter_ == 0)
      {
        gv_start_iter_ = 1;
        gv_prev_overused_ = 0;
      }
      std::uint32_t gv_iters_done = (iter >= gv_start_iter_) ? (iter - gv_start_iter_) : 0;
      bool within_limit = (config_.gv_max_active_iter <= 0 ||
                           gv_iters_done < static_cast<std::uint32_t>(config_.gv_max_active_iter));
      bool bail = false;
      if (iter > 1 && gv_prev_overused_ > 0)
      {
        float conv_rate = static_cast<float>(smart_last_overused_) /
                          static_cast<float>(gv_prev_overused_);
        if (conv_rate > config_.gv_bail_ratio)
          bail = true;
      }
      gv_prev_overused_ = smart_last_overused_;
      if (within_limit && !bail)
      {
        gv_active_ = true;
        if (iter > 1)
          gv_manager_.DecayHistory(0.9f);
      }
      // else: GV ended → pure pres_fac (no DBB either)
    }
    else if (config_.gv_enabled)
    {
      if (iter <= 2)
      {
        // Phase 0: neutral probe — no DBB, no GV
        if (iter == 1)
        {
          gv_prev_overused_ = 0; // will be set after this iter
        }
        gv_active_ = false;
        dbb_runtime_enabled_ = false; // no DBB during probe either
      }
      else if (iter == 3 && gv_start_iter_ == 0)
      {
        // Decision point: compute convergence rate from iter 1→2
        // gv_prev_overused_ = overused after iter 1
        // smart_last_overused_ = overused after iter 2
        float conv_rate = (gv_prev_overused_ > 0)
                              ? static_cast<float>(smart_last_overused_) /
                                    static_cast<float>(gv_prev_overused_)
                              : 0.0f;
        if (conv_rate > config_.gv_probe_threshold)
        {
          // Slow convergence — use GV for all remaining iters (no DBB)
          gv_active_ = true;
          dbb_runtime_enabled_ = false;
          gv_start_iter_ = iter;
          gv_prev_overused_ = smart_last_overused_;
          gv_manager_.DecayHistory(0.9f);
        }
        // else: fast convergence → use DBB for all remaining iters (defaults)
      }
      else if (gv_start_iter_ > 0)
      {
        // GV track: this circuit was categorized as slow-converger
        // DBB is permanently disabled — GV and DBB never share a circuit
        dbb_runtime_enabled_ = false;
        std::uint32_t gv_iters_done = iter - gv_start_iter_;
        bool within_limit = (config_.gv_max_active_iter <= 0 ||
                             gv_iters_done < static_cast<std::uint32_t>(config_.gv_max_active_iter));
        // Bail check: is GV still improving convergence?
        bool bail = false;
        if (gv_prev_overused_ > 0)
        {
          float conv_rate = static_cast<float>(smart_last_overused_) /
                            static_cast<float>(gv_prev_overused_);
          if (conv_rate > config_.gv_bail_ratio)
          {
            bail = true; // convergence stalling → stop GV
          }
        }
        gv_prev_overused_ = smart_last_overused_;
        if (within_limit && !bail)
        {
          gv_active_ = true;
          gv_manager_.DecayHistory(0.9f);
        }
        // else: GV ends, no DBB either — pure PathFinder pres_fac convergence
      }
      // else: gv_start_iter_==0 && iter>2 → fast-converger → DBB phase (defaults)
    }

    // === Topo embedding filter: phased per-iteration strategy ===
    // Coordinates with DBB/GV: dbb_runtime_enabled_ and gv_active_
    // are already set above, so we can use them for decision-making.
    //   iter 1-2: HARD pruning (largest search space → biggest savings)
    //   small designs: HARD throughout (many alternatives, low risk)
    //   congested + no DBB/GV: SOFT penalty
    //   DBB active: OFF (spatial constraint is sufficient)
    //   GV active: SOFT (complement Steiner guidance with structural info)
    //   nearly converged: OFF (don't interfere with fine-tuning)
    if (topo_emb_.Enabled())
    {
      const int it = static_cast<int>(iter);
      if (tail_emergency_ || it > config_.topo_max_active_iter)
      {
        topo_mode_ = TopoMode::kOff;
      }
      else if (it <= 2)
      {
        // All designs: direction penalty in iters 1-2 (biggest search space)
        topo_mode_ = TopoMode::kHard;
        topo_threshold_ = TopoEmbedding::HardThreshold(it, config_.topo_hard_threshold);
      }
      else if (smart_overused_ratio_ < 0.003f)
      {
        // Nearly converged — don't interfere with fine-tuning
        topo_mode_ = TopoMode::kOff;
      }
      else
      {
        // All designs: direction penalty guides rerouting toward sinks
        topo_mode_ = TopoMode::kHard;
        topo_threshold_ = TopoEmbedding::HardThreshold(it, config_.topo_hard_threshold);
      }
      topo_active_ = (topo_mode_ != TopoMode::kOff);
      topo_filter_count_ = 0;
      topo_pass_count_ = 0;
    }

    if (stop_all)
    {
      break;
    }
    const double iter_pres_fac = pres_fac_runtime;
    last_iter_pres_fac_ = iter_pres_fac;
    last_iter_hist_fac_ = runtime_hist_fac_;

    if (overused_stamp_.size() != node_count)
    {
      overused_stamp_.assign(node_count, 0);
      overused_stamp_run_ = 1;
    }
    if (++overused_stamp_run_ == 0)
    {
      std::fill(overused_stamp_.begin(), overused_stamp_.end(), 0);
      overused_stamp_run_ = 1;
    }
    for (std::uint32_t node = 0; node < nrs_.size(); ++node)
    {
      if (nrs_[node].occ > Capacity(node))
      {
        overused_stamp_[node] = overused_stamp_run_;
      }
    }

    std::size_t cross_slr_conns = 0;

    std::uint32_t iter_search_ok = 0;
    std::uint32_t iter_search_fail = 0;
    std::uint32_t iter_commit_ok = 0;
    std::uint32_t iter_commit_fail = 0;
    std::uint32_t abandoned_iter = 0;
    std::uint32_t processed = 0;
    std::uint32_t reroute_conns = 0;
    std::uint32_t skipped_conns = 0;
    auto iter_start = std::chrono::steady_clock::now();
    double iter_core_sec = 0.0;
    astar_iter_sec_ = 0.0;
    astar_iter_expansions_ = 0;
    std::uint64_t bbox_expand_calls = 0;
    same_net_reuse_ = 0;
    local_access_filtered_ = 0;
    if (iter_filter_stats_enabled_)
    {
      iter_filter_stats_.Reset();
    }

    std::size_t stop_pos = conns_.size();
    std::uint64_t iter_pops = 0;
    std::uint64_t iter_pushes = 0;
    const std::size_t total_conns = conns_.size();
    for (std::size_t idx = 0; idx < conns_.size(); ++idx)
    {
      if (stop_flag_ && stop_flag_->load(std::memory_order_relaxed))
      {
        stop_all = true;
        stop_pos = idx;
        break;
      }

      RoutedConn &conn = conns_[idx];
      if (conn.is_fixed || conn.is_direct)
      {
        continue;
      }
      if (only_key_active &&
          (conn.key.net_index != only_net ||
           conn.key.stub_index != only_stub))
      {
        continue;
      }
      bool routed = (conn.node_path.size() > 1);
      bool congested_live = false;
      if (routed && !reroute_all)
      {
        for (std::uint32_t node : conn.node_path)
        {
          if (node >= nrs_.size())
          {
            continue;
          }
          if (nrs_[node].occ > Capacity(node))
          {
            congested_live = true;
            break;
          }
        }
      }
      const bool should_route = reroute_all || !routed || congested_live;
      if (!should_route)
      {
        ++skipped_conns;
        continue;
      }
      ++reroute_conns;
      ScopedTimer core_timer(&iter_core_sec);
      if (rw_hints_ok_ && conn.is_cross_slr)
      {
        cross_slr_conns += 1;
      }

      std::vector<std::uint32_t> old_nodes = std::move(conn.node_path);
      if (config_.use_bbox && !config_.fix_bounding_box && !old_nodes.empty())
      {
        ExpandConnBBoxForPath(&conn, old_nodes);
        ++bbox_expand_calls;
      }

      for (std::size_t i = 1; i < old_nodes.size(); ++i)
      {
        std::uint32_t node = old_nodes[i];
        if (conn.prefilled_exclusive_sink &&
            IsConnTargetNode(conn, node))
        {
          continue;
        }
        DecUser(node, conn.key.net_index);
      }

      PathfinderFailReason reason = PathfinderFailReason::INTERNAL;
      std::uint32_t expansions = 0;
      std::uint32_t pops = 0;
      std::uint32_t pushes = 0;
      bool ok = RouteOneConnection(&conn, iter_pres_fac, &reason,
                                   &expansions, &pops, &pushes);
      if (!ok && reason == PathfinderFailReason::NO_PATH &&
          conn.alt_source_node != kInvalidNodeId &&
          !conn.source_fallback_used)
      {
        if (!config_.fix_bounding_box)
        {
          std::uint32_t saved_source_node = conn.source_node;
          BBox saved_bbox = conn.bbox;
          std::uint16_t saved_hpwl = conn.hpwl;
          conn.source_fallback_used = true;
          conn.source_node = conn.alt_source_node;
          ComputeConnBBox(&conn);
          PathfinderFailReason alt_reason = PathfinderFailReason::INTERNAL;
          std::uint32_t alt_expansions = 0;
          std::uint32_t alt_pops = 0;
          std::uint32_t alt_pushes = 0;
          bool alt_ok =
              RouteOneConnection(&conn, iter_pres_fac, &alt_reason,
                                 &alt_expansions, &alt_pops, &alt_pushes);
          if (alt_ok)
          {
            ok = true;
            reason = alt_reason;
            expansions += alt_expansions;
            pops += alt_pops;
            pushes += alt_pushes;
          }
          else
          {
            conn.source_node = saved_source_node;
            conn.bbox = saved_bbox;
            conn.hpwl = saved_hpwl;
            reason = alt_reason;
            expansions += alt_expansions;
            pops += alt_pops;
            pushes += alt_pushes;
          }
        }
      }
      conn.last_expansions = expansions;
      conn.last_pops = pops;
      conn.last_pushes = pushes;
      iter_pops += pops;
      iter_pushes += pushes;
      if (ok)
      {
        ++iter_search_ok;
        conn.last_failed = false;
        conn.last_reason = reason;
        for (std::size_t i = 1; i < conn.node_path.size(); ++i)
        {
          std::uint32_t node = conn.node_path[i];
          if (conn.prefilled_exclusive_sink &&
              IsConnTargetNode(conn, node))
          {
            continue;
          }
          IncUser(node, conn.key.net_index);
        }
        ++iter_commit_ok;
      }
      else
      {
        ++iter_search_fail;
        conn.last_failed = true;
        conn.last_reason = reason;
        conn.node_path = std::move(old_nodes);
        for (std::size_t i = 1; i < conn.node_path.size(); ++i)
        {
          std::uint32_t node = conn.node_path[i];
          if (conn.prefilled_exclusive_sink &&
              IsConnTargetNode(conn, node))
          {
            continue;
          }
          IncUser(node, conn.key.net_index);
        }
        ++iter_commit_fail;
        DebugFirstFail(conn);
      }

      ++processed;

      if (config_.progress_every != 0 &&
          (processed % config_.progress_every) == 0)
      {
        auto now = std::chrono::steady_clock::now();
        std::chrono::duration<double> sec = now - iter_start;
        std::uint32_t next_net = kInvalidNetIndex;
        std::uint32_t next_stub = kInvalidNetIndex;
        if (idx + 1 < conns_.size())
        {
          const RoutedConn &next_conn = conns_[idx + 1];
          next_net = next_conn.key.net_index;
          next_stub = next_conn.key.stub_index;
        }
        std::cout << "[route] pf progress iter=" << iter
                  << " done=" << processed
                  << " total=" << total_conns
                  << " sec=" << sec.count()
                  << " last_net=" << conn.key.net_index
                  << " last_stub=" << conn.key.stub_index
                  << " next_net=" << next_net
                  << " next_stub=" << next_stub
                  << "\n";
      }
    }
    if (stop_all)
    {
      for (std::size_t idx = stop_pos; idx < conns_.size(); ++idx)
      {
        RoutedConn &pending = conns_[idx];
        if (pending.is_fixed || pending.is_direct)
        {
          continue;
        }
        if (pending.node_path.size() <= 1)
        {
          pending.last_failed = true;
          pending.last_reason = PathfinderFailReason::OVER_BUDGET;
          pending.last_expansions = 0;
        }
      }
    }

    if (++overused_stamp_run_ == 0)
    {
      std::fill(overused_stamp_.begin(), overused_stamp_.end(), 0);
      overused_stamp_run_ = 1;
    }
    std::uint32_t overused_count = 0;
    std::uint64_t overuse_sum = 0;
    std::uint16_t overuse_max = 0;
    for (std::uint32_t node = 0; node < nrs_.size(); ++node)
    {
      std::uint16_t cap = Capacity(node);
      if (nrs_[node].occ > cap)
      {
        overused_stamp_[node] = overused_stamp_run_;
        ++overused_count;
        std::uint16_t overuse =
            static_cast<std::uint16_t>(nrs_[node].occ - cap);
        overuse_sum += overuse;
        if (overuse > overuse_max)
        {
          overuse_max = overuse;
        }
      }
    }

    // Update smart strategy state for next iteration's GV/DBB decisions
    smart_last_overused_ = overused_count;
    // Track iter 1 overused for phased GV probe decision at iter 3
    if (config_.gv_enabled && iter == 1)
    {
      gv_prev_overused_ = overused_count;
    }

    // --- Tail Stall Detector ---
    // When overused is small but stuck (not improving), disable all guidance
    // to let pure pres_fac drive convergence. This prevents the "butterfly
    // effect" where GV-induced routes create hard-to-resolve tail congestion.
    if (!tail_emergency_ && overused_count > 0 &&
        overused_count <= static_cast<std::uint32_t>(config_.tail_stall_threshold))
    {
      if (overused_count < tail_best_overused_)
      {
        tail_best_overused_ = overused_count;
        tail_stall_count_ = 0;
      }
      else
      {
        ++tail_stall_count_;
        if (tail_stall_count_ >= config_.tail_stall_patience)
        {
          tail_emergency_ = true;
          tail_emergency_iters_ = 0;
          tail_hist_decay_count_ = 0;
          // Decay history to break oscillation — allow re-exploration of alternatives
          if (config_.tail_hist_decay > 0.0f && config_.tail_hist_decay < 1.0f)
          {
            const float decay = config_.tail_hist_decay;
            for (auto &nr : nrs_)
            {
              nr.hist *= decay;
            }
            hist_sum_ *= static_cast<double>(decay);
            hist_max_ *= static_cast<double>(decay);
            ++tail_hist_decay_count_;
            std::cout << "[route] tail_stall_detector: hist decayed by " << decay
                      << " (decay_count=" << tail_hist_decay_count_ << ")\n";
          }
          std::cout << "[route] tail_stall_detector: overused=" << overused_count
                    << " stuck for " << tail_stall_count_
                    << " iters, entering emergency mode at iter=" << iter << "\n";
        }
      }
    }
    // Periodic history decay while still in emergency and stuck
    if (tail_emergency_ && overused_count > 0)
    {
      ++tail_emergency_iters_;
      if (config_.tail_hist_decay_interval > 0 &&
          config_.tail_hist_decay > 0.0f && config_.tail_hist_decay < 1.0f &&
          tail_emergency_iters_ % config_.tail_hist_decay_interval == 0)
      {
        const float decay = config_.tail_hist_decay;
        for (auto &nr : nrs_)
        {
          nr.hist *= decay;
        }
        hist_sum_ *= static_cast<double>(decay);
        hist_max_ *= static_cast<double>(decay);
        ++tail_hist_decay_count_;
        std::cout << "[route] tail_emergency: periodic hist decay by " << decay
                  << " at emergency_iter=" << tail_emergency_iters_
                  << " (decay_count=" << tail_hist_decay_count_ << ")"
                  << " overused=" << overused_count << "\n";
      }
      // Nuclear deadlock breaker: when stuck at 1-2 overused for 30+ emergency
      // iters, reverse connection order to break routing-order symmetry.
      // The deadlock happens because the same net always routes first, claims
      // the contested node, and the other net is always displaced. Reversing
      // the order lets the other net route first.
      if (!tail_order_reversed_ && tail_emergency_iters_ >= 30 &&
          overused_count <= 2)
      {
        std::reverse(conns_.begin(), conns_.end());
        tail_order_reversed_ = true;
        std::cout << "[route] tail_emergency: REVERSED connection order to break "
                  << overused_count << "-node deadlock at emergency_iter="
                  << tail_emergency_iters_ << "\n";
      }
    }

    // --- GV Adaptive Rollback Check ---
    // Uses exponential decay model from iter 3-5 to predict expected
    // convergence trajectory. Checks continuously from rollback_iter
    // onwards. If actual overused significantly exceeds predicted,
    // the sink reordering is hurting convergence — restore original
    // connection order for remaining iterations.
    // Guards: only trigger if actual > 10 (avoids noise in final cleanup)
    // and prediction is capped at min 5.0 (avoids ratio explosion).
    if (config_.gv_enabled && !gv_rolled_back_ && config_.gv_rollback_iter > 0 &&
        gv_reorder_count_ > 0)
    {
      gv_overused_history_.push_back(overused_count);

      if (iter >= static_cast<std::uint32_t>(config_.gv_rollback_iter) &&
          gv_overused_history_.size() >= 6)
      {
        double ov3 = static_cast<double>(gv_overused_history_[2]); // iter 3
        double ov5 = static_cast<double>(gv_overused_history_[4]); // iter 5
        double actual = static_cast<double>(overused_count);

        if (ov3 > 10.0 && ov5 > 0.0 && ov5 < ov3 && actual > 10.0)
        {
          double rate = std::sqrt(ov5 / ov3); // per-iter decay rate
          int steps = static_cast<int>(iter) - 5;
          double predicted_raw = ov5 * std::pow(rate, steps);
          double predicted = std::max(predicted_raw, 5.0); // floor to avoid ratio explosion
          double ratio = actual / predicted;

          if (ratio > 1.0 + config_.gv_rollback_tol)
          {
            // Convergence stall detected — restore original connection order
            std::cout << "[route] gv_rollback iter=" << iter
                      << " actual_overused=" << overused_count
                      << " predicted=" << static_cast<std::uint32_t>(predicted)
                      << " ratio=" << ratio
                      << " threshold=" << (1.0 + config_.gv_rollback_tol)
                      << " -> restoring original order\n";

            // Build map from (net_index, stub_index) -> current position
            std::unordered_map<std::uint64_t, std::uint32_t> current_pos;
            current_pos.reserve(conns_.size());
            for (std::uint32_t ci = 0; ci < static_cast<std::uint32_t>(conns_.size()); ++ci)
            {
              std::uint64_t ckey = (static_cast<std::uint64_t>(conns_[ci].key.net_index) << 32) | conns_[ci].key.stub_index;
              current_pos[ckey] = ci;
            }

            // Permute conns_ back to original order (preserves routing state)
            std::vector<RoutedConn> restored(conns_.size());
            for (std::uint32_t target = 0;
                 target < static_cast<std::uint32_t>(gv_original_conn_keys_.size());
                 ++target)
            {
              auto [ni, si] = gv_original_conn_keys_[target];
              std::uint64_t ckey = (static_cast<std::uint64_t>(ni) << 32) | si;
              auto it = current_pos.find(ckey);
              if (it != current_pos.end())
              {
                restored[target] = std::move(conns_[it->second]);
              }
            }
            conns_ = std::move(restored);
            gv_rolled_back_ = true;
            gv_original_conn_keys_.clear();
            gv_original_conn_keys_.shrink_to_fit();
            std::cout << "[route] gv_rollback complete, original order restored\n";
          }
          else if (iter == static_cast<std::uint32_t>(config_.gv_rollback_iter))
          {
            std::cout << "[route] gv_rollback_check iter=" << iter
                      << " actual=" << overused_count
                      << " predicted=" << static_cast<std::uint32_t>(predicted)
                      << " ratio=" << ratio
                      << " -> ok (checking continues)\n";
          }
        }
        else if (actual <= 10.0 && !gv_original_conn_keys_.empty())
        {
          // Overused is very low — convergence looks fine, release backup memory
          std::cout << "[route] gv_rollback_safe iter=" << iter
                    << " overused=" << overused_count
                    << " -> convergence ok, releasing backup\n";
          gv_original_conn_keys_.clear();
          gv_original_conn_keys_.shrink_to_fit();
        }
      }
    }

    if (net_stats_enabled)
    {
      struct NetIterStats
      {
        std::string name;
        std::uint64_t conns = 0;
        std::uint64_t pops = 0;
        std::uint64_t pushes = 0;
        std::uint64_t overuse_conns = 0;
      };
      std::unordered_map<std::uint32_t, NetIterStats> net_stats;
      net_stats.reserve(conns_.size());
      std::uint64_t total_conns = 0;
      std::uint64_t total_overuse_conns = 0;
      for (const auto &conn : conns_)
      {
        if (conn.is_direct || !conn.endpoint_ok)
        {
          continue;
        }
        auto &ns = net_stats[conn.key.net_index];
        if (ns.name.empty())
        {
          ns.name = conn.net_name;
        }
        ns.conns += 1;
        ns.pops += conn.last_pops;
        ns.pushes += conn.last_pushes;
        if (PathTouchesOveruse(conn, overused_stamp_, overused_stamp_run_))
        {
          ns.overuse_conns += 1;
          total_overuse_conns += 1;
        }
        total_conns += 1;
      }
      struct NetRow
      {
        std::uint32_t net = 0;
        const NetIterStats *stats = nullptr;
      };
      std::vector<NetRow> rows;
      rows.reserve(net_stats.size());
      for (const auto &kv : net_stats)
      {
        rows.push_back(NetRow{kv.first, &kv.second});
      }
      auto print_top = [&](const char *kind,
                           auto key_fn)
      {
        std::vector<NetRow> ordered = rows;
        std::sort(ordered.begin(), ordered.end(),
                  [&](const NetRow &a, const NetRow &b)
                  {
                    auto ka = key_fn(*a.stats);
                    auto kb = key_fn(*b.stats);
                    if (ka != kb)
                    {
                      return ka > kb;
                    }
                    return a.net < b.net;
                  });
        std::uint32_t limit = net_stats_top;
        if (limit == 0 || limit > ordered.size())
        {
          limit = static_cast<std::uint32_t>(ordered.size());
        }
        for (std::uint32_t i = 0; i < limit; ++i)
        {
          const NetRow &row = ordered[i];
          const NetIterStats *ns = row.stats;
          double pops_pct = 0.0;
          double pushes_pct = 0.0;
          double overuse_pct = 0.0;
          if (iter_pops > 0)
          {
            pops_pct = 100.0 * static_cast<double>(ns->pops) /
                       static_cast<double>(iter_pops);
          }
          if (iter_pushes > 0)
          {
            pushes_pct = 100.0 * static_cast<double>(ns->pushes) /
                         static_cast<double>(iter_pushes);
          }
          if (total_overuse_conns > 0)
          {
            overuse_pct = 100.0 * static_cast<double>(ns->overuse_conns) /
                          static_cast<double>(total_overuse_conns);
          }
          std::cout << "[route] pf-net-top iter=" << iter
                    << " kind=" << kind
                    << " rank=" << (i + 1)
                    << " net_idx=" << row.net
                    << " name=" << ns->name
                    << " conns=" << ns->conns
                    << " pops=" << ns->pops
                    << " pushes=" << ns->pushes
                    << " overuse_conns=" << ns->overuse_conns
                    << " pops_pct=" << pops_pct
                    << " pushes_pct=" << pushes_pct
                    << " overuse_pct=" << overuse_pct
                    << "\n";
        }
      };
      std::cout << "[route] pf-net-stats iter=" << iter
                << " nets=" << net_stats.size()
                << " conns=" << total_conns
                << " overuse_conns=" << total_overuse_conns
                << " iter_pops=" << iter_pops
                << " iter_pushes=" << iter_pushes
                << "\n";
      print_top("pops", [](const NetIterStats &ns)
                { return ns.pops; });
      print_top("overuse", [](const NetIterStats &ns)
                { return ns.overuse_conns; });
    }

    if (trace_auto_overused_ && !trace_env_key_set_)
    {
      bool keep_auto = false;
      if (trace_auto_key_set_)
      {
        std::size_t trace_idx = find_conn_index(trace_auto_net_,
                                                trace_auto_stub_);
        if (trace_idx < conns_.size())
        {
          const auto &trace_conn = conns_[trace_idx];
          if (iter == 1 || trace_conn.last_failed ||
              PathTouchesOveruse(trace_conn, overused_stamp_,
                                 overused_stamp_run_))
          {
            keep_auto = true;
          }
        }
      }
      if (!keep_auto)
      {
        trace_auto_key_set_ = false;
      }
      if (!trace_auto_key_set_)
      {
        for (const auto &conn : conns_)
        {
          if (conn.is_direct || !conn.endpoint_ok)
          {
            continue;
          }
          if (!conn.last_failed)
          {
            continue;
          }
          if (conn.last_reason != PathfinderFailReason::OVER_BUDGET &&
              conn.last_reason != PathfinderFailReason::NO_PATH)
          {
            continue;
          }
          trace_auto_key_set_ = true;
          trace_auto_net_ = conn.key.net_index;
          trace_auto_stub_ = conn.key.stub_index;
          std::cout << "[route] pf-trace-auto-selected reason=fail net="
                    << conn.key.net_index << " stub=" << conn.key.stub_index
                    << "\n";
          log_trace_endpoint("pf-trace-auto", conn);
          break;
        }
      }
      if (!trace_auto_key_set_)
      {
        for (const auto &conn : conns_)
        {
          if (conn.is_direct || !conn.endpoint_ok ||
              conn.node_path.size() <= 1)
          {
            continue;
          }
          if (!PathTouchesOveruse(conn, overused_stamp_,
                                  overused_stamp_run_))
          {
            continue;
          }
          trace_auto_key_set_ = true;
          trace_auto_net_ = conn.key.net_index;
          trace_auto_stub_ = conn.key.stub_index;
          std::cout << "[route] pf-trace-auto-selected reason=overuse net="
                    << conn.key.net_index << " stub=" << conn.key.stub_index
                    << "\n";
          log_trace_endpoint("pf-trace-auto", conn);
          break;
        }
      }
    }

    // HUS (Hybrid Updating Strategy) check - RWRoute aligned
    // Check after iteration 1 if design is initially congested
    if (config_.hus_enabled && !hus_activated_)
    {
      if (iter == 1)
      {
        // After first iteration, check if initially congested
        std::size_t hus_total_conns = 0;
        for (const auto &conn : conns_)
        {
          if (conn.is_direct)
          {
            continue;
          }
          hus_total_conns += 1;
        }
        if (hus_total_conns > 0)
        {
          double overused_ratio = static_cast<double>(overused_count) /
                                  static_cast<double>(hus_total_conns);
          hus_initial_congested_ = (overused_ratio > config_.hus_initial_congested_threshold);
          if (hus_initial_congested_)
          {
            std::cout << "[route] HUS: initial congested detected (overused_ratio="
                      << overused_ratio << " > " << config_.hus_initial_congested_threshold << ")\n";
          }
        }
      }
      else if (hus_initial_congested_)
      {
        // Check if should activate HUS
        std::size_t hus_total_conns = 0;
        for (const auto &conn : conns_)
        {
          if (conn.is_direct)
          {
            continue;
          }
          hus_total_conns += 1;
        }
        if (hus_total_conns > 0)
        {
          double routed_ratio = static_cast<double>(iter_search_ok) /
                                static_cast<double>(hus_total_conns);
          if (routed_ratio < config_.hus_activate_threshold)
          {
            // Activate HUS: slow down present cost growth, increase historical cost
            runtime_pres_mult_ = config_.hus_alpha;
            runtime_hist_fac_ = config_.hus_beta;
            hus_activated_ = true;
            std::cout << "[route] HUS activated: pres_mult=" << runtime_pres_mult_
                      << " hist_fac=" << runtime_hist_fac_
                      << " (routed_ratio=" << routed_ratio
                      << " < " << config_.hus_activate_threshold << ")\n";
          }
        }
      }
    }

    // Update pressure factor using runtime multiplier (may be modified by HUS)
    pres_fac_runtime =
        std::min(iter_pres_fac * runtime_pres_mult_, config_.max_pres_fac);

    for (std::uint32_t node = 0; node < nrs_.size(); ++node)
    {
      if (overused_stamp_[node] == overused_stamp_run_)
      {
        std::uint16_t cap = Capacity(node);
        std::uint16_t occ = nrs_[node].occ;
        if (occ > cap)
        {
          float delta = static_cast<float>(occ - cap);
          nrs_[node].hist += delta;
          hist_sum_ += static_cast<double>(delta);
          if (nrs_[node].hist > hist_max_)
          {
            hist_max_ = nrs_[node].hist;
          }
        }
      }
    }

    if (config_.sort_connections)
    {
      std::uint32_t unrouted_count = 0;
      std::uint32_t congested_count = 0;
      for (const auto &conn : conns_)
      {
        if (conn.is_direct)
        {
          continue;
        }
        if (conn.node_path.size() <= 1)
        {
          ++unrouted_count;
        }
        if (PathTouchesOveruse(conn, overused_stamp_, overused_stamp_run_))
        {
          ++congested_count;
        }
      }
      if (unrouted_count != 0 || congested_count != 0)
      {
        std::stable_sort(conns_.begin(), conns_.end(),
                         [](const RoutedConn &a, const RoutedConn &b)
                         {
                           if (a.fanout != b.fanout)
                           {
                             return a.fanout > b.fanout;
                           }
                           if (a.hpwl != b.hpwl)
                           {
                             return a.hpwl < b.hpwl;
                           }
                           return false;
                         });
        std::cout << "[route] pf-resort iter=" << iter
                  << " unrouted=" << unrouted_count
                  << " congested=" << congested_count
                  << " sorted=1\n";
      }
      else
      {
        std::cout << "[route] pf-resort iter=" << iter
                  << " unrouted=" << unrouted_count
                  << " congested=" << congested_count
                  << " sorted=0\n";
      }
    }

    total_core_sec += iter_core_sec;
    all_iter_total_pops += iter_pops;
    all_iter_total_pushes += iter_pushes;
    auto iter_end = std::chrono::steady_clock::now();
    std::chrono::duration<double> iter_sec = iter_end - iter_start;
    std::uint64_t iter_pips = 0;
    for (const auto &conn : conns_)
    {
      if (conn.node_path.size() > 1)
      {
        iter_pips += (conn.node_path.size() - 1);
      }
    }
    std::cout << "[route] pf iter=" << iter
              << " pres_fac=" << iter_pres_fac
              << " hist_fac=" << runtime_hist_fac_
              << " p=" << pres_fac_runtime
              << " h=" << runtime_hist_fac_
              << " wl_weight=" << config_.wirelength_weight
              << " hop_penalty=" << config_.hop_penalty
              << " fix_bbox=" << (config_.fix_bounding_box ? 1 : 0)
              << " search_ok=" << iter_search_ok
              << " search_fail=" << iter_search_fail
              << " commit_ok=" << iter_commit_ok
              << " commit_fail=" << iter_commit_fail
              << " writeback_ok=0"
              << " writeback_fail=0"
              << " overused_nodes=" << overused_count
              << " overuse_sum=" << overuse_sum
              << " overuse_max=" << overuse_max
              << " hist_sum=" << hist_sum_
              << " hist_max=" << hist_max_
              << " reroute_conns=" << reroute_conns
              << " skip_conns=" << skipped_conns
              << " bbox_expand_calls=" << bbox_expand_calls
              << " abandoned_conns=" << abandoned_iter
              << " abandoned_total=" << abandoned_total
              << " same_net_reuse=" << same_net_reuse_
              << " local_access_filtered=" << local_access_filtered_
              << " iter_pips=" << iter_pips;
    if (config_.hus_enabled)
    {
      std::cout << " hus_activated=" << (hus_activated_ ? 1 : 0);
    }
    if (rw_hints_ok_)
    {
      std::cout << " cross_slr_conns=" << cross_slr_conns;
    }
    std::cout << " user_pairs=" << user_counts_.Size()
              << " iter_pops=" << iter_pops
              << " iter_pushes=" << iter_pushes
              << " sec=" << iter_sec.count() << "\n";
    std::cout << "[route] pf-core iter=" << iter
              << " core_sec=" << iter_core_sec << "\n";
    astar_total_sec_ += astar_iter_sec_;
    astar_total_expansions_ += astar_iter_expansions_;
    double astar_iter_per = 0.0;
    if (astar_iter_expansions_ != 0)
    {
      astar_iter_per =
          astar_iter_sec_ / static_cast<double>(astar_iter_expansions_);
    }
    std::cout << "[route] pf-astar iter=" << iter
              << " sec=" << astar_iter_sec_
              << " expansions=" << astar_iter_expansions_
              << " sec_per_expand=" << astar_iter_per;
    if (config_.dbb_enabled)
    {
      std::cout << " dbb_fallback=" << dbb_fallback_count_;
    }
    if (config_.gv_enabled)
    {
      const char *phase = "dbb";
      if (tail_emergency_)
        phase = "emerg";
      else if (gv_active_)
        phase = "gv";
      else if (!config_.gv_skip_probe && iter <= 2)
        phase = "probe";
      else if (gv_start_iter_ > 0 && !gv_active_)
        phase = "conv"; // post-GV convergence
      std::cout << " phase=" << phase
                << " gv_active=" << (gv_active_ ? 1 : 0)
                << " gv_built=" << gv_build_count_
                << " gv_skip=" << gv_skip_count_;
    }
    if (topo_emb_.Enabled())
    {
      const char *mode_str = "off";
      if (topo_mode_ == TopoMode::kHard)
        mode_str = "hard";
      else if (topo_mode_ == TopoMode::kSoft)
        mode_str = "soft";
      std::cout << " topo_mode=" << mode_str
                << " topo_thresh=" << topo_threshold_
                << " topo_filter=" << topo_filter_count_
                << " topo_pass=" << topo_pass_count_;
    }
    std::cout << "\n";

    if (iter_filter_stats_enabled_)
    {
      const auto &fs = iter_filter_stats_;
      std::uint64_t edges_kept = 0;
      if (fs.edges_total >= fs.edges_filtered)
      {
        edges_kept = fs.edges_total - fs.edges_filtered;
      }
      std::cout << "[route] pf-iter-filter iter=" << iter
                << " edges=" << fs.edges_total
                << " kept=" << edges_kept
                << " filtered=" << fs.edges_filtered
                << " visited=" << fs.visited
                << " bbox=" << fs.bbox
                << " blocked=" << fs.blocked
                << " pinfeed_conn=" << fs.pinfeed_conn
                << " local_access=" << fs.local_access
                << " exclusive_sink=" << fs.exclusive_sink
                << " exclusive_sink_allowlist=" << fs.exclusive_sink_allowlist
                << " laguna_pinfeed=" << fs.laguna_pinfeed
                << " next_invalid=" << fs.next_invalid
                << " next_oob=" << fs.next_oob
                << " same_net_reuse=" << fs.same_net_reuse
                << " bbox_missing_end=" << fs.bbox_missing_end
                << " rwgraph=" << fs.rwgraph
                << "\n";
    }

    if (trace_env_key_set_ || trace_auto_key_set_)
    {
      std::uint32_t trace_net = trace_env_key_set_ ? trace_env_net_
                                                   : trace_auto_net_;
      std::uint32_t trace_stub = trace_env_key_set_ ? trace_env_stub_
                                                    : trace_auto_stub_;
      std::size_t trace_idx = find_conn_index(trace_net, trace_stub);
      if (trace_idx < conns_.size())
      {
        const auto &trace_conn = conns_[trace_idx];
        bool overused_in_path = PathTouchesOveruse(
            trace_conn, overused_stamp_, overused_stamp_run_);
        std::cout << "[route] trace_conn iter=" << iter
                  << " net=" << trace_conn.net_name
                  << " net_idx=" << trace_conn.key.net_index
                  << " stub=" << trace_conn.key.stub_index
                  << " routed=" << (trace_conn.node_path.size() > 1 ? 1 : 0)
                  << " last_failed=" << (trace_conn.last_failed ? 1 : 0)
                  << " reason=" << FailReasonToString(trace_conn.last_reason)
                  << " expansions=" << trace_conn.last_expansions
                  << " pops=" << trace_conn.last_pops
                  << " pushes=" << trace_conn.last_pushes
                  << " cap=" << trace_conn.last_cap
                  << " steps=" << (trace_conn.node_path.size() > 1 ? (trace_conn.node_path.size() - 1) : 0)
                  << " nodes=" << trace_conn.node_path.size()
                  << " overused_in_path=" << (overused_in_path ? 1 : 0)
                  << "\n";
      }
      else
      {
        std::cout << "[route] trace_conn iter=" << iter
                  << " net_idx=" << trace_net
                  << " stub=" << trace_stub
                  << " missing=1\n";
      }
    }

    iter_count = iter;
    final_overused = overused_count;
    if (overused_count == 0)
    {
      break;
    }
  }

  std::uint32_t final_search_ok = 0;
  std::uint32_t final_search_fail = 0;
  // Use all-iteration accumulated pops/pushes (matching RWRoute semantics)
  std::uint64_t total_pops = all_iter_total_pops;
  std::uint64_t total_pushes = all_iter_total_pushes;
  std::uint64_t total_pips = 0;
  for (const auto &conn : conns_)
  {
    if (conn.is_direct)
    {
      continue;
    }
    if (conn.node_path.size() > 1)
    {
      ++final_search_ok;
      total_pips += (conn.node_path.size() - 1);
    }
    else
    {
      ++final_search_fail;
    }
  }

  std::uint32_t writeback_ok = 0;
  std::uint32_t writeback_fail = 0;
  if (config_.route_out_path.empty())
  {
    std::cout << "[route] ERROR route_out path is empty\n";
    return false;
  }
  if (!WriteRouteOut(config_.route_out_path, &writeback_ok, &writeback_fail))
  {
    std::cout << "[route] ERROR route_out write failed path="
              << config_.route_out_path << "\n";
    return false;
  }

  auto end_time = std::chrono::steady_clock::now();
  std::chrono::duration<double> elapsed = end_time - start_time;
  bool converged = (final_overused == 0);

  if (bbox_missing_end_coords_ > 0)
  {
    std::cout << "[route] WARNING bbox end coords missing count="
              << bbox_missing_end_coords_ << "\n";
  }

  std::cout << "[route] pf done converged=" << (converged ? 1 : 0)
            << " iters=" << iter_count
            << " totalConns=" << conns_.size()
            << " search_ok=" << final_search_ok
            << " search_fail=" << final_search_fail
            << " commit_ok=" << final_search_ok
            << " commit_fail=" << final_search_fail
            << " writeback_ok=" << writeback_ok
            << " writeback_fail=" << writeback_fail
            << " total_pops=" << total_pops
            << " total_pushes=" << total_pushes
            << " total_pips=" << total_pips
            << " final_pres_fac=" << pres_fac_runtime
            << " sec=" << elapsed.count() << "\n";
  std::cout << "[route] pf-core total_sec=" << total_core_sec << "\n";
  double astar_total_per = 0.0;
  if (astar_total_expansions_ != 0)
  {
    astar_total_per =
        astar_total_sec_ / static_cast<double>(astar_total_expansions_);
  }
  std::cout << "[route] pf-astar total_sec=" << astar_total_sec_
            << " total_expansions=" << astar_total_expansions_
            << " sec_per_expand=" << astar_total_per << "\n";

  const std::size_t kMaxFailLogs = 8;
  std::size_t fail_logs = 0;
  for (const auto &conn : conns_)
  {
    if (conn.is_direct || conn.node_path.size() > 1)
    {
      continue;
    }
    std::cout << "[route] pf fail net=" << conn.net_name
              << " key=(net=" << conn.key.net_index
              << ",stub=" << conn.key.stub_index
              << ") reason=" << FailReasonToString(conn.last_reason)
              << " expansions=" << conn.last_expansions << "\n";
    if (++fail_logs >= kMaxFailLogs)
    {
      break;
    }
  }

  if (out_stats)
  {
    out_stats->iters = iter_count;
    out_stats->total_conns = static_cast<std::uint32_t>(conns_.size());
    out_stats->search_ok = final_search_ok;
    out_stats->search_fail = final_search_fail;
    out_stats->commit_ok = final_search_ok;
    out_stats->commit_fail = final_search_fail;
    out_stats->writeback_ok = writeback_ok;
    out_stats->writeback_fail = writeback_fail;
    out_stats->overused_nodes = final_overused;
    out_stats->sec = elapsed.count();
  }

  std::cout << "[route] bbox_sll_expand=" << bbox_sll_expand_ << "\n";
  DumpConnections();
  DumpNodes();
  DumpNodeUsers();
  DumpNodeConnections();
  DumpAltSinkChoices();
  if (excl_debug_enabled_)
  {
    std::cout << "[route] excl_debug reject_not_pinbounce="
              << excl_debug_reject_not_pinbounce_
              << " reject_no_user=" << excl_debug_reject_no_user_
              << " printed=" << excl_debug_printed_
              << " max=" << excl_debug_max_ << "\n";
  }

  // Post-route legality validation
  ValidateRoutingSolution(/*verbose=*/true);

  return true;
}

void RouteEnginePathfinder::DebugFirstFail(const RoutedConn &conn)
{
  if (!config_.debug_first_fail || debug_first_fail_logged_)
  {
    return;
  }
  debug_first_fail_logged_ = true;

  std::uint32_t source = conn.source_node;
  std::uint32_t target = conn.target_node;

  std::uint64_t total = 0;
  std::uint64_t filtered = 0;
  std::unordered_map<std::string, std::uint64_t> reason_counts;
  if (source != kInvalidNodeId &&
      source + 1 < rwgraph_.edge_offsets.size())
  {
    std::uint32_t edge_begin = rwgraph_.edge_offsets[source];
    std::uint32_t edge_end = rwgraph_.edge_offsets[source + 1];
    for (std::uint32_t edge_idx = edge_begin;
         edge_idx < edge_end;
         ++edge_idx)
    {
      std::uint32_t next_node = rwgraph_.edge_to[edge_idx];
      ++total;
      const char *reason = nullptr;
      if (IsRoutingEdge(next_node, &reason))
      {
        ++filtered;
      }
      else
      {
        reason_counts[reason ? reason : "filtered"] += 1;
      }
    }
  }

  std::cout << "[route] pf debug first_fail key=(net=" << conn.key.net_index
            << ",stub=" << conn.key.stub_index
            << ") sourceNodeId=" << source
            << " targetNodeId=" << target << "\n";
  std::cout << "[route] pf debug outDegree_total=" << total
            << " outDegree_after_filter=" << filtered << "\n";

  if (filtered == 0 && !reason_counts.empty())
  {
    std::vector<std::pair<std::string, std::uint64_t>> entries;
    entries.reserve(reason_counts.size());
    for (const auto &kv : reason_counts)
    {
      entries.push_back(kv);
    }
    std::sort(entries.begin(), entries.end(),
              [](const auto &a, const auto &b)
              {
                if (a.second != b.second)
                  return a.second > b.second;
                return a.first < b.first;
              });
    std::size_t limit = std::min<std::size_t>(5, entries.size());
    for (std::size_t i = 0; i < limit; ++i)
    {
      std::cout << "[route] pf debug filtered_reason=" << entries[i].first
                << " count=" << entries[i].second << "\n";
    }
  }
}
