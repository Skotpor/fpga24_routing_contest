#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "config_loader.h"
#include "device_index.h"
#include "device_reader.h"
#include "etroute_app.h"
#include "phys_netlist.h"
#include "route_engine_pathfinder.h"
#include "route_engine_simple.h"
#include "route_graph.h"
#include "stats_runner.h"
#include "topo_embedding.h"
#include "topo_train.h"
#include "rwroute_node_graph.h"

struct Options
{
  std::string device_path;
  std::string input_path;
  std::string output_path;
  std::string config_path;
  int threads = 1;
  bool stats_enabled = true;

  // M4-3
  bool simple_route_enabled = false;
  std::uint32_t simple_max_stubs = 0; // 0 = unlimited
  std::uint32_t simple_progress_every = 5000;
  std::uint32_t simple_max_explore_nodes = 0; // 0 = use engine default

  // M4-4
  bool pathfinder_enabled = false;
  std::uint32_t pf_max_iters = 40;
  double pf_initial_pres_fac = 0.5;
  double pf_pres_mult = 2.0;
  double pf_max_pres_fac = 1e6;
  bool pf_max_pres_fac_set = false;
  double pf_hist_fac = 1.0;
  std::uint32_t pf_max_explore_nodes = 0; // 0 = use engine default
  std::uint32_t pf_progress_every = 5000;
  std::uint32_t pf_seed = 0;
  bool pf_sort_connections = true;
  bool pf_use_bbox = true;
  int pf_bbox_margin = 15;
  int pf_bbox_ext_x = 3;
  int pf_bbox_ext_y = 15;
  double pf_bias_weight = 1.0;
  double pf_wirelength_weight = 0.8;
  double pf_hop_penalty = 0.0;
  bool pf_debug_first_fail = false;
  bool pf_filter_inaccessible = true;
  bool pf_filter_tile_types = true;
  bool pf_allow_intf_tiles = true;
  bool pf_use_uturn_nodes = false;
  bool pf_allow_special_wires = true;
  bool pf_allow_pseudo_pips = false;
  bool pf_fix_bounding_box = true;
  bool pf_lazy_graph = true;
  bool pf_endpoint_fallback = false;
  bool pf_filter_local_access = true;
  bool pf_lut_pin_swap = true;
  bool pf_lut_routethru = false;
  std::string pf_rw_hints_path;
  std::string pf_rwgraph_path;
  std::string pf_rwgraph_conns_path;
  std::string pf_rwgraph_mask_path;
  std::string pf_route_out_path;
  std::string pf_conn_filter_path;
  std::string pf_dump_conns_path;
  std::string pf_dump_nodes_path;
  std::uint32_t pf_dump_max_lines = 0;
  bool pf_bbox_margin_set = false;
  bool pf_bbox_ext_x_set = false;
  bool pf_bbox_ext_y_set = false;
  // DBB (Dynamic Bounding Box)
  bool pf_dbb_enabled = true;
  int pf_dbb_margin_x = 3;
  int pf_dbb_margin_y = 5;
  int pf_dbb_relax_per_iter = 1;
  int pf_dbb_max_active_iter = 8;
  int pf_dbb_fanout_limit = 64;
  // Weighted A* heuristic
  double pf_astar_fac = 1.0;
  double pf_astar_fac_decay = 0.0;
  // GV (GlobalVision Steiner Potential Field)
  bool pf_gv_enabled = false;
  double pf_gv_sigma = 2.0;
  double pf_gv_edge_weight = 3.0;
  double pf_gv_pred_weight = 0.10;
  double pf_gv_min_discount = 0.80;
  int pf_gv_max_sinks = 20;
  int pf_gv_min_sinks = 5;
  int pf_gv_max_active_iter = 5;
  double pf_gv_field_iter_decay = 0.20;
  double pf_gv_cong_penalty = 0.50;
  int pf_gv_fanout_limit = 200;
  int pf_gv_build_budget = 999999;
  int pf_gv_rollback_iter = 8;
  double pf_gv_rollback_tol = 0.50;
  double pf_gv_probe_threshold = 0.50;
  double pf_gv_bail_ratio = 0.80;
  int pf_tail_stall_threshold = 10;
  int pf_tail_stall_patience = 3;
  float pf_tail_hist_decay = 0.1f;
  int pf_tail_hist_decay_interval = 10;
  int pf_gv_skip_probe = 0;

  // Topo embedding options
  bool topo_train = false;             // --topo-train: build role graph, train, export, exit
  std::string topo_emb_path;           // --topo-emb <path>: load embeddings for filtering
  float topo_lambda = 0.3f;            // --topo-lambda: direction score weight
  float topo_threshold = -0.40f;       // --topo-threshold: soft-mode hard floor (prune only extreme)
  float topo_hard_threshold = -0.50f;  // --topo-hard-threshold: hard-mode dir threshold (iter 1)
  int topo_max_active_iter = 15;       // --topo-max-active-iter: disable filter after this iter
  int topo_small_design_conns = 10000; // --topo-small-design-conns: hard-mode for small designs
  int topo_corridor_max_iter = 0;      // --topo-corridor-max-iter: corridor filter in iters 1..N (0=off)
  int topo_train_epochs = 80;          // --topo-train-epochs
  float topo_train_lr = 0.01f;         // --topo-train-lr
  float topo_train_temperature = 0.1f; // --topo-train-temperature
  int topo_train_neg = 16;             // --topo-train-neg
  int topo_train_smooth = 1;           // --topo-train-smooth
  int topo_train_max_edges = 500000;   // --topo-train-max-edges

  // M4-2 write-back self-check: inject a fake pip chain into one SIGNAL stub and write to --out.
  bool inject_enabled = false;
  std::uint32_t inject_net = PhysNetlist::kInvalidId;  // if invalid => auto pick
  std::uint32_t inject_stub = 0;                       // used when inject_net is set
  std::uint32_t inject_tile = PhysNetlist::kInvalidId; // if invalid => auto pick a tile with pips
  std::uint32_t inject_pip = 0;                        // pip local id (tileType.pips index)
  int inject_steps = 1;                                // how many pips to chain
};

struct ParseState
{
  bool pf_pres_fac_seen = false;
  bool pf_initial_pres_fac_seen = false;
};

namespace
{
  std::atomic<bool> g_stop_requested{false};

  void HandleSigInt(int)
  {
    g_stop_requested.store(true, std::memory_order_relaxed);
  }
} // namespace

static void PrintUsage(const char *argv0)
{
  std::cout
      << "Usage: " << argv0
      << " --device <path> --in <path> --out <path> [--config <path>]"
         " [--threads N] [--stats 0/1] [--simple-route 0/1] [--pathfinder 0/1]"
         " [--simple-max-stubs N] [--simple-progress-every K] [--simple-max-explore-nodes M]"
         " [--pf-max-iters N] [--pf-pres-fac X] [--pf-initial-pres-fac X]"
         " [--pf-pres-mult X] [--pf-max-pres-fac X] [--pf-hist-fac Y]"
         " [--pf-max-explore-nodes M] [--pf-progress-every K] [--pf-seed S]"
         " [--pf-sort-connections 0/1] [--pf-use-bbox 0/1]"
         " [--pf-bbox-margin N] [--pf-bbox-ext-x N] [--pf-bbox-ext-y N]"
         " [--pf-bias-weight X] [--pf-wirelength-weight X]"
         " [--pf-debug-first-fail 0/1]"
         " [--pf-filter-inaccessible 0/1] [--pf-filter-tile-types 0/1]"
         " [--pf-allow-intf-tiles 0/1]"
         " [--pf-use-uturn-nodes 0/1] [--pf-allow-special-wires 0/1]"
         " [--pf-endpoint-fallback 0/1]"
         " [--pf-filter-local-access 0/1]"
         " [--pf-lut-pin-swap 0/1] [--pf-lut-routethru 0/1]"
         " [--pf-allow-pseudo-pips 0/1] [--pf-fix-bounding-box 0/1]"
         " [--pf-lazy-graph 0/1]"
         " [--pf-rw-hints <path>] [--pf-rwgraph <path>]"
         " [--pf-rwgraph-conns <path>] [--pf-rwgraph-mask <path>]"
         " [--pf-route-out <path>]"
         " [--pf-conn-filter <path>]"
         " [--pf-dump-conns <path>] [--pf-dump-nodes <path>]"
         " [--pf-dump-max-lines N]"
         " [--inject 0/1] [--inject-net N] [--inject-stub M]"
         " [--inject-tile T] [--inject-pip P] [--inject-steps K]\n"
      << "Tip: export ETROUTE_PHYS_DEBUG=1 enables verbose dumps in PhysNetlist write-back (slow!).\n";
}

static bool StartsWith(const std::string &value, const std::string &prefix)
{
  return value.rfind(prefix, 0) == 0;
}

static bool ConsumeValue(int *index,
                         int argc,
                         char **argv,
                         const std::string &arg,
                         const std::string &name,
                         std::string *out,
                         std::string *error)
{
  const std::string prefix = name + "=";
  if (arg == name)
  {
    if (*index + 1 >= argc)
    {
      if (error)
      {
        *error = "Missing value for " + name;
      }
      return true;
    }
    *out = argv[++(*index)];
    return true;
  }
  if (StartsWith(arg, prefix))
  {
    *out = arg.substr(prefix.size());
    return true;
  }
  return false;
}

static std::string FormatDouble(double value)
{
  std::ostringstream oss;
  oss.setf(std::ios::fixed);
  oss << std::setprecision(6) << value;
  return oss.str();
}

static float FloatUlp(float value)
{
  float next = std::nextafterf(value, std::numeric_limits<float>::infinity());
  return next - value;
}

static double ComputeRwrouteMaxPresFac(double wirelength_weight)
{
  float weight = static_cast<float>(wirelength_weight);
  if (weight <= 0.0f)
  {
    return static_cast<double>(std::numeric_limits<float>::max());
  }
  const float max_ulp = weight / 8.0f;
  float max_pres_fac = std::numeric_limits<float>::max();
  while (FloatUlp(max_pres_fac) >= max_ulp)
  {
    max_pres_fac *= 0.5f;
  }
  return static_cast<double>(max_pres_fac);
}

static bool ReadFileToString(const std::string &path,
                             std::string *contents,
                             std::string *error)
{
  std::ifstream input(path);
  if (!input)
  {
    if (error)
      *error = "Failed to open config file";
    return false;
  }
  std::ostringstream oss;
  oss << input.rdbuf();
  if (!input.good() && !input.eof())
  {
    if (error)
      *error = "Failed to read config file";
    return false;
  }
  if (contents)
  {
    *contents = oss.str();
  }
  return true;
}

static std::string ShellEscape(const std::string &value)
{
  std::string escaped = "'";
  for (char c : value)
  {
    if (c == '\'')
    {
      escaped += "'\"'\"'";
    }
    else
    {
      escaped += c;
    }
  }
  escaped += "'";
  return escaped;
}

static std::filesystem::path ResolveWirelengthAnalyzerPath(const std::string &argv0)
{
  std::vector<std::filesystem::path> candidates;
  std::error_code ec;
  std::filesystem::path exe_path = std::filesystem::absolute(argv0, ec);
  if (!ec)
  {
    std::filesystem::path repo_root =
        exe_path.parent_path().parent_path().parent_path().parent_path();
    candidates.push_back(repo_root / "wirelength_analyzer" / "wa.py");
  }
  candidates.push_back(std::filesystem::current_path() / "wirelength_analyzer" / "wa.py");

  for (const auto &candidate : candidates)
  {
    if (std::filesystem::exists(candidate))
    {
      return candidate;
    }
  }
  return {};
}

static bool ExtractCriticalPathWirelength(const std::string &output,
                                          double *out_value,
                                          std::string *error)
{
  if (!out_value)
  {
    if (error)
    {
      *error = "Output pointer is null";
    }
    return false;
  }
  std::istringstream iss(output);
  std::string line;
  while (std::getline(iss, line))
  {
    if (line.find("Critical Path") == std::string::npos)
    {
      continue;
    }
    std::size_t pos = line.find("Wirelength:");
    if (pos == std::string::npos)
    {
      continue;
    }
    std::string tail = line.substr(pos + std::string("Wirelength:").size());
    std::istringstream val_stream(tail);
    double value = 0.0;
    if (!(val_stream >> value))
    {
      if (error)
      {
        *error = "Failed to parse Critical Path Wirelength";
      }
      return false;
    }
    *out_value = value;
    return true;
  }
  if (error)
  {
    *error = "Critical Path Wirelength not found in wa.py output";
  }
  return false;
}

