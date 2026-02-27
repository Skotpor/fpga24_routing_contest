#include "phys_netlist.h"

#include <capnp/orphan.h>
#include <functional>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <limits>
#include <cstdlib>
#include <sstream>
#include <exception>
#include <utility>
#include <unordered_set>
#include <vector>

#include <zlib.h>
#include <kj/debug.h>

namespace
{

  bool ReadGzipFile(const std::string &path, std::string *out, std::string *error)
  {
    if (out == nullptr)
    {
      if (error)
      {
        *error = "Output buffer is null.";
      }
      return false;
    }
    out->clear();
    gzFile file = gzopen(path.c_str(), "rb");
    if (!file)
    {
      if (error)
      {
        *error = "Failed to open gzip file: " + path;
      }
      return false;
    }

    const std::size_t kBufferSize = 1 << 20;
    std::vector<char> buffer(kBufferSize);
    while (true)
    {
      int bytes_read = gzread(file, buffer.data(), static_cast<unsigned int>(kBufferSize));
      if (bytes_read > 0)
      {
        out->append(buffer.data(), static_cast<std::size_t>(bytes_read));
        continue;
      }
      if (bytes_read == 0)
      {
        break;
      }
      int errnum = 0;
      const char *err = gzerror(file, &errnum);
      if (error)
      {
        *error = std::string("Gzip read failed: ") + (err ? err : "unknown error");
      }
      gzclose(file);
      return false;
    }

    gzclose(file);
    return true;
  }

  bool WriteGzipFile(const std::string &path,
                     const kj::ArrayPtr<const kj::byte> &bytes,
                     std::string *error)
  {
    gzFile file = gzopen(path.c_str(), "wb");
    if (!file)
    {
      if (error)
      {
        *error = "Failed to open gzip file for write: " + path;
      }
      return false;
    }

    std::size_t offset = 0;
    while (offset < bytes.size())
    {
      std::size_t remaining = bytes.size() - offset;
      unsigned int chunk =
          remaining > std::numeric_limits<unsigned int>::max()
              ? std::numeric_limits<unsigned int>::max()
              : static_cast<unsigned int>(remaining);
      int written = gzwrite(file, bytes.begin() + offset, chunk);
      if (written <= 0)
      {
        int errnum = 0;
        const char *err = gzerror(file, &errnum);
        if (error)
        {
          *error = std::string("Gzip write failed: ") + (err ? err : "unknown error");
        }
        gzclose(file);
        return false;
      }
      offset += static_cast<std::size_t>(written);
    }

    gzclose(file);
    return true;
  }

  using RouteBranch = PhysicalNetlist::PhysNetlist::RouteBranch;
  using RouteSegment = RouteBranch::RouteSegment;
  using Which = RouteSegment::Which;

  static void FillEndpointFromSegment(const RouteSegment::Reader &seg,
                                      PhysNetlist::StubEndpoint *out)
  {
    *out = PhysNetlist::StubEndpoint();
    switch (seg.which())
    {
    case Which::SITE_PIN:
    {
      auto s = seg.getSitePin();
      out->kind = PhysNetlist::StubEndpoint::Kind::SitePin;
      out->site = s.getSite();
      out->pin = s.getPin();
      break;
    }
    case Which::PIP:
    {
      auto p = seg.getPip();
      out->kind = PhysNetlist::StubEndpoint::Kind::Pip;
      out->tile = p.getTile();
      out->wire0 = p.getWire0();
      out->wire1 = p.getWire1();
      out->forward = p.getForward();
      out->is_fixed = p.getIsFixed();
      break;
    }
    case Which::BEL_PIN:
    {
      auto b = seg.getBelPin();
      out->kind = PhysNetlist::StubEndpoint::Kind::BelPin;
      out->site = b.getSite();
      out->bel = b.getBel();
      out->pin = b.getPin();
      break;
    }
    default:
      out->kind = PhysNetlist::StubEndpoint::Kind::Unknown;
      break;
    }
  }

  static void CollectEndpointCandidates(RouteBranch::Reader root,
                                        std::vector<PhysNetlist::StubEndpoint> *out)
  {
    if (out == nullptr)
    {
      return;
    }
    bool have_site = false;
    bool have_pip = false;
    bool have_bel = false;
    PhysNetlist::StubEndpoint site_candidate;
    PhysNetlist::StubEndpoint pip_candidate;
    PhysNetlist::StubEndpoint bel_candidate;

    std::function<void(RouteBranch::Reader)> dfs = [&](RouteBranch::Reader b)
    {
      if (have_site && have_pip && have_bel)
      {
        return;
      }
      auto seg = b.getRouteSegment();
      if (!have_site && seg.which() == Which::SITE_PIN)
      {
        FillEndpointFromSegment(seg, &site_candidate);
        have_site = true;
      }
      if (!have_pip && seg.which() == Which::PIP)
      {
        FillEndpointFromSegment(seg, &pip_candidate);
        have_pip = true;
      }
      if (!have_bel && seg.which() == Which::BEL_PIN)
      {
        FillEndpointFromSegment(seg, &bel_candidate);
        have_bel = true;
      }

      auto br = b.getBranches();
      for (auto child : br)
      {
        dfs(child);
        if (have_site && have_pip && have_bel)
        {
          return;
        }
      }
    };

    dfs(root);

    out->clear();
    if (have_site)
    {
      out->push_back(site_candidate);
    }
    if (have_pip)
    {
      out->push_back(pip_candidate);
    }
    if (have_bel)
    {
      out->push_back(bel_candidate);
    }
  }

  static void CollectSitePinEndpoints(RouteBranch::Reader root,
                                      std::vector<PhysNetlist::StubEndpoint> *out)
  {
    if (out == nullptr)
    {
      return;
    }
    out->clear();
    std::unordered_set<std::uint64_t> seen;
    std::function<void(RouteBranch::Reader)> dfs = [&](RouteBranch::Reader b)
    {
      auto seg = b.getRouteSegment();
      if (seg.which() == Which::SITE_PIN)
      {
        PhysNetlist::StubEndpoint ep;
        FillEndpointFromSegment(seg, &ep);
        std::uint64_t key = (static_cast<std::uint64_t>(ep.site) << 32) |
                            static_cast<std::uint64_t>(ep.pin);
        if (seen.insert(key).second)
        {
          out->push_back(ep);
        }
      }
      auto br = b.getBranches();
      for (auto child : br)
      {
        dfs(child);
      }
    };
    dfs(root);
  }

  // 优先找 SITE_PIN，其次 PIP，最后 BEL_PIN（保持确定性：按 branches 顺序 DFS）
  static bool FindPreferredEndpoint(RouteBranch::Reader root,
                                    PhysNetlist::StubEndpoint *out)
  {
    if (out == nullptr)
    {
      return false;
    }
    std::vector<PhysNetlist::StubEndpoint> candidates;
    CollectEndpointCandidates(root, &candidates);
    if (candidates.empty())
    {
      *out = PhysNetlist::StubEndpoint();
      return false;
    }
    *out = candidates.front();
    return true;
  }

  static bool BranchHasRoutedPip(RouteBranch::Reader root)
  {
    bool found = false;
    std::function<void(RouteBranch::Reader)> dfs = [&](RouteBranch::Reader node)
    {
      if (found)
      {
        return;
      }
      auto seg = node.getRouteSegment();
      if (seg.which() == Which::PIP)
      {
        found = true;
        return;
      }
      auto branches = node.getBranches();
      for (auto child : branches)
      {
        dfs(child);
        if (found)
        {
          return;
        }
      }
    };
    dfs(root);
    return found;
  }

  bool PhysDebugEnabled()
  {
    static int enabled = []()
    {
      const char *v = std::getenv("ETROUTE_PHYS_DEBUG");
      return (v != nullptr && std::strcmp(v, "0") != 0 && std::strcmp(v, "false") != 0) ? 1 : 0;
    }();
    return enabled != 0;
  }

  bool PhysRoundTripEnabled()
  {
    static int enabled = []()
    {
      const char *v = std::getenv("ETROUTE_PHYS_DEBUG_ROUNDTRIP");
      return (v != nullptr && std::strcmp(v, "0") != 0 && std::strcmp(v, "false") != 0) ? 1 : 0;
    }();
    return enabled != 0;
  }

  bool PhysJavaCompatEnabled()
  {
    static int enabled = []()
    {
      // Default ON: RapidWright in this repo uses capnproto-java runtime 0.1.13,
      // which is known to be fragile with some multi-segment layouts.
      const char *v = std::getenv("ETROUTE_PHYS_JAVA_COMPAT");
      if (v == nullptr)
      {
        return 1;
      }
      return (std::strcmp(v, "0") != 0 && std::strcmp(v, "false") != 0) ? 1 : 0;
    }();
    return enabled != 0;
  }

  const char *WireCategoryToString(DeviceResources::Device::WireCategory category)
  {
    switch (category)
    {
    case DeviceResources::Device::WireCategory::GENERAL:
      return "GENERAL";
    case DeviceResources::Device::WireCategory::SPECIAL:
      return "SPECIAL";
    case DeviceResources::Device::WireCategory::GLOBAL:
      return "GLOBAL";
    default:
      return "UNKNOWN";
    }
  }

  const char *RouteSegWhichToStr(
      PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which w)
  {
    using Which = PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which;
    switch (w)
    {
    case Which::BEL_PIN:
      return "BEL_PIN";
    case Which::SITE_PIN:
      return "SITE_PIN";
    case Which::PIP:
      return "PIP";
    case Which::SITE_P_I_P:
      return "SITE_PIP";
    default:
      return "UNKNOWN";
    }
  }

  const char *RouteSegWhichToStr(
      PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which w);

  static bool ValidateRoundTripStructureUnderDebug(
      const kj::Array<capnp::word> &words)
  {
    try
    {
      capnp::ReaderOptions options;
      options.traversalLimitInWords = std::numeric_limits<std::uint64_t>::max();
      options.nestingLimit = 1 << 16;

      capnp::FlatArrayMessageReader reader(words.asPtr(), options);
      auto root_any = reader.getRoot<capnp::AnyPointer>();
      auto nl = root_any.getAs<PhysicalNetlist::PhysNetlist>();

      auto str_list = nl.getStrList();
      auto idx_to_str = [&](std::uint32_t idx) -> std::string
      {
        if (idx < str_list.size())
        {
          return std::string(str_list[idx].cStr());
        }
        std::ostringstream oss;
        oss << "<bad_str_idx:" << idx << ">";
        return oss.str();
      };

      auto path_to_str = [&](const std::vector<Which> &path) -> std::string
      {
        std::string out;
        out.reserve(path.size());
        for (auto w : path)
        {
          switch (w)
          {
          case Which::BEL_PIN:
            out.push_back('B');
            break;
          case Which::SITE_PIN:
            out.push_back('S');
            break;
          case Which::PIP:
            out.push_back('P');
            break;
          case Which::SITE_P_I_P:
            out.push_back('I');
            break;
          default:
            out.push_back('?');
            break;
          }
        }
        return out;
      };

      std::function<void(RouteBranch::Reader,
                         const char *kind,
                         std::uint32_t item_index,
                         std::uint32_t net_index,
                         const std::string &net_name,
                         std::vector<Which> &path)>
          dfs;

      dfs = [&](RouteBranch::Reader node,
                const char *kind,
                std::uint32_t item_index,
                std::uint32_t net_index,
                const std::string &net_name,
                std::vector<Which> &path)
      {
        auto seg = node.getRouteSegment();
        path.push_back(seg.which());

        try
        {
          auto branches = node.getBranches();
          for (auto child : branches)
          {
            dfs(child, kind, item_index, net_index, net_name, path);
          }
        }
        catch (const kj::Exception &ex)
        {
          std::cout << "[route] roundtrip getBranches FAIL net=" << net_name
                    << " net_index=" << net_index
                    << " " << kind << "_index=" << item_index
                    << " seg=" << RouteSegWhichToStr(seg.which())
                    << " path=" << path_to_str(path)
                    << " err=" << ex.getDescription().cStr()
                    << "\n";
          throw;
        }

        path.pop_back();
      };

      auto nets = nl.getPhysNets();
      for (std::uint32_t net_index = 0; net_index < nets.size(); ++net_index)
      {
        auto net = nets[net_index];
        std::string net_name = idx_to_str(net.getName());

        auto sources = net.getSources();
        for (std::uint32_t i = 0; i < sources.size(); ++i)
        {
          std::vector<Which> path;
          dfs(sources[i], "source", i, net_index, net_name, path);
        }

        auto stubs = net.getStubs();
        for (std::uint32_t i = 0; i < stubs.size(); ++i)
        {
          std::vector<Which> path;
          dfs(stubs[i], "stub", i, net_index, net_name, path);
        }
      }
    }
    catch (const kj::Exception &ex)
    {
      std::cout << "[route] roundtrip validate FAIL: "
                << ex.getDescription().cStr() << "\n";
      return false;
    }
    catch (const std::exception &ex)
    {
      std::cout << "[route] roundtrip validate FAIL: " << ex.what() << "\n";
      return false;
    }
    return true;
  }

  std::string SummarizeRouteBranch(RouteBranch::Reader root,
                                   std::size_t max_items)
  {
    std::ostringstream oss;
    RouteBranch::Reader cur = root;
    for (std::size_t i = 0; i < max_items; ++i)
    {
      if (i > 0)
      {
        oss << "->";
      }
      auto seg = cur.getRouteSegment();
      oss << RouteSegWhichToStr(seg.which());
      auto branches = cur.getBranches();
      if (branches.size() == 0)
      {
        break;
      }
      if (branches.size() > 1)
      {
        oss << "(branches=" << branches.size() << ")";
        break;
      }
      cur = branches[0];
    }
    return oss.str();
  }

  bool StubRootIsSiteLike(RouteBranch::Reader stub)
  {
    auto seg = stub.getRouteSegment();
    return seg.which() == Which::SITE_PIN || seg.which() == Which::BEL_PIN;
  }

  bool SegmentMatchesEndpoint(const RouteSegment::Reader &seg,
                              const PhysNetlist::StubEndpoint &ep)
  {
    switch (ep.kind)
    {
    case PhysNetlist::StubEndpoint::Kind::SitePin:
    {
      if (seg.which() != Which::SITE_PIN)
      {
        return false;
      }
      auto site_pin = seg.getSitePin();
      return site_pin.getSite() == ep.site && site_pin.getPin() == ep.pin;
    }
    case PhysNetlist::StubEndpoint::Kind::BelPin:
    {
      if (seg.which() != Which::BEL_PIN)
      {
        return false;
      }
      auto bel_pin = seg.getBelPin();
      return bel_pin.getSite() == ep.site && bel_pin.getBel() == ep.bel &&
             bel_pin.getPin() == ep.pin;
    }
    case PhysNetlist::StubEndpoint::Kind::Pip:
    {
      if (seg.which() != Which::PIP)
      {
        return false;
      }
      auto pip = seg.getPip();
      return pip.getTile() == ep.tile && pip.getWire0() == ep.wire0 &&
             pip.getWire1() == ep.wire1;
    }
    default:
      return false;
    }
  }

  bool FindBranchByEndpoint(RouteBranch::Builder root,
                            const PhysNetlist::StubEndpoint &ep,
                            RouteBranch::Builder *out)
  {
    if (out == nullptr)
    {
      return false;
    }
    auto seg = root.asReader().getRouteSegment();
    if (SegmentMatchesEndpoint(seg, ep))
    {
      *out = root;
      return true;
    }
    auto branches = root.getBranches();
    for (auto child : branches)
    {
      if (FindBranchByEndpoint(child, ep, out))
      {
        return true;
      }
    }
    return false;
  }

  struct CopyDebugContext
  {
    const std::vector<std::string> *strings = nullptr;
    std::uint32_t net_index = PhysNetlist::kInvalidId;
    std::uint32_t stub_index = PhysNetlist::kInvalidId;
    const char *label = nullptr;
  };

  static std::size_t bel_pin_debug_printed = 0;

  [[maybe_unused]] static void CopyRouteSegmentLocal(
      const RouteSegment::Reader &src,
      RouteSegment::Builder dst,
      const CopyDebugContext *dbg)
  {
    switch (src.which())
    {
    case Which::BEL_PIN:
    {
      auto s = src.getBelPin();
      auto d = dst.initBelPin();
      d.setSite(s.getSite());
      d.setBel(s.getBel());
      d.setPin(s.getPin());

      if (PhysDebugEnabled() && bel_pin_debug_printed < 5)
      {
        bool suspicious = (s.getSite() == s.getBel());
        const char *site_str = "?";
        const char *bel_str = "?";
        const char *pin_str = "?";
        if (dbg != nullptr && dbg->strings != nullptr)
        {
          const auto &strs = *dbg->strings;
          if (s.getSite() < strs.size())
          {
            site_str = strs[s.getSite()].c_str();
          }
          if (s.getBel() < strs.size())
          {
            bel_str = strs[s.getBel()].c_str();
            if (strs[s.getBel()].rfind("SLICE_", 0) == 0)
            {
              suspicious = true;
            }
          }
          if (s.getPin() < strs.size())
          {
            pin_str = strs[s.getPin()].c_str();
          }
        }
        if (suspicious)
        {
          ++bel_pin_debug_printed;
          std::cout << "[route] copy belpin suspect net="
                    << (dbg ? dbg->net_index : PhysNetlist::kInvalidId)
                    << " stub="
                    << (dbg ? dbg->stub_index : PhysNetlist::kInvalidId)
                    << " label=" << (dbg && dbg->label ? dbg->label : "-")
                    << " site_idx=" << s.getSite()
                    << " bel_idx=" << s.getBel()
                    << " pin_idx=" << s.getPin()
                    << " site=" << site_str
                    << " bel=" << bel_str
                    << " pin=" << pin_str
                    << "\n";
        }
      }
      break;
    }
    case Which::SITE_PIN:
    {
      auto s = src.getSitePin();
      auto d = dst.initSitePin();
      d.setSite(s.getSite());
      d.setPin(s.getPin());
      break;
    }
    case Which::PIP:
    {
      auto s = src.getPip();
      auto d = dst.initPip();
      d.setTile(s.getTile());
      d.setWire0(s.getWire0());
      d.setWire1(s.getWire1());
      d.setForward(s.getForward());
      d.setIsFixed(s.getIsFixed());
      // 只保留 noSite/site 的 union
      switch (s.which())
      {
      case PhysicalNetlist::PhysNetlist::PhysPIP::Which::NO_SITE:
        d.setNoSite();
        break;
      case PhysicalNetlist::PhysNetlist::PhysPIP::Which::SITE:
        d.setSite(s.getSite());
        break;
      default:
        KJ_FAIL_REQUIRE("Unknown PhysPIP::Which");
      }
      break;
    }
    case Which::SITE_P_I_P:
    {
      auto s = src.getSitePIP();
      auto d = dst.initSitePIP();
      d.setSite(s.getSite());
      d.setBel(s.getBel());
      d.setPin(s.getPin());
      d.setIsFixed(s.getIsFixed());
      switch (s.which())
      {
      case PhysicalNetlist::PhysNetlist::PhysSitePIP::Which::IS_INVERTING:
        d.setIsInverting(s.getIsInverting());
        break;
      case PhysicalNetlist::PhysNetlist::PhysSitePIP::Which::INVERTS:
        d.setInverts();
        break;
      default:
        KJ_FAIL_REQUIRE("Unknown PhysSitePIP::Which");
      }
      break;
    }
    default:
      KJ_FAIL_REQUIRE("Unknown RouteSegment::Which");
    }
  }