static bool RunCriticalPathWirelength(const std::string &argv0,
                                      const std::string &phys_path,
                                      double *out_value,
                                      std::string *error)
{
  std::filesystem::path script_path = ResolveWirelengthAnalyzerPath(argv0);
  if (script_path.empty())
  {
    if (error)
    {
      *error = "wa.py not found (expected wirelength_analyzer/wa.py)";
    }
    return false;
  }

  std::error_code ec;
  std::filesystem::path tmp_dir = std::filesystem::temp_directory_path(ec);
  if (ec)
  {
    tmp_dir = std::filesystem::current_path();
  }
  std::filesystem::path out_path = tmp_dir / "etroute_wa_critical_path.log";

  std::ostringstream command;
  command << "python3 " << ShellEscape(script_path.string())
          << " -v 0 --mode critical-path " << ShellEscape(phys_path)
          << " > " << ShellEscape(out_path.string()) << " 2>&1";

  int rc = std::system(command.str().c_str());
  if (rc != 0)
  {
    if (error)
    {
      *error = "wa.py failed with status " + std::to_string(rc);
    }
    return false;
  }

  std::string output;
  std::string read_error;
  if (!ReadFileToString(out_path.string(), &output, &read_error))
  {
    if (error)
    {
      *error = read_error;
    }
    return false;
  }

  return ExtractCriticalPathWirelength(output, out_value, error);
}

static void ScanConfigPath(int argc, char **argv, std::string *config_path)
{
  std::string error;
  for (int i = 1; i < argc; ++i)
  {
    std::string arg = argv[i];
    std::string value;
    if (ConsumeValue(&i, argc, argv, arg, "--config", &value, &error))
    {
      if (!error.empty())
      {
        return;
      }
      if (config_path)
      {
        *config_path = value;
      }
    }
  }
}

template <typename T, typename Getter>
static bool ResolveConfigValue(const ConfigLoader &loader,
                               const ConfigLoader::Value &root,
                               const ConfigLoader::Value *nested,
                               const char *flat_key,
                               const char *nested_key,
                               const char *nested_prefix,
                               Getter getter,
                               T *out_value,
                               std::vector<std::string> *warnings,
                               bool *out_from_flat)
{
  bool flat_ok = false;
  bool nested_ok = false;
  T flat_value{};
  T nested_value{};
  std::string flat_label = flat_key ? std::string(flat_key) : std::string();
  std::string nested_label;
  if (nested_key && nested_prefix)
  {
    nested_label = std::string(nested_prefix) + "." + nested_key;
  }
  else if (nested_key)
  {
    nested_label = nested_key;
  }

  if (flat_key)
  {
    if (getter(root, flat_key, &flat_value, flat_label))
    {
      flat_ok = true;
    }
  }
  if (nested && nested_key)
  {
    if (getter(*nested, nested_key, &nested_value, nested_label))
    {
      nested_ok = true;
    }
  }

  if (flat_ok && nested_ok && warnings && flat_key)
  {
    warnings->push_back("config flat key '" + std::string(flat_key) +
                        "' overrides nested '" + nested_label + "'");
  }

  if (flat_ok)
  {
    if (out_value)
      *out_value = flat_value;
    if (out_from_flat)
      *out_from_flat = true;
    return true;
  }
  if (nested_ok)
  {
    if (out_value)
      *out_value = nested_value;
    if (out_from_flat)
      *out_from_flat = false;
    return true;
  }
  return false;
}

static void ApplyConfigToOptions(const ConfigLoader &loader,
                                 Options *options,
                                 std::vector<std::string> *warnings)
{
  if (!options || loader.root().type != ConfigLoader::Value::Type::kObject)
  {
    if (warnings)
    {
      warnings->push_back("config root is not an object; ignoring config");
    }
    return;
  }

  const ConfigLoader::Value &root = loader.root();
  const ConfigLoader::Value *global_obj = nullptr;
  const ConfigLoader::Value *simple_obj = nullptr;
  const ConfigLoader::Value *pathfinder_obj = nullptr;
  const ConfigLoader::Value *inject_obj = nullptr;

  loader.GetObject(root, "global", &global_obj, "global");
  loader.GetObject(root, "simple", &simple_obj, "simple");

  const ConfigLoader::Value *pathfinder_value = loader.FindValue(root, "pathfinder", nullptr);
  if (pathfinder_value && pathfinder_value->type == ConfigLoader::Value::Type::kObject)
  {
    pathfinder_obj = pathfinder_value;
  }
  const ConfigLoader::Value *inject_value = loader.FindValue(root, "inject", nullptr);
  if (inject_value && inject_value->type == ConfigLoader::Value::Type::kObject)
  {
    inject_obj = inject_value;
  }

  static const std::vector<std::string> kRootKeys = {
      "global",
      "simple",
      "pathfinder",
      "inject",
      "threads",
      "stats",
      "simple-route",
      "simple-max-stubs",
      "simple-progress-every",
      "simple-max-explore-nodes",
      "pf-max-iters",
      "pf-pres-fac",
      "pf-initial-pres-fac",
      "pf-pres-mult",
      "pf-max-pres-fac",
      "pf-hist-fac",
      "pf-max-explore-nodes",
      "pf-progress-every",
      "pf-seed",
      "pf-sort-connections",
      "pf-use-bbox",
      "pf-bbox-margin",
      "pf-bbox-ext-x",
      "pf-bbox-ext-y",
      "pf-dbb-enabled",
      "pf-dbb-margin-x",
      "pf-dbb-margin-y",
      "pf-dbb-relax-per-iter",
      "pf-dbb-max-active-iter",
      "pf-dbb-fanout-limit",
      "pf-astar-fac",
      "pf-astar-fac-decay",
      "pf-bias-weight",
      "pf-wirelength-weight",
      "pf-debug-first-fail",
      "pf-filter-inaccessible",
      "pf-filter-tile-types",
      "pf-allow-intf-tiles",
      "pf-use-uturn-nodes",
      "pf-allow-special-wires",
      "pf-allow-pseudo-pips",
      "pf-fix-bounding-box",
      "pf-lazy-graph",
      "pf-endpoint-fallback",
      "pf-filter-local-access",
      "pf-lut-pin-swap",
      "pf-lut-routethru",
      "pf-rw-hints",
      "pf-rwgraph",
      "pf-rwgraph-conns",
      "pf-rwgraph-mask",
      "pf-route-out",
      "pf-dump-conns",
      "pf-dump-nodes",
      "pf-dump-max-lines",
      "inject-net",
      "inject-stub",
      "inject-tile",
      "inject-pip",
      "inject-steps",
  };
  static const std::vector<std::string> kGlobalKeys = {
      "threads",
      "stats",
  };
  static const std::vector<std::string> kSimpleKeys = {
      "enable",
      "max-stubs",
      "progress-every",
      "max-explore-nodes",
  };
  static const std::vector<std::string> kPathfinderKeys = {
      "enable",
      "max-iters",
      "pres-fac",
      "initial-pres-fac",
      "pres-mult",
      "max-pres-fac",
      "hist-fac",
      "max-explore-nodes",
      "progress-every",
      "seed",
      "sort-connections",
      "use-bbox",
      "bbox-margin",
      "bbox-ext-x",
      "bbox-ext-y",
      "bias-weight",
      "wirelength-weight",
      "debug-first-fail",
      "filter-inaccessible",
      "filter-tile-types",
      "allow-intf-tiles",
      "use-uturn-nodes",
      "allow-special-wires",
      "allow-pseudo-pips",
      "fix-bounding-box",
      "lazy-graph",
      "endpoint-fallback",
      "filter-local-access",
      "lut-pin-swap",
      "lut-routethru",
      "rw-hints",
      "rwgraph",
      "rwgraph-conns",
      "rwgraph-mask",
      "route-out",
      "dump-conns",
      "dump-nodes",
      "dump-max-lines",
  };
  static const std::vector<std::string> kInjectKeys = {
      "enable",
      "net",
      "stub",
      "tile",
      "pip",
      "steps",
  };

  loader.WarnUnknownKeys(root, kRootKeys, "");
  if (global_obj)
    loader.WarnUnknownKeys(*global_obj, kGlobalKeys, "global");
  if (simple_obj)
    loader.WarnUnknownKeys(*simple_obj, kSimpleKeys, "simple");
  if (pathfinder_obj)
    loader.WarnUnknownKeys(*pathfinder_obj, kPathfinderKeys, "pathfinder");
  if (inject_obj)
    loader.WarnUnknownKeys(*inject_obj, kInjectKeys, "inject");

  auto get_bool = [&](const ConfigLoader::Value &obj,
                      const std::string &key,
                      bool *out,
                      const std::string &ctx)
  {
    return loader.GetBool(obj, key, out, ctx);
  };
  auto get_int = [&](const ConfigLoader::Value &obj,
                     const std::string &key,
                     int *out,
                     const std::string &ctx)
  {
    return loader.GetInt(obj, key, out, ctx);
  };
  auto get_u32 = [&](const ConfigLoader::Value &obj,
                     const std::string &key,
                     std::uint32_t *out,
                     const std::string &ctx)
  {
    return loader.GetUInt32(obj, key, out, ctx);
  };
  auto get_double = [&](const ConfigLoader::Value &obj,
                        const std::string &key,
                        double *out,
                        const std::string &ctx)
  {
    return loader.GetDouble(obj, key, out, ctx);
  };
  auto get_string = [&](const ConfigLoader::Value &obj,
                        const std::string &key,
                        std::string *out,
                        const std::string &ctx)
  {
    return loader.GetString(obj, key, out, ctx);
  };

  int threads_value = 0;
  if (ResolveConfigValue(loader,
                         root,
                         global_obj,
                         "threads",
                         "threads",
                         "global",
                         get_int,
                         &threads_value,
                         warnings,
                         nullptr))
  {
    if (threads_value <= 0)
    {
      if (warnings)
      {
        warnings->push_back("config invalid threads: " + std::to_string(threads_value));
      }
    }
    else
    {
      options->threads = threads_value;
    }
  }

  bool stats_value = false;
  if (ResolveConfigValue(loader,
                         root,
                         global_obj,
                         "stats",
                         "stats",
                         "global",
                         get_bool,
                         &stats_value,
                         warnings,
                         nullptr))
  {
    options->stats_enabled = stats_value;
  }

  bool simple_enable = false;
  if (ResolveConfigValue(loader,
                         root,
                         simple_obj,
                         "simple-route",
                         "enable",
                         "simple",
                         get_bool,
                         &simple_enable,
                         warnings,
                         nullptr))
  {
    options->simple_route_enabled = simple_enable;
  }

  if (pathfinder_obj)
  {
    bool pathfinder_enable = false;
    if (loader.GetBool(*pathfinder_obj, "enable", &pathfinder_enable, "pathfinder.enable"))
    {
      options->pathfinder_enabled = pathfinder_enable;
    }
  }
  else
  {
    bool pathfinder_enable = false;
    if (loader.GetBool(root, "pathfinder", &pathfinder_enable, "pathfinder"))
    {
      options->pathfinder_enabled = pathfinder_enable;
    }
  }

  if (inject_obj)
  {
    bool inject_enable = false;
    if (loader.GetBool(*inject_obj, "enable", &inject_enable, "inject.enable"))
    {
      options->inject_enabled = inject_enable;
    }
  }
  else
  {
    bool inject_enable = false;
    if (loader.GetBool(root, "inject", &inject_enable, "inject"))
    {
      options->inject_enabled = inject_enable;
    }
  }

  std::uint32_t simple_max_stubs = 0;
  if (ResolveConfigValue(loader,
                         root,
                         simple_obj,
                         "simple-max-stubs",
                         "max-stubs",
                         "simple",
                         get_u32,
                         &simple_max_stubs,
                         warnings,
                         nullptr))
  {
    options->simple_max_stubs = simple_max_stubs;
  }

  std::uint32_t simple_progress = 0;
  if (ResolveConfigValue(loader,
                         root,
                         simple_obj,
                         "simple-progress-every",
                         "progress-every",
                         "simple",
                         get_u32,
                         &simple_progress,
                         warnings,
                         nullptr))
  {
    options->simple_progress_every = (simple_progress == 0 ? 5000 : simple_progress);
  }

  std::uint32_t simple_max_nodes = 0;
  if (ResolveConfigValue(loader,
                         root,
                         simple_obj,
                         "simple-max-explore-nodes",
                         "max-explore-nodes",
                         "simple",
                         get_u32,
                         &simple_max_nodes,
                         warnings,
                         nullptr))
  {
    options->simple_max_explore_nodes = simple_max_nodes;
  }

  std::uint32_t pf_max_iters = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-max-iters",
                         "max-iters",
                         "pathfinder",
                         get_u32,
                         &pf_max_iters,
                         warnings,
                         nullptr))
  {
    if (pf_max_iters == 0)
    {
      if (warnings)
        warnings->push_back("config invalid pf-max-iters: 0");
    }
    else
    {
      options->pf_max_iters = pf_max_iters;
    }
  }

  double flat_initial = 0.0;
  double flat_pres = 0.0;
  double nested_initial = 0.0;
  double nested_pres = 0.0;
  bool has_flat_initial =
      loader.GetDouble(root, "pf-initial-pres-fac", &flat_initial, "pf-initial-pres-fac");
  bool has_flat_pres =
      loader.GetDouble(root, "pf-pres-fac", &flat_pres, "pf-pres-fac");
  bool has_nested_initial =
      pathfinder_obj &&
      loader.GetDouble(*pathfinder_obj,
                       "initial-pres-fac",
                       &nested_initial,
                       "pathfinder.initial-pres-fac");
  bool has_nested_pres =
      pathfinder_obj &&
      loader.GetDouble(*pathfinder_obj, "pres-fac", &nested_pres, "pathfinder.pres-fac");

  std::string flat_key_used;
  bool flat_has_value = false;
  if (has_flat_initial && has_flat_pres)
  {
    if (warnings)
    {
      warnings->push_back(
          "config key 'pf-pres-fac' ignored because 'pf-initial-pres-fac' is set "
          "(explicit initial wins)");
    }
  }
  if (has_flat_initial)
  {
    flat_has_value = true;
    flat_key_used = "pf-initial-pres-fac";
    options->pf_initial_pres_fac = flat_initial;
  }
  else if (has_flat_pres)
  {
    flat_has_value = true;
    flat_key_used = "pf-pres-fac";
    options->pf_initial_pres_fac = flat_pres;
  }

  std::string nested_key_used;
  bool nested_has_value = false;
  double nested_value = 0.0;
  if (has_nested_initial && has_nested_pres)
  {
    if (warnings)
    {
      warnings->push_back(
          "config key 'pathfinder.pres-fac' ignored because 'pathfinder.initial-pres-fac' is "
          "set (explicit initial wins)");
    }
  }
  if (has_nested_initial)
  {
    nested_has_value = true;
    nested_key_used = "pathfinder.initial-pres-fac";
    nested_value = nested_initial;
  }
  else if (has_nested_pres)
  {
    nested_has_value = true;
    nested_key_used = "pathfinder.pres-fac";
    nested_value = nested_pres;
  }

  if (flat_has_value && nested_has_value)
  {
    if (warnings)
    {
      warnings->push_back("config flat key '" + flat_key_used + "' overrides nested '" +
                          nested_key_used + "'");
    }
  }
  else if (nested_has_value && !flat_has_value)
  {
    options->pf_initial_pres_fac = nested_value;
  }

  double pf_pres_mult = 0.0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-pres-mult",
                         "pres-mult",
                         "pathfinder",
                         get_double,
                         &pf_pres_mult,
                         warnings,
                         nullptr))
  {
    options->pf_pres_mult = pf_pres_mult;
  }

  double pf_max_pres_fac = 0.0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-max-pres-fac",
                         "max-pres-fac",
                         "pathfinder",
                         get_double,
                         &pf_max_pres_fac,
                         warnings,
                         nullptr))
  {
    options->pf_max_pres_fac = pf_max_pres_fac;
    options->pf_max_pres_fac_set = true;
  }

  double pf_hist_fac = 0.0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-hist-fac",
                         "hist-fac",
                         "pathfinder",
                         get_double,
                         &pf_hist_fac,
                         warnings,
                         nullptr))
  {
    options->pf_hist_fac = pf_hist_fac;
  }

  std::uint32_t pf_max_nodes = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-max-explore-nodes",
                         "max-explore-nodes",
                         "pathfinder",
                         get_u32,
                         &pf_max_nodes,
                         warnings,
                         nullptr))
  {
    options->pf_max_explore_nodes = pf_max_nodes;
  }

  std::uint32_t pf_progress_every = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-progress-every",
                         "progress-every",
                         "pathfinder",
                         get_u32,
                         &pf_progress_every,
                         warnings,
                         nullptr))
  {
    options->pf_progress_every = (pf_progress_every == 0 ? 5000 : pf_progress_every);
  }

  std::uint32_t pf_seed = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-seed",
                         "seed",
                         "pathfinder",
                         get_u32,
                         &pf_seed,
                         warnings,
                         nullptr))
  {
    options->pf_seed = pf_seed;
  }

  bool pf_sort_connections = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-sort-connections",
                         "sort-connections",
                         "pathfinder",
                         get_bool,
                         &pf_sort_connections,
                         warnings,
                         nullptr))
  {
    options->pf_sort_connections = pf_sort_connections;
  }

  bool pf_use_bbox = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-use-bbox",
                         "use-bbox",
                         "pathfinder",
                         get_bool,
                         &pf_use_bbox,
                         warnings,
                         nullptr))
  {
    options->pf_use_bbox = pf_use_bbox;
  }

  int pf_bbox_margin = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-bbox-margin",
                         "bbox-margin",
                         "pathfinder",
                         get_int,
                         &pf_bbox_margin,
                         warnings,
                         nullptr))
  {
    options->pf_bbox_margin = pf_bbox_margin;
    options->pf_bbox_margin_set = true;
  }

  int pf_bbox_ext_x = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-bbox-ext-x",
                         "bbox-ext-x",
                         "pathfinder",
                         get_int,
                         &pf_bbox_ext_x,
                         warnings,
                         nullptr))
  {
    options->pf_bbox_ext_x = pf_bbox_ext_x;
    options->pf_bbox_ext_x_set = true;
  }

  int pf_bbox_ext_y = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-bbox-ext-y",
                         "bbox-ext-y",
                         "pathfinder",
                         get_int,
                         &pf_bbox_ext_y,
                         warnings,
                         nullptr))
  {
    options->pf_bbox_ext_y = pf_bbox_ext_y;
    options->pf_bbox_ext_y_set = true;
  }

  // --- DBB config ---
  bool pf_dbb_enabled = false;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-dbb-enabled", "dbb-enabled", "pathfinder",
                         get_bool, &pf_dbb_enabled, warnings, nullptr))
  {
    options->pf_dbb_enabled = pf_dbb_enabled;
  }
  int pf_dbb_margin_x = 0;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-dbb-margin-x", "dbb-margin-x", "pathfinder",
                         get_int, &pf_dbb_margin_x, warnings, nullptr))
  {
    options->pf_dbb_margin_x = pf_dbb_margin_x;
  }
  int pf_dbb_margin_y = 0;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-dbb-margin-y", "dbb-margin-y", "pathfinder",
                         get_int, &pf_dbb_margin_y, warnings, nullptr))
  {
    options->pf_dbb_margin_y = pf_dbb_margin_y;
  }
  int pf_dbb_relax_per_iter = 0;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-dbb-relax-per-iter", "dbb-relax-per-iter", "pathfinder",
                         get_int, &pf_dbb_relax_per_iter, warnings, nullptr))
  {
    options->pf_dbb_relax_per_iter = pf_dbb_relax_per_iter;
  }
  int pf_dbb_max_active_iter = 0;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-dbb-max-active-iter", "dbb-max-active-iter", "pathfinder",
                         get_int, &pf_dbb_max_active_iter, warnings, nullptr))
  {
    options->pf_dbb_max_active_iter = pf_dbb_max_active_iter;
  }
  int pf_dbb_fanout_limit = 0;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-dbb-fanout-limit", "dbb-fanout-limit", "pathfinder",
                         get_int, &pf_dbb_fanout_limit, warnings, nullptr))
  {
    options->pf_dbb_fanout_limit = pf_dbb_fanout_limit;
  }
  double pf_astar_fac = 0.0;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-astar-fac", "astar-fac", "pathfinder",
                         get_double, &pf_astar_fac, warnings, nullptr))
  {
    options->pf_astar_fac = pf_astar_fac;
  }
  double pf_astar_fac_decay = 0.0;
  if (ResolveConfigValue(loader, root, pathfinder_obj,
                         "pf-astar-fac-decay", "astar-fac-decay", "pathfinder",
                         get_double, &pf_astar_fac_decay, warnings, nullptr))
  {
    options->pf_astar_fac_decay = pf_astar_fac_decay;
  }

  double pf_bias_weight = 0.0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-bias-weight",
                         "bias-weight",
                         "pathfinder",
                         get_double,
                         &pf_bias_weight,
                         warnings,
                         nullptr))
  {
    options->pf_bias_weight = pf_bias_weight;
  }

  double pf_wirelength_weight = 0.0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-wirelength-weight",
                         "wirelength-weight",
                         "pathfinder",
                         get_double,
                         &pf_wirelength_weight,
                         warnings,
                         nullptr))
  {
    if (pf_wirelength_weight < 0.0 || pf_wirelength_weight > 1.0)
    {
      if (warnings)
      {
        warnings->push_back("config invalid pf-wirelength-weight: " +
                            FormatDouble(pf_wirelength_weight));
      }
    }
    else
    {
      options->pf_wirelength_weight = pf_wirelength_weight;
    }
  }

  double pf_hop_penalty = 0.0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-hop-penalty",
                         "hop-penalty",
                         "pathfinder",
                         get_double,
                         &pf_hop_penalty,
                         warnings,
                         nullptr))
  {
    if (pf_hop_penalty < 0.0)
    {
      if (warnings)
      {
        warnings->push_back("config invalid pf-hop-penalty: " +
                            FormatDouble(pf_hop_penalty));
      }
    }
    else
    {
      options->pf_hop_penalty = pf_hop_penalty;
    }
  }

  bool pf_debug_first_fail = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-debug-first-fail",
                         "debug-first-fail",
                         "pathfinder",
                         get_bool,
                         &pf_debug_first_fail,
                         warnings,
                         nullptr))
  {
    options->pf_debug_first_fail = pf_debug_first_fail;
  }

  bool pf_filter_inaccessible = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-filter-inaccessible",
                         "filter-inaccessible",
                         "pathfinder",
                         get_bool,
                         &pf_filter_inaccessible,
                         warnings,
                         nullptr))
  {
    options->pf_filter_inaccessible = pf_filter_inaccessible;
  }

  bool pf_filter_tile_types = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-filter-tile-types",
                         "filter-tile-types",
                         "pathfinder",
                         get_bool,
                         &pf_filter_tile_types,
                         warnings,
                         nullptr))
  {
    options->pf_filter_tile_types = pf_filter_tile_types;
  }

  bool pf_allow_intf_tiles = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-allow-intf-tiles",
                         "allow-intf-tiles",
                         "pathfinder",
                         get_bool,
                         &pf_allow_intf_tiles,
                         warnings,
                         nullptr))
  {
    options->pf_allow_intf_tiles = pf_allow_intf_tiles;
  }

  bool pf_use_uturn_nodes = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-use-uturn-nodes",
                         "use-uturn-nodes",
                         "pathfinder",
                         get_bool,
                         &pf_use_uturn_nodes,
                         warnings,
                         nullptr))
  {
    options->pf_use_uturn_nodes = pf_use_uturn_nodes;
  }

  bool pf_allow_special_wires = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-allow-special-wires",
                         "allow-special-wires",
                         "pathfinder",
                         get_bool,
                         &pf_allow_special_wires,
                         warnings,
                         nullptr))
  {
    options->pf_allow_special_wires = pf_allow_special_wires;
  }

  bool pf_allow_pseudo_pips = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-allow-pseudo-pips",
                         "allow-pseudo-pips",
                         "pathfinder",
                         get_bool,
                         &pf_allow_pseudo_pips,
                         warnings,
                         nullptr))
  {
    options->pf_allow_pseudo_pips = pf_allow_pseudo_pips;
  }

  bool pf_fix_bounding_box = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-fix-bounding-box",
                         "fix-bounding-box",
                         "pathfinder",
                         get_bool,
                         &pf_fix_bounding_box,
                         warnings,
                         nullptr))
  {
    options->pf_fix_bounding_box = pf_fix_bounding_box;
  }

  bool pf_lazy_graph = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-lazy-graph",
                         "lazy-graph",
                         "pathfinder",
                         get_bool,
                         &pf_lazy_graph,
                         warnings,
                         nullptr))
  {
    options->pf_lazy_graph = pf_lazy_graph;
  }

  bool pf_endpoint_fallback = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-endpoint-fallback",
                         "endpoint-fallback",
                         "pathfinder",
                         get_bool,
                         &pf_endpoint_fallback,
                         warnings,
                         nullptr))
  {
    options->pf_endpoint_fallback = pf_endpoint_fallback;
  }

  bool pf_filter_local_access = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-filter-local-access",
                         "filter-local-access",
                         "pathfinder",
                         get_bool,
                         &pf_filter_local_access,
                         warnings,
                         nullptr))
  {
    options->pf_filter_local_access = pf_filter_local_access;
  }

  bool pf_lut_pin_swap = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-lut-pin-swap",
                         "lut-pin-swap",
                         "pathfinder",
                         get_bool,
                         &pf_lut_pin_swap,
                         warnings,
                         nullptr))
  {
    options->pf_lut_pin_swap = pf_lut_pin_swap;
  }

  bool pf_lut_routethru = false;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-lut-routethru",
                         "lut-routethru",
                         "pathfinder",
                         get_bool,
                         &pf_lut_routethru,
                         warnings,
                         nullptr))
  {
    options->pf_lut_routethru = pf_lut_routethru;
  }

  std::string pf_rw_hints;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-rw-hints",
                         "rw-hints",
                         "pathfinder",
                         get_string,
                         &pf_rw_hints,
                         warnings,
                         nullptr))
  {
    options->pf_rw_hints_path = pf_rw_hints;
  }

  std::string pf_rwgraph;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-rwgraph",
                         "rwgraph",
                         "pathfinder",
                         get_string,
                         &pf_rwgraph,
                         warnings,
                         nullptr))
  {
    options->pf_rwgraph_path = pf_rwgraph;
  }

  std::string pf_rwgraph_conns;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-rwgraph-conns",
                         "rwgraph-conns",
                         "pathfinder",
                         get_string,
                         &pf_rwgraph_conns,
                         warnings,
                         nullptr))
  {
    options->pf_rwgraph_conns_path = pf_rwgraph_conns;
  }

  std::string pf_rwgraph_mask;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-rwgraph-mask",
                         "rwgraph-mask",
                         "pathfinder",
                         get_string,
                         &pf_rwgraph_mask,
                         warnings,
                         nullptr))
  {
    options->pf_rwgraph_mask_path = pf_rwgraph_mask;
  }

  std::string pf_route_out;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-route-out",
                         "route-out",
                         "pathfinder",
                         get_string,
                         &pf_route_out,
                         warnings,
                         nullptr))
  {
    options->pf_route_out_path = pf_route_out;
  }

  std::string pf_dump_conns;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-dump-conns",
                         "dump-conns",
                         "pathfinder",
                         get_string,
                         &pf_dump_conns,
                         warnings,
                         nullptr))
  {
    options->pf_dump_conns_path = pf_dump_conns;
  }

  std::string pf_dump_nodes;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-dump-nodes",
                         "dump-nodes",
                         "pathfinder",
                         get_string,
                         &pf_dump_nodes,
                         warnings,
                         nullptr))
  {
    options->pf_dump_nodes_path = pf_dump_nodes;
  }

  std::uint32_t pf_dump_max_lines = 0;
  if (ResolveConfigValue(loader,
                         root,
                         pathfinder_obj,
                         "pf-dump-max-lines",
                         "dump-max-lines",
                         "pathfinder",
                         get_u32,
                         &pf_dump_max_lines,
                         warnings,
                         nullptr))
  {
    options->pf_dump_max_lines = pf_dump_max_lines;
  }

  std::uint32_t inject_net = 0;
  if (ResolveConfigValue(loader,
                         root,
                         inject_obj,
                         "inject-net",
                         "net",
                         "inject",
                         get_u32,
                         &inject_net,
                         warnings,
                         nullptr))
  {
    options->inject_net = inject_net;
  }

  std::uint32_t inject_stub = 0;
  if (ResolveConfigValue(loader,
                         root,
                         inject_obj,
                         "inject-stub",
                         "stub",
                         "inject",
                         get_u32,
                         &inject_stub,
                         warnings,
                         nullptr))
  {
    options->inject_stub = inject_stub;
  }

  std::uint32_t inject_tile = 0;
  if (ResolveConfigValue(loader,
                         root,
                         inject_obj,
                         "inject-tile",
                         "tile",
                         "inject",
                         get_u32,
                         &inject_tile,
                         warnings,
                         nullptr))
  {
    options->inject_tile = inject_tile;
  }

  std::uint32_t inject_pip = 0;
  if (ResolveConfigValue(loader,
                         root,
                         inject_obj,
                         "inject-pip",
                         "pip",
                         "inject",
                         get_u32,
                         &inject_pip,
                         warnings,
                         nullptr))
  {
    options->inject_pip = inject_pip;
  }

  int inject_steps = 0;
  if (ResolveConfigValue(loader,
                         root,
                         inject_obj,
                         "inject-steps",
                         "steps",
                         "inject",
                         get_int,
                         &inject_steps,
                         warnings,
                         nullptr))
  {
    if (inject_steps <= 0)
    {
      if (warnings)
      {
        warnings->push_back("config invalid inject-steps: " + std::to_string(inject_steps));
      }
    }
    else
    {
      options->inject_steps = inject_steps;
    }
  }
}