  [[maybe_unused]] static void CopyRouteBranchTree(
      RouteBranch::Reader src,
      RouteBranch::Builder dst,
      const CopyDebugContext *dbg)
  {
    // 拷贝 segment（用 initRouteSegment 重置 union）
    auto seg = dst.initRouteSegment();
    CopyRouteSegmentLocal(src.getRouteSegment(), seg, dbg);

    // 拷贝 children
    auto src_children = src.getBranches();
    auto dst_children = dst.initBranches(src_children.size());
    for (uint32_t i = 0; i < src_children.size(); ++i)
    {
      CopyRouteBranchTree(src_children[i], dst_children[i], dbg);
    }
  }
  static RouteBranch::Builder AppendChildBranch(
      RouteBranch::Builder parent, capnp::Orphanage &orphanage,
      const CopyDebugContext * /*dbg*/)
  {
    auto old_orphan = parent.disownBranches();
    auto old_reader = old_orphan.getReader();
    const uint32_t old_size = old_reader.size();

    auto new_list_orphan =
        orphanage.newOrphan<capnp::List<RouteBranch>>(old_size + 1);
    auto new_builder = new_list_orphan.get();
    for (uint32_t i = 0; i < old_size; ++i)
    {
      new_builder.setWithCaveats(i, old_reader[i]);
    }

    parent.adoptBranches(kj::mv(new_list_orphan));
    auto updated = parent.getBranches();
    auto child = updated[old_size];
    child.initRouteSegment();
    child.initBranches(0);
    return child;
  }

  static bool AppendChildOrphan(
      RouteBranch::Builder parent, capnp::Orphanage &orphanage,
      capnp::Orphan<RouteBranch> &&orphan,
      const CopyDebugContext * /*dbg*/)
  {
    auto old_orphan = parent.disownBranches();
    auto old_reader = old_orphan.getReader();
    const uint32_t old_size = old_reader.size();

    auto new_list_orphan =
        orphanage.newOrphan<capnp::List<RouteBranch>>(old_size + 1);
    auto new_builder = new_list_orphan.get();
    for (uint32_t i = 0; i < old_size; ++i)
    {
      new_builder.setWithCaveats(i, old_reader[i]);
    }
    new_builder.adoptWithCaveats(old_size, kj::mv(orphan));

    parent.adoptBranches(kj::mv(new_list_orphan));
    return true;
  }

  //   std::uint32_t old_size = old_reader.size();
  //   auto new_list =
  //       orphanage.newOrphan<capnp::List<RouteBranch>>(old_size + 1);
  //   auto new_builder = new_list.get();
  //   for (std::uint32_t i = 0; i < old_size; ++i)
  //   {
  //     new_builder.setWithCaveats(i, old_reader[i]);
  //   }
  //   new_builder.adoptWithCaveats(old_size, kj::mv(orphan));
  //   parent.adoptBranches(kj::mv(new_list));
  //   return true;
  // }

} // namespace

capnp::AnyPointer::Builder PhysNetlist::RootAny() const
{
  return message_->getRoot<capnp::AnyPointer>();
}

PhysicalNetlist::PhysNetlist::Builder PhysNetlist::NetlistBuilder() const
{
  return RootAny().getAs<PhysicalNetlist::PhysNetlist>();
}

PhysicalNetlist::PhysNetlist::Reader PhysNetlist::NetlistReader() const
{
  return NetlistBuilder().asReader();
}

void PhysNetlist::Reset()
{
  loaded_ = false;
  message_.reset();
  strings_.clear();
  string_to_index_.clear();
  signal_nets_.clear();
  removed_stub_indices_.clear();
  placement_index_built_ = false;
  placements_by_site_.clear();
  placements_by_site_bel_.clear();
  original_string_count_ = 0;
  last_error_.clear();
  ResetRoutingOnlyFailureStats();
}

void PhysNetlist::SetDeviceContext(const DeviceReader *device_reader,
                                   const DeviceIndex *device_index)
{
  device_reader_ = device_reader;
  device_index_ = device_index;
}

bool PhysNetlist::Load(const std::string &phys_path)
{
  Reset();

  std::string gzip_data;
  std::string error;
  auto start_time = std::chrono::steady_clock::now();
  if (!ReadGzipFile(phys_path, &gzip_data, &error))
  {
    last_error_ = error;
    return false;
  }

  std::size_t word_count =
      (gzip_data.size() + sizeof(capnp::word) - 1) / sizeof(capnp::word);
  kj::Array<capnp::word> words = kj::heapArray<capnp::word>(word_count);
  std::memset(words.begin(), 0, word_count * sizeof(capnp::word));
  if (!gzip_data.empty())
  {
    std::memcpy(words.begin(), gzip_data.data(), gzip_data.size());
  }

  capnp::ReaderOptions options;
  options.traversalLimitInWords = std::numeric_limits<std::uint64_t>::max();
  options.nestingLimit = 1 << 16;
  capnp::FlatArrayMessageReader reader(words.asPtr(), options);
  auto root_reader = reader.getRoot<PhysicalNetlist::PhysNetlist>();

  message_ = std::make_unique<capnp::MallocMessageBuilder>();
  auto any_root = message_->getRoot<capnp::AnyPointer>();
  any_root.setAs<PhysicalNetlist::PhysNetlist>(root_reader);

  auto str_list = NetlistBuilder().getStrList();
  strings_.reserve(str_list.size());
  for (auto text : str_list)
  {
    strings_.push_back(std::string(text.cStr()));
  }
  original_string_count_ = strings_.size();
  for (std::uint32_t i = 0; i < strings_.size(); ++i)
  {
    string_to_index_.emplace(strings_[i], i);
  }

  BuildSignalNetInfo();
  auto net_count = NetlistReader().getPhysNets().size();
  removed_stub_indices_.assign(net_count, {});
  loaded_ = true;

  auto end_time = std::chrono::steady_clock::now();
  std::chrono::duration<double> elapsed = end_time - start_time;
  std::cout << "[route] phys load nets=" << net_count
            << " signal=" << signal_nets_.size()
            << " sec=" << elapsed.count() << "\n";
  return true;
}

void PhysNetlist::BuildSignalNetInfo()
{
  signal_nets_.clear();
  auto nets = NetlistReader().getPhysNets();
  for (std::uint32_t net_index = 0; net_index < nets.size(); ++net_index)
  {
    auto net = nets[net_index];
    if (net.getType() != PhysicalNetlist::PhysNetlist::NetType::SIGNAL)
    {
      continue;
    }
    SignalNetInfo info;
    info.net_index = net_index;
    std::uint32_t name_idx = net.getName();
    if (name_idx < strings_.size())
    {
      info.name = strings_[name_idx];
    }
    else
    {
      info.name = "<idx " + std::to_string(name_idx) + ">";
    }
    info.source_count = net.getSources().size();
    info.stub_count = net.getStubs().size();
    info.has_routed_pips = false;
    auto sources = net.getSources();
    for (std::uint32_t i = 0; i < sources.size(); ++i)
    {
      if (BranchHasRoutedPip(sources[i]))
      {
        info.has_routed_pips = true;
        break;
      }
    }
    signal_nets_.push_back(info);
  }
}

std::size_t PhysNetlist::GetSignalNetCount() const
{
  return signal_nets_.size();
}

const PhysNetlist::SignalNetInfo &PhysNetlist::GetSignalNetInfo(std::size_t index) const
{
  if (index >= signal_nets_.size())
  {
    static const SignalNetInfo empty_info;
    return empty_info;
  }
  return signal_nets_[index];
}

std::uint32_t PhysNetlist::GetStubCount(std::uint32_t net_index) const
{
  if (!loaded_)
  {
    return 0;
  }
  if (message_ == nullptr)
  {
    return 0;
  }
  auto nets = NetlistReader().getPhysNets();
  if (net_index >= nets.size())
  {
    return 0;
  }
  return nets[net_index].getStubs().size();
}

std::uint32_t PhysNetlist::GetSourceCount(std::uint32_t net_index) const
{
  if (!loaded_)
  {
    return 0;
  }
  if (message_ == nullptr)
  {
    return 0;
  }
  auto nets = NetlistReader().getPhysNets();
  if (net_index >= nets.size())
  {
    return 0;
  }
  return nets[net_index].getSources().size();
}

bool PhysNetlist::GetSourceEndpoint(std::uint32_t net_index,
                                    std::uint32_t source_index,
                                    StubEndpoint *out) const
{
  if (out == nullptr || !loaded_ || message_ == nullptr)
  {
    return false;
  }

  auto nets = NetlistReader().getPhysNets();
  if (net_index >= nets.size())
  {
    return false;
  }
  auto net = nets[net_index];
  auto sources = net.getSources();
  if (source_index >= sources.size())
  {
    return false;
  }

  auto root = sources[source_index]; // RouteBranch::Reader
  if (!FindPreferredEndpoint(root, out))
  {
    out->kind = StubEndpoint::Kind::Unknown;
    return false;
  }
  return true;
}

bool PhysNetlist::GetSourceEndpointCandidates(std::uint32_t net_index,
                                              std::uint32_t source_index,
                                              std::vector<StubEndpoint> *out) const
{
  if (out == nullptr || !loaded_ || message_ == nullptr)
  {
    return false;
  }

  auto nets = NetlistReader().getPhysNets();
  if (net_index >= nets.size())
  {
    return false;
  }
  auto net = nets[net_index];
  auto sources = net.getSources();
  if (source_index >= sources.size())
  {
    return false;
  }

  auto root = sources[source_index]; // RouteBranch::Reader
  CollectEndpointCandidates(root, out);
  if (out->empty())
  {
    return false;
  }
  return true;
}

bool PhysNetlist::GetSourceSitePinCandidates(std::uint32_t net_index,
                                             std::uint32_t source_index,
                                             std::vector<StubEndpoint> *out) const
{
  if (out == nullptr || !loaded_ || message_ == nullptr)
  {
    return false;
  }

  auto nets = NetlistReader().getPhysNets();
  if (net_index >= nets.size())
  {
    return false;
  }
  auto net = nets[net_index];
  auto sources = net.getSources();
  if (source_index >= sources.size())
  {
    return false;
  }

  auto root = sources[source_index]; // RouteBranch::Reader
  CollectSitePinEndpoints(root, out);
  if (out->empty())
  {
    return false;
  }
  return true;
}

// bool PhysNetlist::GetSourceEndpoint(std::uint32_t net_index,
//                                     std::uint32_t source_index,
//                                     StubEndpoint* out) const {
//   if (out == nullptr || !loaded_) {
//     return false;
//   }
//   if (message_ == nullptr) {
//     return false;
//   }
//   auto nets = NetlistReader().getPhysNets();
//   if (net_index >= nets.size()) {
//     return false;
//   }
//   auto net = nets[net_index];
//   auto sources = net.getSources();
//   if (source_index >= sources.size()) {
//     return false;
//   }
//   auto source = sources[source_index];
//   auto route = source.getRouteSegment();
//   *out = StubEndpoint();

//   switch (route.which()) {
//     case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::BEL_PIN: {
//       auto bel_pin = route.getBelPin();
//       out->kind = StubEndpoint::Kind::BelPin;
//       out->site = bel_pin.getSite();
//       out->bel = bel_pin.getBel();
//       out->pin = bel_pin.getPin();
//       break;
//     }
//     case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::SITE_PIN: {
//       auto site_pin = route.getSitePin();
//       out->kind = StubEndpoint::Kind::SitePin;
//       out->site = site_pin.getSite();
//       out->pin = site_pin.getPin();
//       break;
//     }
//     case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::PIP: {
//       auto pip = route.getPip();
//       out->kind = StubEndpoint::Kind::Pip;
//       out->tile = pip.getTile();
//       out->wire0 = pip.getWire0();
//       out->wire1 = pip.getWire1();
//       out->forward = pip.getForward();
//       out->is_fixed = pip.getIsFixed();
//       break;
//     }
//     default:
//       out->kind = StubEndpoint::Kind::Unknown;
//       break;
//   }
//   return true;
// }

bool PhysNetlist::GetStubEndpoint(const ConnKey &key, StubEndpoint *out) const
{
  if (out == nullptr || !loaded_ || message_ == nullptr)
  {
    return false;
  }

  auto nets = NetlistReader().getPhysNets();
  if (key.net_index >= nets.size())
  {
    return false;
  }
  auto net = nets[key.net_index];
  auto stubs = net.getStubs();
  if (key.stub_index >= stubs.size())
  {
    return false;
  }

  auto root = stubs[key.stub_index]; // RouteBranch::Reader
  if (!FindPreferredEndpoint(root, out))
  {
    out->kind = StubEndpoint::Kind::Unknown;
    return false; // 让上层明确知道 NO_ENDPOINT
  }
  return true;
}

bool PhysNetlist::GetStubSitePinCandidates(const ConnKey &key,
                                           std::vector<StubEndpoint> *out) const
{
  if (out == nullptr || !loaded_ || message_ == nullptr)
  {
    return false;
  }

  auto nets = NetlistReader().getPhysNets();
  if (key.net_index >= nets.size())
  {
    return false;
  }
  auto net = nets[key.net_index];
  auto stubs = net.getStubs();
  if (key.stub_index >= stubs.size())
  {
    return false;
  }

  auto root = stubs[key.stub_index]; // RouteBranch::Reader
  CollectSitePinEndpoints(root, out);
  if (out->empty())
  {
    return false;
  }
  return true;
}

bool PhysNetlist::GetStubEndpointCandidates(const ConnKey &key,
                                            std::vector<StubEndpoint> *out) const
{
  if (out == nullptr || !loaded_ || message_ == nullptr)
  {
    return false;
  }

  auto nets = NetlistReader().getPhysNets();
  if (key.net_index >= nets.size())
  {
    return false;
  }
  auto net = nets[key.net_index];
  auto stubs = net.getStubs();
  if (key.stub_index >= stubs.size())
  {
    return false;
  }

  auto root = stubs[key.stub_index]; // RouteBranch::Reader
  CollectEndpointCandidates(root, out);
  if (out->empty())
  {
    return false;
  }
  return true;
}

void PhysNetlist::BuildPlacementIndex() const
{
  if (placement_index_built_ || !loaded_ || message_ == nullptr)
  {
    return;
  }
  auto placements = NetlistReader().getPlacements();
  placements_by_site_.clear();
  placements_by_site_bel_.clear();
  placements_by_site_.reserve(placements.size());
  placements_by_site_bel_.reserve(placements.size());
  for (auto placement : placements)
  {
    std::uint32_t site = placement.getSite();
    std::uint32_t bel = placement.getBel();
    PlacementInfo info;
    info.bel = bel;
    info.type = placement.getType();
    info.cell = placement.getCellName();
    placements_by_site_[site].push_back(info);
    std::uint64_t key = (static_cast<std::uint64_t>(site) << 32) |
                        static_cast<std::uint64_t>(bel);
    placements_by_site_bel_[key] = info;
  }
  placement_index_built_ = true;
}

bool PhysNetlist::GetPlacementForSiteBel(std::uint32_t site,
                                         std::uint32_t bel,
                                         PlacementInfo* out) const
{
  if (out == nullptr)
  {
    return false;
  }
  BuildPlacementIndex();
  std::uint64_t key = (static_cast<std::uint64_t>(site) << 32) |
                      static_cast<std::uint64_t>(bel);
  auto it = placements_by_site_bel_.find(key);
  if (it == placements_by_site_bel_.end())
  {
    return false;
  }
  *out = it->second;
  return true;
}

bool PhysNetlist::GetPlacementsForSite(std::uint32_t site,
                                       std::vector<PlacementInfo>* out) const
{
  if (out == nullptr)
  {
    return false;
  }
  BuildPlacementIndex();
  auto it = placements_by_site_.find(site);
  if (it == placements_by_site_.end())
  {
    return false;
  }
  *out = it->second;
  return true;
}

bool PhysNetlist::SetStubEndpointPin(const ConnKey& key,
                                     const std::string& pin_name)
{
  if (!loaded_ || message_ == nullptr)
  {
    last_error_ = "PhysNetlist not loaded.";
    return false;
  }
  auto nets = NetlistBuilder().getPhysNets();
  if (key.net_index >= nets.size())
  {
    last_error_ = "net_index out of range.";
    return false;
  }
  if (removed_stub_indices_.size() < nets.size())
  {
    removed_stub_indices_.resize(nets.size());
  }
  auto net = nets[key.net_index];
  auto stubs = net.getStubs();
  if (stubs.size() == 0)
  {
    last_error_ = "stubs list is empty.";
    return false;
  }
  auto &removed = removed_stub_indices_[key.net_index];
  auto it = std::lower_bound(removed.begin(), removed.end(), key.stub_index);
  if (it != removed.end() && *it == key.stub_index)
  {
    last_error_ = "stub already moved from stubs list.";
    return false;
  }
  std::size_t removed_before = static_cast<std::size_t>(it - removed.begin());
  if (key.stub_index < removed_before)
  {
    last_error_ = "stub_index underflow after removal mapping.";
    return false;
  }
  std::uint32_t stub_index =
      key.stub_index - static_cast<std::uint32_t>(removed_before);
  if (stub_index >= stubs.size())
  {
    last_error_ = "stub_index out of range.";
    return false;
  }
  auto stub = stubs[stub_index];
  auto seg = stub.getRouteSegment();
  std::uint32_t pin_idx = EnsureString(pin_name);
  using RouteSegment = PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment;
  switch (seg.which())
  {
    case RouteSegment::Which::SITE_PIN:
    {
      auto site_pin = seg.getSitePin();
      site_pin.setPin(pin_idx);
      return true;
    }
    case RouteSegment::Which::BEL_PIN:
    {
      auto bel_pin = seg.getBelPin();
      bel_pin.setPin(pin_idx);
      return true;
    }
    default:
      last_error_ = "Stub endpoint is not a site/bel pin.";
      return false;
  }
}

bool PhysNetlist::ForEachRoutedPip(
    const std::function<void(
        std::uint32_t net_index,
        PhysicalNetlist::PhysNetlist::NetType net_type,
        const PhysicalNetlist::PhysNetlist::PhysPIP::Reader &pip)> &cb) const
{
  if (!loaded_ || message_ == nullptr || !cb)
  {
    return false;
  }

  using RouteBranch = PhysicalNetlist::PhysNetlist::RouteBranch;
  using RouteSegment = RouteBranch::RouteSegment;
  using Which = RouteSegment::Which;

  try
  {
    auto nets = NetlistReader().getPhysNets();
    for (std::uint32_t net_index = 0; net_index < nets.size(); ++net_index)
    {
      auto net = nets[net_index];
      auto net_type = net.getType();
      auto sources = net.getSources();
      std::function<void(RouteBranch::Reader)> dfs;
      dfs = [&](RouteBranch::Reader node)
      {
        auto seg = node.getRouteSegment();
        if (seg.which() == Which::PIP)
        {
          cb(net_index, net_type, seg.getPip());
        }
        auto branches = node.getBranches();
        for (auto child : branches)
        {
          dfs(child);
        }
      };
      for (std::uint32_t i = 0; i < sources.size(); ++i)
      {
        dfs(sources[i]);
      }
    }
  }
  catch (const kj::Exception &)
  {
    return false;
  }
  catch (const std::exception &)
  {
    return false;
  }

  return true;
}