static void PrintEffectiveConfig(const Options &options,
                                 const std::string &config_path,
                                 bool config_load_ok)
{
  auto format_id = [](std::uint32_t value) -> std::string
  {
    if (value == PhysNetlist::kInvalidId)
    {
      return "-1";
    }
    return std::to_string(value);
  };

  std::cout << "[route] config path=" << (config_path.empty() ? "<none>" : config_path)
            << " load_ok=" << (config_load_ok ? 1 : 0) << "\n";
  std::cout << "[route] effective global threads=" << options.threads
            << " stats=" << (options.stats_enabled ? 1 : 0)
            << " simple=" << (options.simple_route_enabled ? 1 : 0)
            << " pathfinder=" << (options.pathfinder_enabled ? 1 : 0)
            << " inject=" << (options.inject_enabled ? 1 : 0) << "\n";
  std::cout << "[route] effective simple enable=" << (options.simple_route_enabled ? 1 : 0)
            << " max-stubs=" << options.simple_max_stubs
            << " progress-every=" << options.simple_progress_every
            << " max-explore-nodes=" << options.simple_max_explore_nodes << "\n";
  std::cout << "[route] effective pf enable=" << (options.pathfinder_enabled ? 1 : 0)
            << " max-iters=" << options.pf_max_iters
            << " initial-pres-fac=" << FormatDouble(options.pf_initial_pres_fac)
            << " pres-mult=" << FormatDouble(options.pf_pres_mult)
            << " max-pres-fac=" << FormatDouble(options.pf_max_pres_fac)
            << " hist-fac=" << FormatDouble(options.pf_hist_fac)
            << " max-explore-nodes=" << options.pf_max_explore_nodes
            << " progress-every=" << options.pf_progress_every
            << " seed=" << options.pf_seed
            << " sort-connections=" << (options.pf_sort_connections ? 1 : 0)
            << " use-bbox=" << (options.pf_use_bbox ? 1 : 0)
            << " bbox-margin=" << options.pf_bbox_margin
            << " bbox-ext-x=" << options.pf_bbox_ext_x
            << " bbox-ext-y=" << options.pf_bbox_ext_y
            << " bias-weight=" << FormatDouble(options.pf_bias_weight)
            << " wirelength-weight=" << FormatDouble(options.pf_wirelength_weight)
            << " debug-first-fail=" << (options.pf_debug_first_fail ? 1 : 0)
            << " filter-inaccessible=" << (options.pf_filter_inaccessible ? 1 : 0)
            << " filter-tile-types=" << (options.pf_filter_tile_types ? 1 : 0)
            << " allow-intf-tiles=" << (options.pf_allow_intf_tiles ? 1 : 0)
            << " use-uturn-nodes=" << (options.pf_use_uturn_nodes ? 1 : 0)
            << " allow-special-wires=" << (options.pf_allow_special_wires ? 1 : 0)
            << " allow-pseudo-pips=" << (options.pf_allow_pseudo_pips ? 1 : 0)
            << " fix-bounding-box=" << (options.pf_fix_bounding_box ? 1 : 0)
            << " endpoint-fallback=" << (options.pf_endpoint_fallback ? 1 : 0)
            << " filter-local-access=" << (options.pf_filter_local_access ? 1 : 0)
            << " lut-pin-swap=" << (options.pf_lut_pin_swap ? 1 : 0)
            << "\n";
  std::cout << "[route] effective inject enable=" << (options.inject_enabled ? 1 : 0)
            << " net=" << format_id(options.inject_net)
            << " stub=" << options.inject_stub
            << " tile=" << format_id(options.inject_tile)
            << " pip=" << options.inject_pip
            << " steps=" << options.inject_steps << "\n";
}

static bool ParseArgs(int argc,
                      char **argv,
                      Options *options,
                      bool *show_help,
                      std::string *error,
                      ParseState *parse_state)
{
  if (error)
    error->clear();
  if (parse_state)
  {
    parse_state->pf_pres_fac_seen = false;
    parse_state->pf_initial_pres_fac_seen = false;
  }
  for (int i = 1; i < argc; ++i)
  {
    std::string arg = argv[i];
    if (arg == "-h" || arg == "--help")
    {
      *show_help = true;
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--device", &options->device_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--in", &options->input_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--out", &options->output_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--config", &options->config_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    std::string threads_value;
    if (ConsumeValue(&i, argc, argv, arg, "--threads", &threads_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->threads = std::stoi(threads_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --threads: " + threads_value;
        return false;
      }
      if (options->threads <= 0)
      {
        if (error)
          *error = "Invalid value for --threads: " + threads_value;
        return false;
      }
      continue;
    }

    std::string stats_value;
    if (ConsumeValue(&i, argc, argv, arg, "--stats", &stats_value, error))
    {
      if (error && !error->empty())
        return false;
      int stats_flag = 1;
      try
      {
        stats_flag = std::stoi(stats_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --stats: " + stats_value;
        return false;
      }
      if (stats_flag != 0 && stats_flag != 1)
      {
        if (error)
          *error = "Invalid value for --stats: " + stats_value;
        return false;
      }
      options->stats_enabled = (stats_flag == 1);
      continue;
    }

    // ---- Simple route options ----
    std::string simple_value;
    if (ConsumeValue(&i, argc, argv, arg, "--simple-route", &simple_value, error))
    {
      if (error && !error->empty())
        return false;
      int simple_flag = 0;
      try
      {
        simple_flag = std::stoi(simple_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --simple-route: " + simple_value;
        return false;
      }
      if (simple_flag != 0 && simple_flag != 1)
      {
        if (error)
          *error = "Invalid value for --simple-route: " + simple_value;
        return false;
      }
      options->simple_route_enabled = (simple_flag == 1);
      continue;
    }

    std::string u32_value;
    if (ConsumeValue(&i, argc, argv, arg, "--simple-max-stubs", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->simple_max_stubs = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --simple-max-stubs: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--simple-progress-every", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->simple_progress_every = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --simple-progress-every: " + u32_value;
        return false;
      }
      if (options->simple_progress_every == 0)
        options->simple_progress_every = 5000;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--simple-max-explore-nodes", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->simple_max_explore_nodes = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --simple-max-explore-nodes: " + u32_value;
        return false;
      }
      continue;
    }

    // ---- Pathfinder options ----
    std::string pf_value;
    if (ConsumeValue(&i, argc, argv, arg, "--pathfinder", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pathfinder: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pathfinder: " + pf_value;
        return false;
      }
      options->pathfinder_enabled = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-max-iters", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_max_iters = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-max-iters: " + u32_value;
        return false;
      }
      if (options->pf_max_iters == 0)
      {
        if (error)
          *error = "Invalid value for --pf-max-iters: " + u32_value;
        return false;
      }
      continue;
    }

    std::string pf_double;
    if (ConsumeValue(&i, argc, argv, arg, "--pf-pres-fac", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      if (parse_state)
        parse_state->pf_pres_fac_seen = true;
      try
      {
        double value = std::stod(pf_double);
        if (!parse_state || !parse_state->pf_initial_pres_fac_seen)
        {
          options->pf_initial_pres_fac = value;
        }
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-pres-fac: " + pf_double;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-initial-pres-fac", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      if (parse_state)
        parse_state->pf_initial_pres_fac_seen = true;
      try
      {
        options->pf_initial_pres_fac = std::stod(pf_double);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-initial-pres-fac: " + pf_double;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-pres-mult", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_pres_mult = std::stod(pf_double);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-pres-mult: " + pf_double;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-max-pres-fac", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_max_pres_fac = std::stod(pf_double);
        options->pf_max_pres_fac_set = true;
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-max-pres-fac: " + pf_double;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-hist-fac", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_hist_fac = std::stod(pf_double);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-hist-fac: " + pf_double;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-max-explore-nodes", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_max_explore_nodes = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-max-explore-nodes: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-progress-every", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_progress_every = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-progress-every: " + u32_value;
        return false;
      }
      if (options->pf_progress_every == 0)
        options->pf_progress_every = 5000;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-seed", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_seed = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-seed: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-debug-first-fail", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-debug-first-fail: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-debug-first-fail: " + pf_value;
        return false;
      }
      options->pf_debug_first_fail = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-filter-inaccessible", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-filter-inaccessible: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-filter-inaccessible: " + pf_value;
        return false;
      }
      options->pf_filter_inaccessible = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-filter-tile-types", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-filter-tile-types: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-filter-tile-types: " + pf_value;
        return false;
      }
      options->pf_filter_tile_types = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-allow-intf-tiles", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-allow-intf-tiles: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-allow-intf-tiles: " + pf_value;
        return false;
      }
      options->pf_allow_intf_tiles = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-use-uturn-nodes", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-use-uturn-nodes: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-use-uturn-nodes: " + pf_value;
        return false;
      }
      options->pf_use_uturn_nodes = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-allow-special-wires", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-allow-special-wires: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-allow-special-wires: " + pf_value;
        return false;
      }
      options->pf_allow_special_wires = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-allow-pseudo-pips", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-allow-pseudo-pips: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-allow-pseudo-pips: " + pf_value;
        return false;
      }
      options->pf_allow_pseudo_pips = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-fix-bounding-box", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-fix-bounding-box: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-fix-bounding-box: " + pf_value;
        return false;
      }
      options->pf_fix_bounding_box = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-lazy-graph", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-lazy-graph: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-lazy-graph: " + pf_value;
        return false;
      }
      options->pf_lazy_graph = (pf_flag == 1);
      continue;
    }

    // --- DBB CLI args ---
    if (ConsumeValue(&i, argc, argv, arg, "--pf-dbb-enabled", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-dbb-enabled: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-dbb-enabled: " + pf_value;
        return false;
      }
      options->pf_dbb_enabled = (pf_flag == 1);
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-dbb-margin-x", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_dbb_margin_x = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-dbb-margin-x: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-dbb-margin-y", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_dbb_margin_y = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-dbb-margin-y: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-dbb-relax-per-iter", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_dbb_relax_per_iter = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-dbb-relax-per-iter: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-dbb-max-active-iter", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_dbb_max_active_iter = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-dbb-max-active-iter: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-dbb-fanout-limit", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_dbb_fanout_limit = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-dbb-fanout-limit: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-astar-fac", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_astar_fac = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-astar-fac: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-astar-fac-decay", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_astar_fac_decay = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-astar-fac-decay: " + u32_value;
        return false;
      }
      continue;
    }

    // --- GV (GlobalVision Steiner Potential Field) CLI args ---
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-enabled", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-enabled: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-gv-enabled: " + pf_value;
        return false;
      }
      options->pf_gv_enabled = (pf_flag == 1);
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-sigma", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_sigma = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-sigma: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-edge-weight", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_edge_weight = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-edge-weight: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-pred-weight", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_pred_weight = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-pred-weight: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-min-discount", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_min_discount = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-min-discount: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-max-sinks", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_max_sinks = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-max-sinks: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-min-sinks", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_min_sinks = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-min-sinks: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-max-active-iter", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_max_active_iter = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-max-active-iter: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-field-iter-decay", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_field_iter_decay = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-field-iter-decay: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-cong-penalty", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_cong_penalty = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-cong-penalty: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-fanout-limit", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_fanout_limit = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-fanout-limit: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-build-budget", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_build_budget = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-build-budget: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-rollback-iter", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_rollback_iter = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-rollback-iter: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-rollback-tol", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_rollback_tol = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-rollback-tol: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-probe-threshold", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_probe_threshold = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-probe-threshold: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-bail-ratio", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_bail_ratio = std::stod(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-bail-ratio: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-tail-stall-threshold", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_tail_stall_threshold = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-tail-stall-threshold: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-tail-stall-patience", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_tail_stall_patience = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-tail-stall-patience: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-tail-hist-decay", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_tail_hist_decay = std::stof(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-tail-hist-decay: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-tail-hist-decay-interval", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_tail_hist_decay_interval = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-tail-hist-decay-interval: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--pf-gv-skip-probe", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_gv_skip_probe = std::stoi(u32_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-gv-skip-probe: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-endpoint-fallback", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-endpoint-fallback: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-endpoint-fallback: " + pf_value;
        return false;
      }
      options->pf_endpoint_fallback = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-filter-local-access", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-filter-local-access: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-filter-local-access: " + pf_value;
        return false;
      }
      options->pf_filter_local_access = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-lut-pin-swap", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-lut-pin-swap: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-lut-pin-swap: " + pf_value;
        return false;
      }
      options->pf_lut_pin_swap = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-lut-routethru", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-lut-routethru: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-lut-routethru: " + pf_value;
        return false;
      }
      options->pf_lut_routethru = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-rw-hints",
                     &options->pf_rw_hints_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-rwgraph",
                     &options->pf_rwgraph_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-rwgraph-conns",
                     &options->pf_rwgraph_conns_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-rwgraph-mask",
                     &options->pf_rwgraph_mask_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-route-out",
                     &options->pf_route_out_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-conn-filter",
                     &options->pf_conn_filter_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-dump-conns",
                     &options->pf_dump_conns_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-dump-nodes",
                     &options->pf_dump_nodes_path, error))
    {
      if (error && !error->empty())
        return false;
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-dump-max-lines",
                     &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_dump_max_lines = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-dump-max-lines: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-sort-connections", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-sort-connections: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-sort-connections: " + pf_value;
        return false;
      }
      options->pf_sort_connections = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-use-bbox", &pf_value, error))
    {
      if (error && !error->empty())
        return false;
      int pf_flag = 0;
      try
      {
        pf_flag = std::stoi(pf_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-use-bbox: " + pf_value;
        return false;
      }
      if (pf_flag != 0 && pf_flag != 1)
      {
        if (error)
          *error = "Invalid value for --pf-use-bbox: " + pf_value;
        return false;
      }
      options->pf_use_bbox = (pf_flag == 1);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-bbox-margin", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_bbox_margin = std::stoi(u32_value);
        options->pf_bbox_margin_set = true;
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-bbox-margin: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-bbox-ext-x", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_bbox_ext_x = std::stoi(u32_value);
        options->pf_bbox_ext_x_set = true;
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-bbox-ext-x: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-bbox-ext-y", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_bbox_ext_y = std::stoi(u32_value);
        options->pf_bbox_ext_y_set = true;
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-bbox-ext-y: " + u32_value;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-bias-weight", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_bias_weight = std::stod(pf_double);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-bias-weight: " + pf_double;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-hop-penalty", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_hop_penalty = std::stod(pf_double);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-hop-penalty: " + pf_double;
        return false;
      }
      if (options->pf_hop_penalty < 0.0)
      {
        if (error)
          *error = "Invalid value for --pf-hop-penalty (must be >= 0): " + pf_double;
        return false;
      }
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--pf-wirelength-weight", &pf_double, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->pf_wirelength_weight = std::stod(pf_double);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --pf-wirelength-weight: " + pf_double;
        return false;
      }
      if (options->pf_wirelength_weight < 0.0 || options->pf_wirelength_weight > 1.0)
      {
        if (error)
          *error = "Invalid value for --pf-wirelength-weight: " + pf_double;
        return false;
      }
      continue;
    }

    // ---- Topo embedding options ----
    std::string topo_value;
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      options->topo_train = (topo_value == "1" || topo_value == "true");
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-emb", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      options->topo_emb_path = topo_value;
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-lambda", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_lambda = std::stof(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-lambda: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-threshold", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_threshold = std::stof(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-threshold: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-hard-threshold", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_hard_threshold = std::stof(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-hard-threshold: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-max-active-iter", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_max_active_iter = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-max-active-iter: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-small-design-conns", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_small_design_conns = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-small-design-conns: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-corridor-max-iter", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_corridor_max_iter = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-corridor-max-iter: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-epochs", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_train_epochs = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-train-epochs: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-lr", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_train_lr = std::stof(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-train-lr: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-bfs-hops", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      // deprecated: ignored (InfoNCE uses edge-level training)
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-max-sinks", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      // deprecated: use --topo-train-max-edges instead
      try
      {
        options->topo_train_max_edges = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-train-max-sinks: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-temperature", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_train_temperature = std::stof(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-train-temperature: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-neg", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_train_neg = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-train-neg: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-smooth", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_train_smooth = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-train-smooth: " + topo_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--topo-train-max-edges", &topo_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->topo_train_max_edges = std::stoi(topo_value);
      }
      catch (...)
      {
        if (error)
          *error = "Invalid --topo-train-max-edges: " + topo_value;
        return false;
      }
      continue;
    }

    // ---- Inject options ----
    std::string inject_value;
    if (ConsumeValue(&i, argc, argv, arg, "--inject", &inject_value, error))
    {
      if (error && !error->empty())
        return false;
      int v = 0;
      try
      {
        v = std::stoi(inject_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --inject: " + inject_value;
        return false;
      }
      options->inject_enabled = (v != 0);
      continue;
    }

    if (ConsumeValue(&i, argc, argv, arg, "--inject-net", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->inject_net = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --inject-net: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--inject-stub", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->inject_stub = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --inject-stub: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--inject-tile", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->inject_tile = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --inject-tile: " + u32_value;
        return false;
      }
      continue;
    }
    if (ConsumeValue(&i, argc, argv, arg, "--inject-pip", &u32_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->inject_pip = static_cast<std::uint32_t>(std::stoul(u32_value));
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --inject-pip: " + u32_value;
        return false;
      }
      continue;
    }
    std::string inject_steps_value;
    if (ConsumeValue(&i, argc, argv, arg, "--inject-steps", &inject_steps_value, error))
    {
      if (error && !error->empty())
        return false;
      try
      {
        options->inject_steps = std::stoi(inject_steps_value);
      }
      catch (const std::exception &)
      {
        if (error)
          *error = "Invalid value for --inject-steps: " + inject_steps_value;
        return false;
      }
      if (options->inject_steps <= 0)
      {
        if (error)
          *error = "Invalid value for --inject-steps: " + inject_steps_value;
        return false;
      }
      continue;
    }

    if (error)
      *error = "Unknown argument: " + arg;
    return false;
  }

  if (options->pf_bbox_margin_set)
  {
    if (!options->pf_bbox_ext_x_set)
    {
      options->pf_bbox_ext_x = options->pf_bbox_margin;
    }
    if (!options->pf_bbox_ext_y_set)
    {
      options->pf_bbox_ext_y = options->pf_bbox_margin;
    }
  }

  if (!*show_help && !options->topo_train &&
      (options->device_path.empty() || options->input_path.empty() || options->output_path.empty()))
  {
    if (error)
      *error = "Missing required arguments.";
    return false;
  }
  if (!*show_help && options->topo_train && options->device_path.empty())
  {
    if (error)
      *error = "Missing --device for topo training.";
    return false;
  }
  return true;
}