// bool PhysNetlist::GetStubEndpoint(const ConnKey& key, StubEndpoint* out) const {
//   if (out == nullptr || !loaded_) {
//     return false;
//   }
//   if (message_ == nullptr) {
//     return false;
//   }
//   auto nets = NetlistReader().getPhysNets();
//   if (key.net_index >= nets.size()) {
//     return false;
//   }
//   auto net = nets[key.net_index];
//   auto stubs = net.getStubs();
//   if (key.stub_index >= stubs.size()) {
//     return false;
//   }
//   auto stub = stubs[key.stub_index];
//   auto route = stub.getRouteSegment();
//   *out = StubEndpoint();
//   switch (route.which()) {
//     case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::BEL_PIN: {
//       auto bel_pin = route.getBelPin();
//       out->kind = StubEndpoint::Kind::BelPin;
//       out->site = bel_pin.getSite();
//       out->bel = bel_pin.getBel();
//       out->pin = bel_pin.getPin();
//       break;
//     }
//     case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::SITE_PIN: {
//       auto site_pin = route.getSitePin();
//       out->kind = StubEndpoint::Kind::SitePin;
//       out->site = site_pin.getSite();
//       out->pin = site_pin.getPin();
//       break;
//     }
//     case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::PIP: {
//       auto pip = route.getPip();
//       out->kind = StubEndpoint::Kind::Pip;
//       out->tile = pip.getTile();
//       out->wire0 = pip.getWire0();
//       out->wire1 = pip.getWire1();
//       out->forward = pip.getForward();
//       out->is_fixed = pip.getIsFixed();
//       break;
//     }
//     default:
//       out->kind = StubEndpoint::Kind::Unknown;
//       break;
//   }
//   return true;
// }

void PhysNetlist::DebugDumpConnRoute(const ConnKey &key, int max_items) const
{
  using RouteBranch = PhysicalNetlist::PhysNetlist::RouteBranch;
  using RouteSegment = RouteBranch::RouteSegment;
  using Which = RouteSegment::Which;

  if (!loaded_ || message_ == nullptr)
  {
    std::cout << "[route] debug conn: phys not loaded\n";
    return;
  }

  auto nets = NetlistReader().getPhysNets();
  if (key.net_index >= nets.size())
  {
    std::cout << "[route] debug conn: net_index out of range net="
              << key.net_index << " nets=" << nets.size() << "\n";
    return;
  }

  auto net = nets[key.net_index];
  auto stubs = net.getStubs();
  if (key.stub_index >= stubs.size())
  {
    std::cout << "[route] debug conn: stub_index out of range net="
              << key.net_index << " stub=" << key.stub_index
              << " stubs=" << stubs.size() << "\n";
    return;
  }

  // ---- Count segments in the whole (sub)tree ----
  struct Cnt
  {
    std::uint64_t total = 0;
    std::uint64_t pip = 0;
    std::uint64_t sitepin = 0;
    std::uint64_t belpin = 0;
    std::uint64_t unknown = 0;
  } cnt;

  // DFS recursion
  std::function<void(RouteBranch::Reader)> dfs = [&](RouteBranch::Reader b)
  {
    cnt.total++;
    auto seg = b.getRouteSegment();
    switch (seg.which())
    {
    case Which::PIP:
      cnt.pip++;
      break;
    case Which::SITE_PIN:
      cnt.sitepin++;
      break;
    case Which::BEL_PIN:
      cnt.belpin++;
      break;
    default:
      cnt.unknown++;
      break;
    }
    auto br = b.getBranches();
    for (auto child : br)
      dfs(child);
  };

  auto root = stubs[key.stub_index];
  dfs(root);

  // Optional net name
  std::string net_name = "<unknown>";
  std::uint32_t name_idx = net.getName();
  if (name_idx < strings_.size())
    net_name = strings_[name_idx];

  std::cout << "[route] debug conn key=(net=" << key.net_index
            << ",stub=" << key.stub_index << ")"
            << " netName=" << net_name
            << " treeSegments=" << cnt.total
            << " pip=" << cnt.pip
            << " sitePin=" << cnt.sitepin
            << " belPin=" << cnt.belpin
            << " unknown=" << cnt.unknown
            << "\n";

  // ---- Print one chain: follow branches[0] until leaf (good for your injected linear path) ----
  int printed = 0;
  RouteBranch::Reader cur = root;
  while (true)
  {
    if (printed >= max_items)
    {
      std::cout << "  ... (truncated at max_items=" << max_items << ")\n";
      break;
    }

    auto seg = cur.getRouteSegment();
    auto w = seg.which();
    std::cout << "  seg[" << printed << "] " << RouteSegWhichToStr(w);

    if (w == Which::PIP)
    {
      auto p = seg.getPip();
      std::uint32_t tile = p.getTile();
      std::uint32_t w0 = p.getWire0();
      std::uint32_t w1 = p.getWire1();
      std::cout << " tile=" << tile;
      if (tile < strings_.size())
        std::cout << "(" << strings_[tile] << ")";
      std::cout << " wire0=" << w0;
      if (w0 < strings_.size())
        std::cout << "(" << strings_[w0] << ")";
      std::cout << " wire1=" << w1;
      if (w1 < strings_.size())
        std::cout << "(" << strings_[w1] << ")";
      std::cout << " fwd=" << (p.getForward() ? 1 : 0)
                << " fixed=" << (p.getIsFixed() ? 1 : 0);
    }
    else if (w == Which::SITE_PIN)
    {
      auto sp = seg.getSitePin();
      std::cout << " site=" << sp.getSite() << " pin=" << sp.getPin();
    }
    else if (w == Which::BEL_PIN)
    {
      auto bp = seg.getBelPin();
      std::cout << " site=" << bp.getSite() << " bel=" << bp.getBel() << " pin=" << bp.getPin();
    }

    auto br = cur.getBranches();
    std::cout << " branches=" << br.size() << "\n";
    printed++;

    if (br.size() == 0)
      break;
    if (br.size() > 1)
    {
      std::cout << "  NOTE: branches>1, following branches[0] only\n";
    }
    cur = br[0];
  }
}

std::uint32_t PhysNetlist::EnsureString(const std::string &value)
{
  auto it = string_to_index_.find(value);
  if (it != string_to_index_.end())
  {
    return it->second;
  }
  std::uint32_t idx = static_cast<std::uint32_t>(strings_.size());
  strings_.push_back(value);
  string_to_index_.emplace(value, idx);
  return idx;
}

bool PhysNetlist::DecodeStep(const PipStep &step,
                             std::uint32_t *out_tile_type_id,
                             std::uint32_t *out_wire0_local,
                             std::uint32_t *out_wire1_local,
                             std::string *error) const
{
  if (out_tile_type_id == nullptr || out_wire0_local == nullptr ||
      out_wire1_local == nullptr)
  {
    if (error)
    {
      *error = "DecodeStep output is null.";
    }
    return false;
  }
  if (device_reader_ == nullptr || device_index_ == nullptr)
  {
    if (error)
    {
      *error = "Device context not set.";
    }
    return false;
  }
  if (step.tile_id == kInvalidId)
  {
    if (error)
    {
      *error = "Invalid tile_id in PipStep.";
    }
    return false;
  }

  auto tile_types = device_reader_->device().getTileTypeList();
  auto tiles = device_reader_->device().getTileList();
  if (step.tile_id >= tiles.size())
  {
    if (error)
    {
      *error = "tile_id out of range.";
    }
    return false;
  }
  std::uint32_t tile_type_id = device_index_->GetTileTypeId(step.tile_id);
  if (tile_type_id == DeviceIndex::kInvalidId || tile_type_id >= tile_types.size())
  {
    if (error)
    {
      *error = "tile_type_id invalid for tile.";
    }
    return false;
  }

  std::uint32_t wire0_local = step.wire0_local_id;
  std::uint32_t wire1_local = step.wire1_local_id;
  if (wire0_local == kInvalidId || wire1_local == kInvalidId)
  {
    if (step.pip_id == kInvalidId)
    {
      if (error)
      {
        *error = "PipStep missing pip_id and wire local ids.";
      }
      return false;
    }
    auto pips = tile_types[tile_type_id].getPips();
    if (step.pip_id >= pips.size())
    {
      if (error)
      {
        *error = "pip_id out of range.";
      }
      return false;
    }
    auto pip = pips[step.pip_id];
    wire0_local = pip.getWire0();
    wire1_local = pip.getWire1();
  }

  *out_tile_type_id = tile_type_id;
  *out_wire0_local = wire0_local;
  *out_wire1_local = wire1_local;
  return true;
}

bool PhysNetlist::ResolveStep(const PipStep &step, ResolvedPip *out, std::string *error)
{
  if (out == nullptr)
  {
    if (error)
    {
      *error = "ResolvedPip output is null.";
    }
    return false;
  }
  std::uint32_t tile_type_id = kInvalidId;
  std::uint32_t wire0_local = kInvalidId;
  std::uint32_t wire1_local = kInvalidId;
  if (!DecodeStep(step, &tile_type_id, &wire0_local, &wire1_local, error))
  {
    return false;
  }

  auto tile_types = device_reader_->device().getTileTypeList();
  auto tiles = device_reader_->device().getTileList();

  auto wire_names = tile_types[tile_type_id].getWires();
  if (wire0_local >= wire_names.size() || wire1_local >= wire_names.size())
  {
    if (error)
    {
      *error = "wire local id out of range.";
    }
    return false;
  }

  const auto &device_strings = device_reader_->strings();
  std::uint32_t tile_name_idx = tiles[step.tile_id].getName();
  std::uint32_t wire0_name_idx = wire_names[wire0_local];
  std::uint32_t wire1_name_idx = wire_names[wire1_local];

  if (tile_name_idx >= device_strings.size() ||
      wire0_name_idx >= device_strings.size() ||
      wire1_name_idx >= device_strings.size())
  {
    if (error)
    {
      *error = "Device string index out of range.";
    }
    return false;
  }

  out->tile_str = EnsureString(device_strings[tile_name_idx]);
  out->wire0_str = EnsureString(device_strings[wire0_name_idx]);
  out->wire1_str = EnsureString(device_strings[wire1_name_idx]);
  out->forward = step.forward;
  return true;
}