static bool CopyFile(const std::string &input_path,
                     const std::string &output_path,
                     std::uintmax_t *bytes_copied,
                     std::string *error)
{
  std::ifstream input(input_path, std::ios::binary);
  if (!input)
  {
    if (error)
      *error = "Failed to open input file: " + input_path;
    return false;
  }

  std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
  if (!output)
  {
    if (error)
      *error = "Failed to open output file: " + output_path;
    return false;
  }

  const std::size_t kBufferSize = 1 << 20;
  std::vector<char> buffer(kBufferSize);
  std::uintmax_t total_bytes = 0;

  while (input)
  {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    std::streamsize read_count = input.gcount();
    if (read_count > 0)
    {
      output.write(buffer.data(), read_count);
      if (!output)
      {
        if (error)
          *error = "Failed while writing output file: " + output_path;
        return false;
      }
      total_bytes += static_cast<std::uintmax_t>(read_count);
    }
  }

  if (!input.eof())
  {
    if (error)
      *error = "Failed while reading input file: " + input_path;
    return false;
  }

  if (bytes_copied)
    *bytes_copied = total_bytes;
  return true;
}

int ETRouteMain(int argc, char **argv)
{
  Options options;
  bool show_help = false;
  std::string error;
  bool config_load_ok = false;
  std::vector<std::string> config_warnings;
  std::vector<std::string> cli_warnings;

  std::string config_path;
  ScanConfigPath(argc, argv, &config_path);
  if (!config_path.empty())
  {
    options.config_path = config_path;
    ConfigLoader loader;
    std::string contents;
    std::string load_error;
    if (!ReadFileToString(config_path, &contents, &load_error))
    {
      std::cerr << "[route] WARNING config load failed: " << load_error
                << " path=" << config_path << "\n";
    }
    else if (!loader.Parse(contents, &load_error))
    {
      std::cerr << "[route] WARNING config load failed: " << load_error
                << " path=" << config_path << "\n";
    }
    else
    {
      config_load_ok = true;
      ApplyConfigToOptions(loader, &options, &config_warnings);
      std::vector<std::string> merged_warnings = loader.warnings();
      merged_warnings.insert(merged_warnings.end(),
                             config_warnings.begin(),
                             config_warnings.end());
      config_warnings.swap(merged_warnings);
    }
  }

  ParseState parse_state;
  if (!ParseArgs(argc, argv, &options, &show_help, &error, &parse_state))
  {
    if (!error.empty())
      std::cerr << "ERROR: " << error << "\n";
    PrintUsage(argv[0]);
    return 0;
  }
  if (show_help)
  {
    PrintUsage(argv[0]);
    return 0;
  }

  if (parse_state.pf_pres_fac_seen && parse_state.pf_initial_pres_fac_seen)
  {
    cli_warnings.push_back(
        "cli key '--pf-pres-fac' ignored because '--pf-initial-pres-fac' is set "
        "(explicit initial wins)");
  }

  for (const auto &warning : config_warnings)
  {
    std::cerr << "[route] WARNING " << warning << "\n";
  }
  for (const auto &warning : cli_warnings)
  {
    std::cerr << "[route] WARNING " << warning << "\n";
  }

  if (!options.pf_max_pres_fac_set)
  {
    options.pf_max_pres_fac = ComputeRwrouteMaxPresFac(options.pf_wirelength_weight);
  }

  PrintEffectiveConfig(options, options.config_path, config_load_ok);

  std::signal(SIGINT, HandleSigInt);

  if (!std::filesystem::exists(options.device_path))
  {
    std::cerr << "ERROR: Device file not found: " << options.device_path << "\n";
    return 0;
  }
  if (!options.topo_train && !std::filesystem::exists(options.input_path))
  {
    std::cerr << "ERROR: Input file not found: " << options.input_path << "\n";
    return 0;
  }

  if (!options.topo_train)
  {
    std::filesystem::path output_path(options.output_path);
    if (output_path.has_parent_path())
    {
      std::error_code ec;
      std::filesystem::create_directories(output_path.parent_path(), ec);
      if (ec)
      {
        std::cerr << "ERROR: Failed to create output directory: "
                  << output_path.parent_path().string() << "\n";
        return 0;
      }
    }

    std::cout << "ETRoute M2 no-op router\n";
    std::cout << "Device: " << options.device_path << "\n";
    std::cout << "Input:  " << options.input_path << "\n";
    std::cout << "Output: " << options.output_path << "\n";
    std::cout << "Config: " << (options.config_path.empty() ? "<none>" : options.config_path) << "\n";
    std::cout << "Threads: " << options.threads << "\n";
    std::cout << "Stats:   " << (options.stats_enabled ? "on" : "off") << "\n";
    std::cout << "Simple:  " << (options.simple_route_enabled ? "on" : "off") << "\n";
    std::cout << "PathFinder: " << (options.pathfinder_enabled ? "on" : "off") << "\n";
    std::cout << "Inject:  " << (options.inject_enabled ? "on" : "off") << "\n";
    if (options.simple_route_enabled)
    {
      std::cout << "  simple-max-stubs=" << options.simple_max_stubs
                << " simple-progress-every=" << options.simple_progress_every
                << " simple-max-explore-nodes=" << options.simple_max_explore_nodes << "\n";
    }
    if (options.pathfinder_enabled)
    {
      std::cout << "  pf-max-iters=" << options.pf_max_iters
                << " pf-initial-pres-fac=" << options.pf_initial_pres_fac
                << " pf-pres-mult=" << options.pf_pres_mult
                << " pf-max-pres-fac=" << options.pf_max_pres_fac
                << " pf-hist-fac=" << options.pf_hist_fac
                << " pf-max-explore-nodes=" << options.pf_max_explore_nodes
                << " pf-progress-every=" << options.pf_progress_every
                << " pf-seed=" << options.pf_seed
                << " pf-debug-first-fail=" << (options.pf_debug_first_fail ? 1 : 0)
                << "\n";
      std::cout << "[route] pf-sort-connections=" << (options.pf_sort_connections ? 1 : 0)
                << "\n";
      std::cout << "[route] pf-use-bbox=" << (options.pf_use_bbox ? 1 : 0)
                << " pf-bbox-margin=" << options.pf_bbox_margin
                << " pf-bbox-ext-x=" << options.pf_bbox_ext_x
                << " pf-bbox-ext-y=" << options.pf_bbox_ext_y
                << " pf-wirelength-weight=" << options.pf_wirelength_weight
                << " pf-bias-weight=" << options.pf_bias_weight
                << "\n";
      std::cout << "[route] pf-allow-pseudo-pips="
                << (options.pf_allow_pseudo_pips ? 1 : 0) << "\n";
      std::cout << "[route] pf-fix-bounding-box="
                << (options.pf_fix_bounding_box ? 1 : 0)
                << " (1=fixed/no-enlarge)\n";
      std::cout << "[route] pf-lazy-graph="
                << (options.pf_lazy_graph ? 1 : 0)
                << " (1=RWRoute-style lazy children)\n";
      std::cout << "[route] pf-dbb-enabled=" << (options.pf_dbb_enabled ? 1 : 0)
                << " pf-dbb-margin-x=" << options.pf_dbb_margin_x
                << " pf-dbb-margin-y=" << options.pf_dbb_margin_y
                << " pf-dbb-relax-per-iter=" << options.pf_dbb_relax_per_iter
                << " pf-dbb-max-active-iter=" << options.pf_dbb_max_active_iter
                << " pf-dbb-fanout-limit=" << options.pf_dbb_fanout_limit
                << "\n";
      std::cout << "[route] pf-astar-fac=" << options.pf_astar_fac
                << " pf-astar-fac-decay=" << options.pf_astar_fac_decay
                << "\n";
    }
    if (options.inject_enabled)
    {
      std::cout << "  inject-net="
                << (options.inject_net == PhysNetlist::kInvalidId ? -1 : (int)options.inject_net)
                << " inject-stub=" << options.inject_stub
                << " inject-tile="
                << (options.inject_tile == PhysNetlist::kInvalidId ? -1 : (int)options.inject_tile)
                << " inject-pip=" << options.inject_pip
                << " inject-steps=" << options.inject_steps << "\n";
    }
  } // end if (!options.topo_train)

  std::uintmax_t input_size = 0;
  std::error_code ec;
  input_size = std::filesystem::file_size(options.input_path, ec);
  if (ec)
    input_size = 0;

  auto start_time = std::chrono::steady_clock::now();

  // --------------------------------------------------------------------------
  // Inject mode: validate M4-2 write-back without Vivado/python.
  // --------------------------------------------------------------------------
  if (options.inject_enabled)
  {
    DeviceReader device_reader;
    if (!device_reader.LoadDevice(options.device_path))
    {
      std::cerr << "ERROR: device parse failed: " << device_reader.last_error() << "\n";
      return 0;
    }

    DeviceIndex device_index;
    std::string index_error;
    if (!device_index.Build(device_reader.device(), device_reader.strings(), &index_error))
    {
      std::cerr << "ERROR: index build failed: " << index_error << "\n";
      return 0;
    }

    PhysNetlist pn;
    if (!pn.Load(options.input_path))
    {
      std::cerr << "ERROR: phys load failed: " << pn.last_error() << "\n";
      return 0;
    }
    pn.SetDeviceContext(&device_reader, &device_index);

    PhysNetlist::ConnKey key;
    if (options.inject_net != PhysNetlist::kInvalidId)
    {
      key.net_index = options.inject_net;
      key.stub_index = options.inject_stub;
    }
    else
    {
      bool found = false;
      for (std::size_t i = 0; i < pn.GetSignalNetCount(); ++i)
      {
        const auto &info = pn.GetSignalNetInfo(i);
        if (info.stub_count > 0)
        {
          key.net_index = info.net_index;
          key.stub_index = 0;
          std::cout << "[route] inject picked signal net net_index=" << key.net_index
                    << " name=" << info.name
                    << " stubs=" << info.stub_count
                    << " sources=" << info.source_count << "\n";
          found = true;
          break;
        }
      }
      if (!found)
      {
        std::cerr << "ERROR: no SIGNAL net with stubs found in input phys.\n";
        return 0;
      }
    }

    PhysNetlist::StubEndpoint ep;
    if (pn.GetStubEndpoint(key, &ep))
    {
      std::cout << "[route] inject stub endpoint kind=" << static_cast<int>(ep.kind)
                << " site=" << ep.site << " bel=" << ep.bel << " pin=" << ep.pin
                << " tile=" << ep.tile << " wire0=" << ep.wire0 << " wire1=" << ep.wire1
                << " fwd=" << (ep.forward ? 1 : 0) << "\n";
    }

    auto tiles = device_reader.device().getTileList();
    auto tile_types = device_reader.device().getTileTypeList();

    auto tile_has_pips = [&](std::uint32_t t) -> bool
    {
      if (t >= tiles.size())
        return false;
      std::uint32_t tt = device_index.GetTileTypeId(t);
      if (tt == DeviceIndex::kInvalidId || tt >= tile_types.size())
        return false;
      return tile_types[tt].getPips().size() > 0;
    };

    std::uint32_t tile_id = options.inject_tile;
    if (tile_id == PhysNetlist::kInvalidId)
    {
      tile_id = PhysNetlist::kInvalidId;
      for (std::uint32_t t = 0; t < tiles.size(); ++t)
      {
        if (tile_has_pips(t))
        {
          tile_id = t;
          break;
        }
      }
      if (tile_id == PhysNetlist::kInvalidId)
      {
        std::cerr << "ERROR: failed to find a tile with pips in device.\n";
        return 0;
      }
    }
    else
    {
      if (!tile_has_pips(tile_id))
      {
        std::cerr << "ERROR: inject-tile invalid or has 0 pips: tile_id=" << tile_id << "\n";
        return 0;
      }
    }

    std::uint32_t tile_type_id = device_index.GetTileTypeId(tile_id);
    auto pips = tile_types[tile_type_id].getPips();
    if (pips.size() == 0)
    {
      std::cerr << "ERROR: chosen tile_type has 0 pips (unexpected).\n";
      return 0;
    }

    std::vector<PhysNetlist::PipStep> steps;
    steps.reserve(static_cast<std::size_t>(options.inject_steps));
    for (int i = 0; i < options.inject_steps; ++i)
    {
      PhysNetlist::PipStep s;
      s.tile_id = tile_id;
      s.pip_id = (options.inject_pip + static_cast<std::uint32_t>(i)) %
                 static_cast<std::uint32_t>(pips.size());
      s.wire0_local_id = PhysNetlist::kInvalidId;
      s.wire1_local_id = PhysNetlist::kInvalidId;
      s.forward = true;
      steps.push_back(s);
    }

    std::cout << "[route] inject key=(net=" << key.net_index
              << ",stub=" << key.stub_index
              << ") steps=" << steps.size()
              << " tile_id=" << tile_id
              << " tile_type_id=" << tile_type_id
              << " base_pip=" << (options.inject_pip % static_cast<std::uint32_t>(pips.size()))
              << "\n";

    pn.DebugDumpConnRoute(key, 20);
    if (!pn.SetStubRoutePips(key, steps))
    {
      std::cerr << "ERROR: SetStubRoutePips failed: " << pn.last_error() << "\n";
      return 0;
    }
    pn.DebugDumpConnRoute(key, 50);

    if (!pn.Write(options.output_path))
    {
      std::cerr << "ERROR: phys write failed\n";
      return 0;
    }

    PhysNetlist pn2;
    if (!pn2.Load(options.output_path))
    {
      std::cerr << "ERROR: reload written phys failed: " << pn2.last_error() << "\n";
      return 0;
    }
    pn2.DebugDumpConnRoute(key, 50);

    std::cout << "[route] inject done\n";
    return 0;
  }

  // --------------------------------------------------------------------------
  // Topo embedding training mode
  // --------------------------------------------------------------------------
  if (options.topo_train)
  {
    auto train_start = std::chrono::steady_clock::now();
    std::cout << "[topo] Training mode: building role graph and training embeddings\n";

    // Load device
    DeviceReader device_reader;
    if (!device_reader.LoadDevice(options.device_path))
    {
      std::cerr << "[topo] ERROR: device load failed: " << device_reader.last_error() << "\n";
      return 1;
    }
    std::cout << "[topo] device loaded: tiles=" << device_reader.tile_count()
              << " tile_types=" << device_reader.tile_type_count()
              << " nodes=" << device_reader.node_count()
              << " wires=" << device_reader.wire_count() << "\n";

    DeviceIndex device_index;
    std::string index_error;
    if (!device_index.Build(device_reader.device(), device_reader.strings(), &index_error))
    {
      std::cerr << "[topo] ERROR: index build failed: " << index_error << "\n";
      return 1;
    }

    RouteGraph route_graph;
    if (!route_graph.Build(device_reader, device_index, false))
    {
      std::cerr << "[topo] ERROR: route graph build failed\n";
      return 1;
    }

    RwRouteNodeGraph rw_graph(device_reader, device_index, route_graph);
    std::uint32_t num_nodes = static_cast<std::uint32_t>(device_reader.node_count());

    // Build role graph
    TopoTrainer trainer;
    trainer.BuildRoleGraph(device_reader, device_index, route_graph, rw_graph, num_nodes);

    // Train
    TopoTrainer::TrainConfig train_config;
    train_config.epochs = options.topo_train_epochs;
    train_config.lr = options.topo_train_lr;
    train_config.temperature = options.topo_train_temperature;
    train_config.neg_per_edge = options.topo_train_neg;
    train_config.mp_smooth = options.topo_train_smooth;
    train_config.max_train_edges = options.topo_train_max_edges;
    trainer.Train(train_config);

    // Export
    // Default output path: alongside the executable
    std::string emb_path = options.topo_emb_path;
    if (emb_path.empty())
    {
      // Use device name to create embedding file path
      std::filesystem::path dev_path(options.device_path);
      std::string stem = dev_path.stem().string();
      emb_path = stem + ".topo_emb";
    }
    std::string export_error;
    if (!trainer.ExportEmbeddings(emb_path, device_index, num_nodes, &export_error))
    {
      std::cerr << "[topo] ERROR: export failed: " << export_error << "\n";
      return 1;
    }

    auto train_end = std::chrono::steady_clock::now();
    std::chrono::duration<double> train_elapsed = train_end - train_start;
    std::cout << "[topo] Training complete in " << train_elapsed.count() << " sec\n";
    std::cout << "[topo] Embedding file: " << emb_path << "\n";
    return 0;
  }

  // --------------------------------------------------------------------------
  // Pathfinder mode (M4-4)
  // --------------------------------------------------------------------------
  if (options.pathfinder_enabled)
  {
    auto route_start = std::chrono::steady_clock::now();

    if (options.pf_rwgraph_path.empty())
    {
      std::cerr << "[route] ERROR: --pf-rwgraph is required\n";
      return 1;
    }
    if (options.pf_rwgraph_conns_path.empty())
    {
      std::cerr << "[route] ERROR: --pf-rwgraph-conns is required\n";
      return 1;
    }
    if (options.pf_route_out_path.empty())
    {
      std::cerr << "[route] ERROR: --pf-route-out is required\n";
      return 1;
    }
    if (!options.pf_rwgraph_mask_path.empty())
    {
      std::cerr << "[route] ERROR: --pf-rwgraph-mask is disabled; graph must be immutable\n";
      return 1;
    }

    // v3 topo format embeds tile map in the file — no DeviceIndex needed at runtime.

    RouteEnginePathfinder pathfinder;
    PathfinderConfig pf_config;
    pf_config.max_iters = options.pf_max_iters;
    pf_config.initial_pres_fac = options.pf_initial_pres_fac;
    pf_config.pres_mult = options.pf_pres_mult;
    pf_config.max_pres_fac = options.pf_max_pres_fac;
    pf_config.hist_fac = options.pf_hist_fac;
    if (options.pf_max_explore_nodes != 0)
    {
      pf_config.max_explore_nodes = options.pf_max_explore_nodes;
    }
    pf_config.progress_every = options.pf_progress_every;
    pf_config.seed = options.pf_seed;
    pf_config.sort_connections = options.pf_sort_connections;
    pf_config.use_bbox = options.pf_use_bbox;
    pf_config.bbox_margin = options.pf_bbox_margin;
    pf_config.bbox_ext_x = options.pf_bbox_ext_x;
    pf_config.bbox_ext_y = options.pf_bbox_ext_y;
    pf_config.bias_weight = options.pf_bias_weight;
    pf_config.wirelength_weight = options.pf_wirelength_weight;
    pf_config.hop_penalty = options.pf_hop_penalty;
    pf_config.debug_first_fail = options.pf_debug_first_fail;
    pf_config.filter_inaccessible = options.pf_filter_inaccessible;
    pf_config.filter_tile_types = options.pf_filter_tile_types;
    pf_config.allow_intf_tiles = options.pf_allow_intf_tiles;
    pf_config.use_uturn_nodes = options.pf_use_uturn_nodes;
    pf_config.allow_special_wires = options.pf_allow_special_wires;
    pf_config.fix_bounding_box = options.pf_fix_bounding_box;
    pf_config.lazy_graph = options.pf_lazy_graph;
    pf_config.dbb_enabled = options.pf_dbb_enabled;
    pf_config.dbb_margin_x = options.pf_dbb_margin_x;
    pf_config.dbb_margin_y = options.pf_dbb_margin_y;
    pf_config.dbb_relax_per_iter = options.pf_dbb_relax_per_iter;
    pf_config.dbb_max_active_iter = options.pf_dbb_max_active_iter;
    pf_config.dbb_fanout_limit = options.pf_dbb_fanout_limit;
    pf_config.astar_fac = options.pf_astar_fac;
    pf_config.astar_fac_decay = options.pf_astar_fac_decay;
    pf_config.gv_enabled = options.pf_gv_enabled;
    pf_config.gv_sigma = static_cast<float>(options.pf_gv_sigma);
    pf_config.gv_edge_weight = static_cast<float>(options.pf_gv_edge_weight);
    pf_config.gv_pred_weight = static_cast<float>(options.pf_gv_pred_weight);
    pf_config.gv_min_discount = static_cast<float>(options.pf_gv_min_discount);
    pf_config.gv_max_sinks = options.pf_gv_max_sinks;
    pf_config.gv_min_sinks = options.pf_gv_min_sinks;
    pf_config.gv_max_active_iter = options.pf_gv_max_active_iter;
    pf_config.gv_field_iter_decay = static_cast<float>(options.pf_gv_field_iter_decay);
    pf_config.gv_cong_penalty = static_cast<float>(options.pf_gv_cong_penalty);
    pf_config.gv_fanout_limit = options.pf_gv_fanout_limit;
    pf_config.gv_build_budget = options.pf_gv_build_budget;
    pf_config.gv_rollback_iter = options.pf_gv_rollback_iter;
    pf_config.gv_rollback_tol = options.pf_gv_rollback_tol;
    pf_config.gv_probe_threshold = static_cast<float>(options.pf_gv_probe_threshold);
    pf_config.gv_bail_ratio = static_cast<float>(options.pf_gv_bail_ratio);
    pf_config.tail_stall_threshold = options.pf_tail_stall_threshold;
    pf_config.tail_stall_patience = options.pf_tail_stall_patience;
    pf_config.tail_hist_decay = options.pf_tail_hist_decay;
    pf_config.tail_hist_decay_interval = options.pf_tail_hist_decay_interval;
    pf_config.gv_skip_probe = (options.pf_gv_skip_probe != 0);
    pf_config.endpoint_fallback = options.pf_endpoint_fallback;
    pf_config.filter_local_access = options.pf_filter_local_access;
    pf_config.lut_pin_swap = options.pf_lut_pin_swap;
    pf_config.lut_routethru = options.pf_lut_routethru;
    pf_config.rw_hints_path = options.pf_rw_hints_path;
    pf_config.rwgraph_path = options.pf_rwgraph_path;
    pf_config.rwgraph_conns_path = options.pf_rwgraph_conns_path;
    pf_config.rwgraph_mask_path = options.pf_rwgraph_mask_path;
    pf_config.route_out_path = options.pf_route_out_path;
    pf_config.conn_filter_path = options.pf_conn_filter_path;
    pf_config.dump_conns_path = options.pf_dump_conns_path;
    pf_config.dump_nodes_path = options.pf_dump_nodes_path;
    pf_config.dump_max_lines = options.pf_dump_max_lines;
    // Topo embedding config
    pf_config.topo_emb_path = options.topo_emb_path;
    pf_config.topo_lambda = options.topo_lambda;
    pf_config.topo_threshold = options.topo_threshold;
    pf_config.topo_hard_threshold = options.topo_hard_threshold;
    pf_config.topo_max_active_iter = options.topo_max_active_iter;
    pf_config.topo_small_design_conns = options.topo_small_design_conns;
    pf_config.topo_corridor_max_iter = options.topo_corridor_max_iter;
    // v3: no DeviceIndex needed (tile map embedded in file)
    pf_config.topo_device_index = nullptr;
    pathfinder.SetConfig(pf_config);
    pathfinder.SetStopFlag(&g_stop_requested);
    std::string rwgraph_error;
    if (!pathfinder.LoadRwGraph(options.pf_rwgraph_path, &rwgraph_error))
    {
      std::cerr << "[route] ERROR: rwgraph load failed: " << rwgraph_error
                << " path=" << options.pf_rwgraph_path << "\n";
      return 1;
    }

    PathfinderStats pf_stats;
    if (!pathfinder.RouteAllNets(&pf_stats))
    {
      std::cerr << "[route] ERROR: pathfinder failed to complete\n";
      return 1;
    }

    if (!options.input_path.empty() && !options.output_path.empty())
    {
      std::uintmax_t bytes_copied = 0;
      if (!CopyFile(options.input_path, options.output_path, &bytes_copied, &error))
      {
        std::cerr << "ERROR: " << error << "\n";
        return 0;
      }
      std::cout << "[route] pf note: copied input to output (route_out is primary output)\n";
    }

    auto route_end = std::chrono::steady_clock::now();
    std::chrono::duration<double> route_elapsed = route_end - route_start;
    std::cout << "[route] pf runtime sec=" << route_elapsed.count() << "\n";

    if (options.stats_enabled)
    {
      std::uint64_t total_wirelength = 0;
      std::uint64_t total_nodes = 0;
      std::uint64_t total_nets = 0;
      if (pathfinder.ComputeTotalWirelength(&total_wirelength,
                                            &total_nodes,
                                            &total_nets))
      {
        std::cout << "[route] Total wirelength: " << total_wirelength
                  << " total_nodes=" << total_nodes
                  << " total_nets=" << total_nets << "\n";
      }
      else
      {
        std::cout << "[route] WARNING total wirelength unavailable\n";
      }

      // Critical path wirelength approximation: max net WL and max connection WL
      std::uint64_t max_net_wl = 0;
      std::uint64_t max_conn_wl = 0;
      std::string max_net_name, max_conn_net_name;
      if (pathfinder.ComputeNetWirelengths(&max_net_wl, &max_conn_wl,
                                           &max_net_name, &max_conn_net_name))
      {
        std::cout << "[route] Critical path wirelength (approx): max_net=" << max_net_wl
                  << " max_conn=" << max_conn_wl << "\n";
      }
    }

    return 0;
  }

  // --------------------------------------------------------------------------
  // Simple route mode (M4-3)
  // --------------------------------------------------------------------------
  if (options.simple_route_enabled)
  {
    auto route_start = std::chrono::steady_clock::now();

    DeviceReader device_reader;
    if (!device_reader.LoadDevice(options.device_path))
    {
      std::cerr << "[route] WARNING: device parse failed: " << device_reader.last_error() << "\n";
    }

    DeviceIndex device_index;
    std::string index_error;
    bool index_ok =
        device_reader.loaded() &&
        device_index.Build(device_reader.device(), device_reader.strings(), &index_error);
    if (!index_ok)
    {
      std::cerr << "[index] WARNING: index build failed: " << index_error << "\n";
    }

    RouteGraph route_graph;
    bool graph_ok = index_ok && route_graph.Build(device_reader, device_index, true);
    if (!graph_ok)
    {
      std::cerr << "[route] WARNING: graph build failed\n";
    }

    PhysNetlist pn;
    pn.SetDeviceContext(&device_reader, &device_index);
    if (!graph_ok || !pn.Load(options.input_path))
    {
      std::cerr << "[route] WARNING: phys load failed; fallback to no-op copy\n";
      std::uintmax_t bytes_copied = 0;
      if (!CopyFile(options.input_path, options.output_path, &bytes_copied, &error))
      {
        std::cerr << "ERROR: " << error << "\n";
        return 0;
      }
      return 0;
    }

    RouteEngineSimple engine(device_reader, device_index, route_graph, pn);
    SimpleRouteConfig config;
    if (options.simple_max_explore_nodes != 0)
    {
      config.max_explore_nodes = options.simple_max_explore_nodes;
    }
    engine.SetConfig(config);

    struct FailLog
    {
      std::string net_name;
      PhysNetlist::ConnKey key;
      FailReason reason;
      std::uint32_t expansions;
    };

    std::vector<FailLog> fail_logs;
    std::uint32_t routed = 0;
    std::uint32_t failed = 0;
    std::uint32_t stubs_done = 0;
    const std::size_t kMaxFailLogs = 8;

    bool stop_all = false;

    for (std::size_t i = 0; i < pn.GetSignalNetCount(); ++i)
    {
      if (stop_all)
        break;
      if (g_stop_requested.load(std::memory_order_relaxed))
      {
        std::cout << "[route] simple stop requested; breaking and writing output\n";
        break;
      }

      const auto &info = pn.GetSignalNetInfo(i);
      if (info.stub_count == 0 || info.source_count == 0)
        continue;

      std::uint32_t source_node = DeviceIndex::kInvalidId;
      if (!engine.ResolveSourceNodeId(info.net_index, 0, &source_node))
      {
        for (std::uint32_t stub_idx = 0; stub_idx < info.stub_count; ++stub_idx)
        {
          ++failed;
          ++stubs_done;
          if (fail_logs.size() < kMaxFailLogs)
          {
            fail_logs.push_back({info.name,
                                 PhysNetlist::ConnKey{info.net_index, stub_idx},
                                 FailReason::NO_ENDPOINT,
                                 0});
          }
          if (options.simple_max_stubs != 0 && stubs_done >= options.simple_max_stubs)
          {
            stop_all = true;
            break;
          }
        }
        continue;
      }

      for (std::uint32_t stub_idx = 0; stub_idx < info.stub_count; ++stub_idx)
      {
        if (g_stop_requested.load(std::memory_order_relaxed))
        {
          std::cout << "[route] simple stop requested; breaking and writing output\n";
          stop_all = true;
          break;
        }
        if (options.simple_max_stubs != 0 && stubs_done >= options.simple_max_stubs)
        {
          std::cout << "[route] simple reached --simple-max-stubs=" << options.simple_max_stubs
                    << "; breaking and writing output\n";
          stop_all = true;
          break;
        }

        PhysNetlist::ConnKey key{info.net_index, stub_idx};

        std::uint32_t target_node = DeviceIndex::kInvalidId;
        if (!engine.ResolveStubTargetNodeId(key, &target_node))
        {
          ++failed;
          ++stubs_done;
          if (fail_logs.size() < kMaxFailLogs)
          {
            fail_logs.push_back({info.name, key, FailReason::NO_ENDPOINT, 0});
          }
          continue;
        }

        std::vector<PhysNetlist::PipStep> steps;
        steps.reserve(512);
        FailReason reason = FailReason::INTERNAL;
        SimpleRouteStats stats;

        if (engine.RouteOneStub(source_node, target_node, steps, &reason, &stats))
        {
          if (pn.SetStubRoutePips(key, steps))
          {
            ++routed;
          }
          else
          {
            ++failed;
            if (fail_logs.size() < kMaxFailLogs)
            {
              fail_logs.push_back({info.name, key, FailReason::INTERNAL, stats.expansions});
            }
          }
        }
        else
        {
          ++failed;
          if (fail_logs.size() < kMaxFailLogs)
          {
            fail_logs.push_back({info.name, key, reason, stats.expansions});
          }
        }

        ++stubs_done;

        if (options.simple_progress_every != 0 &&
            (stubs_done % options.simple_progress_every) == 0)
        {
          auto now = std::chrono::steady_clock::now();
          std::chrono::duration<double> sec = now - route_start;
          std::cout << "[route] simple progress stubs_done=" << stubs_done
                    << " routed=" << routed
                    << " failed=" << failed
                    << " sec=" << sec.count() << "\n";
        }
      }
    }

    // Always attempt to write output when simple-route is enabled.
    if (!pn.Write(options.output_path))
    {
      std::cerr << "[route] WARNING: phys write failed; fallback to no-op copy\n";
      std::uintmax_t bytes_copied = 0;
      if (!CopyFile(options.input_path, options.output_path, &bytes_copied, &error))
      {
        std::cerr << "ERROR: " << error << "\n";
        return 0;
      }
    }

    auto route_end = std::chrono::steady_clock::now();
    std::chrono::duration<double> route_elapsed = route_end - route_start;

    std::cout << "[route] simple routed=" << routed
              << " failed=" << failed
              << " sec=" << route_elapsed.count() << "\n";

    auto reason_to_string = [](FailReason r) -> const char *
    {
      switch (r)
      {
      case FailReason::NO_ENDPOINT:
        return "NO_ENDPOINT";
      case FailReason::NO_PATH:
        return "NO_PATH";
      case FailReason::OVER_BUDGET:
        return "OVER_BUDGET";
      case FailReason::INTERNAL:
      default:
        return "INTERNAL";
      }
    };

    for (const auto &log : fail_logs)
    {
      std::cout << "[route] simple fail net=" << log.net_name
                << " key=(net=" << log.key.net_index
                << ",stub=" << log.key.stub_index
                << ") reason=" << reason_to_string(log.reason)
                << " expansions=" << log.expansions << "\n";
    }

    return 0;
  }

  // --------------------------------------------------------------------------
  // Stats path (unchanged behavior)
  // --------------------------------------------------------------------------
  if (options.stats_enabled)
  {
    PhysNetlist pn;
    bool phys_ok = pn.Load(options.input_path);
    if (!phys_ok)
    {
      std::cerr << "[route] WARNING: phys load failed for " << options.input_path << "\n";
    }
    pn.Write("/tmp/pnwrite_test.phys");

    DeviceReader device_reader;
    if (device_reader.LoadDevice(options.device_path))
    {
      std::cout << "[device] tile_types: " << device_reader.tile_type_count() << "\n";
      std::cout << "[device] tiles: " << device_reader.tile_count() << "\n";
      std::cout << "[device] wire_types: " << device_reader.wire_type_count() << "\n";
      std::cout << "[device] wires: " << device_reader.wire_count() << "\n";
      std::cout << "[device] nodes: " << device_reader.node_count() << "\n";
      std::cout << "[device] pips (sum tileType.pips): " << device_reader.pip_count() << "\n";

      DeviceIndex device_index;
      std::string index_error;
      if (device_index.Build(device_reader.device(), device_reader.strings(), &index_error))
      {
        device_index.LogSampledNodes(5);
        RouteGraph route_graph;
        if (!route_graph.Build(device_reader, device_index, true))
        {
          std::cerr << "[route] WARNING: graph build failed\n";
        }
      }
      else
      {
        std::cerr << "[index] WARNING: index build failed: " << index_error << "\n";
      }
    }
    else
    {
      std::cerr << "[device] WARNING: device parse failed: " << device_reader.last_error()
                << "\n";
    }

    int stats_exit = 0;
    std::string stats_command;
    std::string stats_error;
    if (!RunStats(options.device_path,
                  options.input_path,
                  5,
                  argv[0],
                  &stats_exit,
                  &stats_command,
                  &stats_error))
    {
      std::cerr << "WARNING: stats failed (exit=" << stats_exit
                << ") cmd=" << stats_command;
      if (!stats_error.empty())
      {
        std::cerr << " error=" << stats_error;
      }
      std::cerr << "\n";
    }
  }

  // --------------------------------------------------------------------------
  // Default M2 behavior: no-op copy
  // --------------------------------------------------------------------------
  std::uintmax_t bytes_copied = 0;
  if (!CopyFile(options.input_path, options.output_path, &bytes_copied, &error))
  {
    std::cerr << "ERROR: " << error << "\n";
    return 0;
  }

  auto end_time = std::chrono::steady_clock::now();

  std::uintmax_t output_size = std::filesystem::file_size(options.output_path, ec);
  if (ec)
    output_size = 0;

  std::chrono::duration<double> elapsed = end_time - start_time;

  std::cout << "Input bytes:  " << input_size << "\n";
  std::cout << "Output bytes: " << output_size << "\n";
  std::cout << "Copied bytes: " << bytes_copied << "\n";
  std::cout << "Elapsed sec:  " << elapsed.count() << "\n";

  return 0;
}

#ifndef ETROUTE_LIBRARY
int main(int argc, char **argv)
{
  return ETRouteMain(argc, argv);
}
#endif