bool PhysNetlist::IsRoutingOnlyStep(const PipStep &step, std::string *error) const
{
  if (device_reader_ == nullptr || device_index_ == nullptr)
  {
    if (error)
    {
      *error = "Device context not set.";
    }
    return false;
  }

  std::uint32_t tile_type_id = kInvalidId;
  std::uint32_t wire0_local = kInvalidId;
  std::uint32_t wire1_local = kInvalidId;
  if (!DecodeStep(step, &tile_type_id, &wire0_local, &wire1_local, error))
  {
    return false;
  }

  std::uint32_t wire0_id =
      device_index_->GetWireIdForTileWire(step.tile_id, wire0_local);
  std::uint32_t wire1_id =
      device_index_->GetWireIdForTileWire(step.tile_id, wire1_local);
  if (wire0_id == DeviceIndex::kInvalidId || wire1_id == DeviceIndex::kInvalidId)
  {
    if (error)
    {
      *error = "Routing-only step uses invalid wire ids.";
    }
    return false;
  }

  if (!device_index_->IsGeneralWire(wire0_id) ||
      !device_index_->IsGeneralWire(wire1_id))
  {
    if (error)
    {
      *error = "Routing-only step touches non-general wire.";
    }
    return false;
  }

  return true;
}

void PhysNetlist::CopyRouteSegment(
    const PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Reader &src,
    PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Builder dst)
{
  switch (src.which())
  {
  case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::BEL_PIN:
  {
    auto bel_src = src.getBelPin();
    auto bel_dst = dst.initBelPin();
    bel_dst.setSite(bel_src.getSite());
    bel_dst.setBel(bel_src.getBel());
    bel_dst.setPin(bel_src.getPin());
    break;
  }
  case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::SITE_PIN:
  {
    auto pin_src = src.getSitePin();
    auto pin_dst = dst.initSitePin();
    pin_dst.setSite(pin_src.getSite());
    pin_dst.setPin(pin_src.getPin());
    break;
  }
  case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::PIP:
  {
    auto pip_src = src.getPip();
    auto pip_dst = dst.initPip();
    pip_dst.setTile(pip_src.getTile());
    pip_dst.setWire0(pip_src.getWire0());
    pip_dst.setWire1(pip_src.getWire1());
    pip_dst.setForward(pip_src.getForward());
    pip_dst.setIsFixed(pip_src.getIsFixed());
    switch (pip_src.which())
    {
    case PhysicalNetlist::PhysNetlist::PhysPIP::Which::NO_SITE:
      pip_dst.setNoSite();
      break;
    case PhysicalNetlist::PhysNetlist::PhysPIP::Which::SITE:
      pip_dst.setSite(pip_src.getSite());
      break;
    default:
      KJ_FAIL_REQUIRE("Unknown PhysPIP::Which");
    }
    break;
  }
  case PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment::Which::SITE_P_I_P:
  {
    auto sp_src = src.getSitePIP();
    auto sp_dst = dst.initSitePIP();
    sp_dst.setSite(sp_src.getSite());
    sp_dst.setBel(sp_src.getBel());
    sp_dst.setPin(sp_src.getPin());
    sp_dst.setIsFixed(sp_src.getIsFixed());
    switch (sp_src.which())
    {
    case PhysicalNetlist::PhysNetlist::PhysSitePIP::Which::IS_INVERTING:
      sp_dst.setIsInverting(sp_src.getIsInverting());
      break;
    case PhysicalNetlist::PhysNetlist::PhysSitePIP::Which::INVERTS:
      sp_dst.setInverts();
      break;
    default:
      KJ_FAIL_REQUIRE("Unknown PhysSitePIP::Which");
    }
    break;
  }
  default:
    KJ_FAIL_REQUIRE("Unknown RouteSegment::Which");
  }
}

bool PhysNetlist::ValidateBelPinsUnderDebug() const
{
  if (!PhysDebugEnabled())
  {
    return true;
  }
  if (!loaded_ || message_ == nullptr)
  {
    return true;
  }

  using RouteBranch = PhysicalNetlist::PhysNetlist::RouteBranch;
  using RouteSegment = RouteBranch::RouteSegment;
  using Which = RouteSegment::Which;

  static const std::string kUnknown = "?";
  auto idx_to_str = [&](std::uint32_t idx) -> const std::string &
  {
    if (idx < strings_.size())
    {
      return strings_[idx];
    }
    return kUnknown;
  };

  auto path_to_str = [&](const std::vector<Which> &path) -> std::string
  {
    std::string out;
    for (std::size_t i = 0; i < path.size(); ++i)
    {
      if (i > 0)
      {
        out += "->";
      }
      out += RouteSegWhichToStr(path[i]);
    }
    return out;
  };

  const std::size_t kMaxPrint = 20;
  std::size_t printed = 0;
  bool ok = true;

  std::function<void(RouteBranch::Reader,
                     const char *,
                     std::uint32_t,
                     std::uint32_t,
                     const std::string &,
                     std::vector<Which> &)>
      dfs;

  dfs = [&](RouteBranch::Reader node,
            const char *kind,
            std::uint32_t item_index,
            std::uint32_t net_index,
            const std::string &net_name,
            std::vector<Which> &path)
  {
    if (printed >= kMaxPrint)
    {
      return;
    }
    auto seg = node.getRouteSegment();
    path.push_back(seg.which());

    if (seg.which() == Which::BEL_PIN)
    {
      auto bel = seg.getBelPin();
      std::uint32_t site_idx = bel.getSite();
      std::uint32_t bel_idx = bel.getBel();
      std::uint32_t pin_idx = bel.getPin();

      const std::string &site_str = idx_to_str(site_idx);
      const std::string &bel_str = idx_to_str(bel_idx);
      const std::string &pin_str = idx_to_str(pin_idx);

      bool suspicious = false;
      if (bel_idx == site_idx)
      {
        suspicious = true;
      }
      if (bel_str.rfind("SLICE_", 0) == 0)
      {
        suspicious = true;
      }

      if (suspicious)
      {
        ok = false;
        if (printed < kMaxPrint)
        {
          std::cout << "[route] belpin suspect net=" << net_name
                    << " net_index=" << net_index
                    << " " << kind << "_index=" << item_index
                    << " site_idx=" << site_idx
                    << " bel_idx=" << bel_idx
                    << " pin_idx=" << pin_idx
                    << " site=" << site_str
                    << " bel=" << bel_str
                    << " pin=" << pin_str
                    << " path=" << path_to_str(path)
                    << "\n";
          ++printed;
        }
      }
    }
    else if (seg.which() == Which::SITE_P_I_P)
    {
      auto sp = seg.getSitePIP();
      std::uint32_t site_idx = sp.getSite();
      std::uint32_t bel_idx = sp.getBel();
      std::uint32_t pin_idx = sp.getPin();

      const std::string &site_str = idx_to_str(site_idx);
      const std::string &bel_str = idx_to_str(bel_idx);
      const std::string &pin_str = idx_to_str(pin_idx);

      bool suspicious = false;
      if (site_idx >= strings_.size() || bel_idx >= strings_.size() ||
          pin_idx >= strings_.size())
      {
        suspicious = true;
      }
      if (bel_idx == site_idx)
      {
        suspicious = true;
      }
      if (bel_str.rfind("SLICE_", 0) == 0)
      {
        suspicious = true;
      }

      if (suspicious)
      {
        ok = false;
        if (printed < kMaxPrint)
        {
          std::cout << "[route] sitepip suspect net=" << net_name
                    << " net_index=" << net_index
                    << " " << kind << "_index=" << item_index
                    << " site_idx=" << site_idx
                    << " bel_idx=" << bel_idx
                    << " pin_idx=" << pin_idx
                    << " site=" << site_str
                    << " bel=" << bel_str
                    << " pin=" << pin_str
                    << " path=" << path_to_str(path)
                    << "\n";
          ++printed;
        }
      }
    }

    auto branches = node.getBranches();
    for (auto child : branches)
    {
      if (printed >= kMaxPrint)
      {
        break;
      }
      dfs(child, kind, item_index, net_index, net_name, path);
    }

    path.pop_back();
  };

  auto nets = NetlistReader().getPhysNets();
  for (std::uint32_t net_index = 0; net_index < nets.size(); ++net_index)
  {
    auto net = nets[net_index];
    std::string net_name = idx_to_str(net.getName());

    auto sources = net.getSources();
    for (std::uint32_t i = 0; i < sources.size(); ++i)
    {
      std::vector<Which> path;
      dfs(sources[i], "source", i, net_index, net_name, path);
      if (printed >= kMaxPrint)
      {
        return false;
      }
    }

    auto stubs = net.getStubs();
    for (std::uint32_t i = 0; i < stubs.size(); ++i)
    {
      std::vector<Which> path;
      dfs(stubs[i], "stub", i, net_index, net_name, path);
      if (printed >= kMaxPrint)
      {
        return false;
      }
    }
  }

  return ok;
}

bool PhysNetlist::SetStubRoutePips(const ConnKey &key,
                                   const std::vector<PipStep> &steps)
{
  if (!loaded_)
  {
    last_error_ = "PhysNetlist not loaded.";
    return false;
  }
  auto nets = NetlistBuilder().getPhysNets();
  if (key.net_index >= nets.size())
  {
    last_error_ = "net_index out of range.";
    return false;
  }
  auto net = nets[key.net_index];
  if (net.getType() != PhysicalNetlist::PhysNetlist::NetType::SIGNAL)
  {
    last_error_ = "net is not signal.";
    return false;
  }
  auto stubs = net.getStubs();
  if (key.stub_index >= stubs.size())
  {
    last_error_ = "stub_index out of range.";
    return false;
  }
  if (steps.empty())
  {
    last_error_ = "Empty pip step list.";
    return false;
  }

  auto stub = stubs[key.stub_index];
  // Deep-copy sink segment BEFORE overwriting stub route segment (avoid aliasing)
  capnp::MallocMessageBuilder tmp;
  auto tmp_seg =
      tmp.initRoot<PhysicalNetlist::PhysNetlist::RouteBranch::RouteSegment>();
  CopyRouteSegment(stub.asReader().getRouteSegment(), tmp_seg);
  auto sink_reader = tmp_seg.asReader();

  if (PhysDebugEnabled())
  {
    std::cout << "[route] SetStubRoutePips BEGIN key=(net=" << key.net_index
              << ",stub=" << key.stub_index << ") steps=" << steps.size() << "\n";
    DebugDumpConnRoute(key, 20);
  }

  PhysicalNetlist::PhysNetlist::RouteBranch::Builder current = stub;
  for (std::size_t i = 0; i < steps.size(); ++i)
  {
    ResolvedPip resolved;
    std::string error;
    if (!ResolveStep(steps[i], &resolved, &error))
    {
      last_error_ = error;
      return false;
    }

    // auto pip = current.initRouteSegment().initPip();
    auto seg = current.initRouteSegment();
    auto pip = seg.initPip();

    pip.setTile(resolved.tile_str);
    pip.setWire0(resolved.wire0_str);
    pip.setWire1(resolved.wire1_str);
    pip.setForward(resolved.forward);
    pip.setIsFixed(false);
    pip.setNoSite();

    if (i + 1 == steps.size())
    {
      auto branches = current.initBranches(1);
      auto sink_branch = branches[0];
      CopyRouteSegment(sink_reader, sink_branch.getRouteSegment());
      sink_branch.initBranches(0);
    }
    else
    {
      auto branches = current.initBranches(1);
      current = branches[0];
    }
  }

  if (PhysDebugEnabled())
  {
    DebugDumpConnRoute(key, 50);
    std::cout << "[route] SetStubRoutePips END key=(net=" << key.net_index
              << ",stub=" << key.stub_index << ")\n";
  }

  return true;
}

bool PhysNetlist::SetStubRoutePipsRoutingOnly(const ConnKey &key,
                                              const std::vector<PipStep> &steps,
                                              RoutingOnlyFailReason *out_reason)
{
  return SetStubRoutePipsRoutingOnly(key, steps, 0, out_reason);
}

bool PhysNetlist::SetStubRoutePipsRoutingOnly(const ConnKey &key,
                                              const std::vector<PipStep> &steps,
                                              std::uint32_t source_index,
                                              RoutingOnlyFailReason *out_reason)
{
  auto maybe_log_reject = [&](int step_index,
                              DeviceResources::Device::WireCategory cat0,
                              DeviceResources::Device::WireCategory cat1,
                              const char *reason)
  {
    if (!PhysDebugEnabled())
    {
      return;
    }
    if (routing_only_reject_debug_printed_ >= 5)
    {
      return;
    }
    if (step_index < 0)
    {
      return;
    }
    ++routing_only_reject_debug_printed_;
    std::cout << "[route] routing-only reject key=(net=" << key.net_index
              << ",stub=" << key.stub_index
              << ") step=" << step_index
              << " wire0_cat=" << WireCategoryToString(cat0)
              << " wire1_cat=" << WireCategoryToString(cat1)
              << " reason=" << reason << "\n";
  };

  auto fail = [&](RoutingOnlyFailReason reason, const std::string &msg) -> bool
  {
    last_error_ = msg;
    if (out_reason)
    {
      *out_reason = reason;
    }
    RecordRoutingOnlyFailure(key, reason);
    return false;
  };

  if (!loaded_ || message_ == nullptr)
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, "PhysNetlist not loaded.");
  }
  if (steps.empty())
  {
    return fail(RoutingOnlyFailReason::ROUTING_ONLY_REJECT, "Empty pip step list.");
  }
  if (device_reader_ == nullptr || device_index_ == nullptr)
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, "Device context not set.");
  }

  auto nets = NetlistBuilder().getPhysNets();
  if (key.net_index >= nets.size())
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, "net_index out of range.");
  }
  if (removed_stub_indices_.size() < nets.size())
  {
    removed_stub_indices_.resize(nets.size());
  }
  auto net = nets[key.net_index];
  if (net.getType() != PhysicalNetlist::PhysNetlist::NetType::SIGNAL)
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, "net is not signal.");
  }

  auto stubs_reader = net.asReader().getStubs();
  if (stubs_reader.size() == 0)
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, "stubs list is empty.");
  }
  auto &removed = removed_stub_indices_[key.net_index];
  auto it = std::lower_bound(removed.begin(), removed.end(), key.stub_index);
  if (it != removed.end() && *it == key.stub_index)
  {
    return fail(RoutingOnlyFailReason::ROUTING_ONLY_REJECT,
                "stub already moved from stubs list.");
  }
  std::size_t removed_before = static_cast<std::size_t>(it - removed.begin());
  if (key.stub_index < removed_before)
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL,
                "stub_index underflow after removal mapping.");
  }
  std::uint32_t stub_index =
      key.stub_index - static_cast<std::uint32_t>(removed_before);
  if (stub_index >= stubs_reader.size())
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, "stub_index out of range.");
  }

  auto stub_reader = stubs_reader[stub_index];
  if (!StubRootIsSiteLike(stub_reader))
  {
    if (PhysDebugEnabled() && routing_only_no_boundary_debug_printed_ < 5)
    {
      ++routing_only_no_boundary_debug_printed_;
      std::cout << "[route] routing-only stub reject key=(net=" << key.net_index
                << ",stub=" << key.stub_index
                << ") root=" << RouteSegWhichToStr(stub_reader.getRouteSegment().which())
                << " chain=" << SummarizeRouteBranch(stub_reader, 10) << "\n";
    }
    return fail(RoutingOnlyFailReason::ROUTING_ONLY_REJECT,
                "Stub root is not sitePin/belPin.");
  }

  StubEndpoint source_ep;
  if (!GetSourceEndpoint(key.net_index, source_index, &source_ep))
  {
    if (PhysDebugEnabled() && routing_only_no_boundary_debug_printed_ < 5)
    {
      ++routing_only_no_boundary_debug_printed_;
      std::cout << "[route] routing-only source missing key=(net=" << key.net_index
                << ",stub=" << key.stub_index
                << ") source_index=" << source_index << "\n";
    }
    return fail(RoutingOnlyFailReason::NO_BOUNDARY,
                "Source endpoint not found.");
  }

  auto sources = net.getSources();
  if (sources.size() == 0)
  {
    return fail(RoutingOnlyFailReason::NO_BOUNDARY, "sources list is empty.");
  }
  if (source_index >= sources.size())
  {
    return fail(RoutingOnlyFailReason::NO_BOUNDARY, "source_index out of range.");
  }
  RouteBranch::Builder source_branch = sources[source_index];
  if (!FindBranchByEndpoint(sources[source_index], source_ep, &source_branch))
  {
    if (PhysDebugEnabled() && routing_only_no_boundary_debug_printed_ < 5)
    {
      ++routing_only_no_boundary_debug_printed_;
      std::cout << "[route] routing-only source miss key=(net=" << key.net_index
                << ",stub=" << key.stub_index
                << ") source_index=" << source_index
                << " src_kind=" << static_cast<int>(source_ep.kind)
                << " chain=" << SummarizeRouteBranch(
                       sources[source_index].asReader(), 10)
                << "\n";
    }
    return fail(RoutingOnlyFailReason::NO_BOUNDARY, "Source branch not found.");
  }

  std::vector<ResolvedPip> resolved_steps;
  resolved_steps.reserve(steps.size());
  for (std::size_t i = 0; i < steps.size(); ++i)
  {
    const auto &step = steps[i];
    std::uint32_t tile_type_id = kInvalidId;
    std::uint32_t wire0_local = kInvalidId;
    std::uint32_t wire1_local = kInvalidId;
    std::string error;
    if (!DecodeStep(step, &tile_type_id, &wire0_local, &wire1_local, &error))
    {
      return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, error);
    }
    std::uint32_t wire0_id =
        device_index_->GetWireIdForTileWire(step.tile_id, wire0_local);
    std::uint32_t wire1_id =
        device_index_->GetWireIdForTileWire(step.tile_id, wire1_local);
    if (wire0_id == DeviceIndex::kInvalidId || wire1_id == DeviceIndex::kInvalidId)
    {
      return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL,
                  "Routing-only step uses invalid wire ids.");
    }

    auto cat0 = device_index_->GetWireCategoryForWire(wire0_id);
    auto cat1 = device_index_->GetWireCategoryForWire(wire1_id);
    bool allowed0 = (cat0 == DeviceResources::Device::WireCategory::GENERAL ||
                     cat0 == DeviceResources::Device::WireCategory::SPECIAL);
    bool allowed1 = (cat1 == DeviceResources::Device::WireCategory::GENERAL ||
                     cat1 == DeviceResources::Device::WireCategory::SPECIAL);
    if (!allowed0 || !allowed1)
    {
      const char *reason = nullptr;
      if (cat0 == DeviceResources::Device::WireCategory::GLOBAL ||
          cat1 == DeviceResources::Device::WireCategory::GLOBAL)
      {
        reason = "REJECT_GLOBAL";
      }
      else
      {
        reason = "REJECT_UNKNOWN_CATEGORY";
      }
      maybe_log_reject(static_cast<int>(i), cat0, cat1, reason);
      return fail(RoutingOnlyFailReason::ROUTING_ONLY_REJECT,
                  "Routing-only step uses disallowed wire category.");
    }

    ResolvedPip resolved;
    if (!ResolveStep(step, &resolved, &error))
    {
      return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, error);
    }
    resolved_steps.push_back(resolved);
  }
  if (resolved_steps.empty())
  {
    return fail(RoutingOnlyFailReason::ROUTING_ONLY_REJECT,
                "No routing-only steps to apply.");
  }
  auto orphanage = capnp::Orphanage::getForMessageContaining(net);

  // 冻结旧 stubs
  auto old_stubs_orphan = net.disownStubs();
  auto old_reader = old_stubs_orphan.getReader();

  if (stub_index >= old_reader.size())
  {
    // 理论上前面已检查过，这里仅防御
    net.adoptStubs(kj::mv(old_stubs_orphan));
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL, "stub_index out of range.");
  }

  // 先拷贝要搬走的 stub 子树（后面挂回 sources）
  auto stub_orphan = orphanage.newOrphanCopy(old_reader[stub_index]);

  // 重建 stubs（不含 stub_index）
  const uint32_t new_size = old_reader.size() > 0 ? old_reader.size() - 1 : 0;
  auto new_stubs_orphan =
      orphanage.newOrphan<capnp::List<RouteBranch>>(new_size);
  auto new_stubs_builder = new_stubs_orphan.get();

  uint32_t dst = 0;
  for (uint32_t i = 0; i < old_reader.size(); ++i)
  {
    if (i == stub_index)
      continue;
    new_stubs_builder.setWithCaveats(dst, old_reader[i]);
    ++dst;
  }

  if (dst != new_size)
  {
    net.adoptStubs(kj::mv(old_stubs_orphan));
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL,
                "Internal error: stubs rebuild size mismatch.");
  }

  // old_stubs_orphan 让其析构丢弃即可（不再 adopt 回去）

  net.adoptStubs(kj::mv(new_stubs_orphan));

  CopyDebugContext source_dbg;
  source_dbg.strings = &strings_;
  source_dbg.net_index = key.net_index;
  source_dbg.stub_index = key.stub_index;
  source_dbg.label = "source";

  RouteBranch::Builder current = source_branch;
  for (const auto &resolved : resolved_steps)
  {
    RouteBranch::Builder child = AppendChildBranch(current, orphanage, &source_dbg);
    auto pip = child.initRouteSegment().initPip();
    pip.setTile(resolved.tile_str);
    pip.setWire0(resolved.wire0_str);
    pip.setWire1(resolved.wire1_str);
    pip.setForward(resolved.forward);
    pip.setIsFixed(false);
    pip.setNoSite();
    current = child;
  }
  CopyDebugContext adopt_dbg;
  adopt_dbg.strings = &strings_;
  adopt_dbg.net_index = key.net_index;
  adopt_dbg.stub_index = key.stub_index;
  adopt_dbg.label = "adopt";
  if (!AppendChildOrphan(current, orphanage, kj::mv(stub_orphan), &adopt_dbg))
  {
    return fail(RoutingOnlyFailReason::STEP_DECODE_FAIL,
                "Failed to adopt stub orphan into source tree.");
  }

  // if (!ValidateBelPinsUnderDebug())
  // {
  //   return fail(RoutingOnlyFailReason::ROUTING_ONLY_REJECT,
  //               "BEL_PIN validation failed.");
  // }

  removed.insert(it, key.stub_index);
  return true;
}

void PhysNetlist::SyncStringList() const
{
  auto new_list = NetlistBuilder().initStrList(strings_.size());
  for (std::uint32_t i = 0; i < strings_.size(); ++i)
  {
    new_list.set(i, strings_[i]);
  }
}

bool PhysNetlist::Write(const std::string &out_path) const
{
  if (!loaded_ || message_ == nullptr)
  {
    return false;
  }
  auto start_time = std::chrono::steady_clock::now();

  if (!ValidateBelPinsUnderDebug())
  {
    return false;
  }

  if (strings_.size() > std::numeric_limits<std::uint32_t>::max())
  {
    return false;
  }
  capnp::MallocMessageBuilder write_builder(
      capnp::SUGGESTED_FIRST_SEGMENT_WORDS,
      capnp::AllocationStrategy::FIXED_SIZE);
  auto write_any = write_builder.getRoot<capnp::AnyPointer>();
  write_any.setAs<PhysicalNetlist::PhysNetlist>(NetlistReader());
  auto write_root = write_any.getAs<PhysicalNetlist::PhysNetlist>();
  auto str_list = write_root.initStrList(static_cast<std::uint32_t>(strings_.size()));
  for (std::uint32_t i = 0; i < strings_.size(); ++i)
  {
    str_list.set(i, strings_[i]);
  }
  auto write_reader = write_root.asReader();
  kj::Array<capnp::word> words = capnp::messageToFlatArray(write_builder);
  if (PhysJavaCompatEnabled())
  {
    // Re-serialize through a fresh message with a large first segment so that the
    // output becomes single-segment (more compatible with older capnproto-java).
    capnp::MallocMessageBuilder compat_builder(words.size() + 1024);
    auto any_root = compat_builder.getRoot<capnp::AnyPointer>();
    any_root.setAs<PhysicalNetlist::PhysNetlist>(write_reader);
    words = capnp::messageToFlatArray(compat_builder);
  }
  if (PhysDebugEnabled() && words.size() > 0)
  {
    auto u32 = reinterpret_cast<const std::uint32_t *>(words.begin());
    std::uint32_t seg_count = u32[0] + 1;
    std::uint32_t size0_words = u32[1];
    std::cout << "[route] phys serialize segments=" << seg_count
              << " seg0_words=" << size0_words
              << " java_compat=" << (PhysJavaCompatEnabled() ? 1 : 0)
              << "\n";
  }
  if (PhysDebugEnabled() && PhysRoundTripEnabled())
  {
    std::cout << "[route] roundtrip validate start (in-memory)\n";
    if (!ValidateRoundTripStructureUnderDebug(words))
    {
      return false;
    }
    std::cout << "[route] roundtrip validate ok (in-memory)\n";
  }
  kj::ArrayPtr<const kj::byte> bytes = words.asBytes();

  std::string error;
  if (!WriteGzipFile(out_path, bytes, &error))
  {
    return false;
  }

  if (PhysDebugEnabled() && PhysRoundTripEnabled())
  {
    std::string gzip_data;
    std::string read_error;
    if (!ReadGzipFile(out_path, &gzip_data, &read_error))
    {
      std::cout << "[route] roundtrip validate FAIL (readback): "
                << read_error << "\n";
      return false;
    }

    std::size_t word_count =
        (gzip_data.size() + sizeof(capnp::word) - 1) / sizeof(capnp::word);
    kj::Array<capnp::word> readback_words = kj::heapArray<capnp::word>(word_count);
    std::memset(readback_words.begin(), 0, word_count * sizeof(capnp::word));
    if (!gzip_data.empty())
    {
      std::memcpy(readback_words.begin(), gzip_data.data(), gzip_data.size());
    }

    std::cout << "[route] roundtrip validate start (readback)\n";
    if (!ValidateRoundTripStructureUnderDebug(readback_words))
    {
      return false;
    }
    std::cout << "[route] roundtrip validate ok (readback)\n";
  }

  auto end_time = std::chrono::steady_clock::now();
  std::chrono::duration<double> elapsed = end_time - start_time;
  std::size_t added_strings = 0;
  if (strings_.size() >= original_string_count_)
  {
    added_strings = strings_.size() - original_string_count_;
  }
  std::cout << "[route] phys write ok=1 bytes=" << bytes.size()
            << " addedStrings=" << added_strings
            << " sec=" << elapsed.count() << "\n";

  return true;
}

const std::string &PhysNetlist::GetString(std::uint32_t index) const
{
  if (index < strings_.size())
  {
    return strings_[index];
  }
  return empty_string_;
}

void PhysNetlist::ResetRoutingOnlyFailureStats()
{
  routing_only_stats_ = RoutingOnlyFailureStats();
  routing_only_examples_.clear();
  routing_only_reject_debug_printed_ = 0;
  routing_only_no_boundary_debug_printed_ = 0;
}

void PhysNetlist::RecordRoutingOnlyFailure(const ConnKey &key,
                                           RoutingOnlyFailReason reason)
{
  switch (reason)
  {
  case RoutingOnlyFailReason::NO_BOUNDARY:
    routing_only_stats_.no_boundary++;
    break;
  case RoutingOnlyFailReason::NON_LINEAR:
    routing_only_stats_.non_linear++;
    break;
  case RoutingOnlyFailReason::STEP_DECODE_FAIL:
    routing_only_stats_.step_decode_fail++;
    break;
  case RoutingOnlyFailReason::ROUTING_ONLY_REJECT:
    routing_only_stats_.routing_only_reject++;
    break;
  default:
    break;
  }

  if (routing_only_examples_.size() < 5)
  {
    routing_only_examples_.push_back(RoutingOnlyFailureEntry{key, reason});
  }
}

const char *PhysNetlist::RoutingOnlyReasonToString(RoutingOnlyFailReason reason)
{
  switch (reason)
  {
  case RoutingOnlyFailReason::NO_BOUNDARY:
    return "NO_BOUNDARY";
  case RoutingOnlyFailReason::NON_LINEAR:
    return "NON_LINEAR";
  case RoutingOnlyFailReason::STEP_DECODE_FAIL:
    return "STEP_DECODE_FAIL";
  case RoutingOnlyFailReason::ROUTING_ONLY_REJECT:
    return "ROUTING_ONLY_REJECT";
  default:
    return "UNKNOWN";
  }
}

void PhysNetlist::LogRoutingOnlyFailureSummary(std::size_t max_examples) const
{
  std::uint64_t total = routing_only_stats_.no_boundary +
                        routing_only_stats_.non_linear +
                        routing_only_stats_.step_decode_fail +
                        routing_only_stats_.routing_only_reject;
  if (total == 0)
  {
    return;
  }

  std::cout << "[route] routing-only summary total=" << total
            << " no_boundary=" << routing_only_stats_.no_boundary
            << " non_linear=" << routing_only_stats_.non_linear
            << " step_decode_fail=" << routing_only_stats_.step_decode_fail
            << " routing_only_reject=" << routing_only_stats_.routing_only_reject
            << "\n";

  std::size_t limit = std::min(max_examples, routing_only_examples_.size());
  for (std::size_t i = 0; i < limit; ++i)
  {
    const auto &entry = routing_only_examples_[i];
    std::cout << "[route] routing-only fail key=(net=" << entry.key.net_index
              << ",stub=" << entry.key.stub_index
              << ") reason=" << RoutingOnlyReasonToString(entry.reason)
              << "\n";
  }
}
