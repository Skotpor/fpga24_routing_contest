#include "device_reader.h"

#include <kj/exception.h>
#include <zlib.h>

#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "DeviceResources.capnp.h"

namespace {

bool ReadGzipFile(const std::string& path, std::string* out, std::string* error) {
  if (out == nullptr) {
    if (error) {
      *error = "Output buffer is null.";
    }
    return false;
  }
  out->clear();
  gzFile file = gzopen(path.c_str(), "rb");
  if (!file) {
    if (error) {
      *error = "Failed to open gzip file: " + path;
    }
    return false;
  }

  const std::size_t kBufferSize = 1 << 20;
  std::vector<char> buffer(kBufferSize);
  int bytes_read = 0;
  while (true) {
    bytes_read = gzread(file, buffer.data(), static_cast<unsigned int>(kBufferSize));
    if (bytes_read > 0) {
      out->append(buffer.data(), static_cast<std::size_t>(bytes_read));
      continue;
    }
    if (bytes_read == 0) {
      break;
    }
    int errnum = 0;
    const char* err = gzerror(file, &errnum);
    if (error) {
      *error = std::string("Gzip read failed: ") + (err ? err : "unknown error");
    }
    gzclose(file);
    return false;
  }

  gzclose(file);
  return true;
}

}  // namespace

void DeviceReader::Reset() {
  loaded_ = false;
  words_ = kj::Array<capnp::word>();
  reader_.reset();
  device_reader_ = DeviceResources::Device::Reader();
  tile_type_count_ = 0;
  tile_count_ = 0;
  wire_type_count_ = 0;
  wire_count_ = 0;
  node_count_ = 0;
  pip_count_ = 0;
  strings_.clear();
  last_error_.clear();
}

bool DeviceReader::LoadDevice(const std::string& path) {
  Reset();

  std::string gzip_data;
  std::string error;
  if (!ReadGzipFile(path, &gzip_data, &error)) {
    last_error_ = error;
    return false;
  }

  try {
    std::size_t word_count =
        (gzip_data.size() + sizeof(capnp::word) - 1) / sizeof(capnp::word);
    words_ = kj::heapArray<capnp::word>(word_count);
    std::memset(words_.begin(), 0, word_count * sizeof(capnp::word));
    if (!gzip_data.empty()) {
      std::memcpy(words_.begin(), gzip_data.data(), gzip_data.size());
    }

    capnp::ReaderOptions options;
    options.traversalLimitInWords = std::numeric_limits<std::uint64_t>::max();
    options.nestingLimit = 1 << 16;
    reader_ = std::make_unique<capnp::FlatArrayMessageReader>(words_.asPtr(), options);
    device_reader_ = reader_->getRoot<DeviceResources::Device>();

    auto tile_types = device_reader_.getTileTypeList();
    auto tiles = device_reader_.getTileList();
    auto wire_types = device_reader_.getWireTypes();
    auto wires = device_reader_.getWires();
    auto nodes = device_reader_.getNodes();
    auto str_list = device_reader_.getStrList();

    tile_type_count_ = tile_types.size();
    tile_count_ = tiles.size();
    wire_type_count_ = wire_types.size();
    wire_count_ = wires.size();
    node_count_ = nodes.size();

    std::uint64_t pip_total = 0;
    for (auto tile_type : tile_types) {
      pip_total += tile_type.getPips().size();
    }
    pip_count_ = pip_total;

    strings_.reserve(str_list.size());
    for (auto text : str_list) {
      strings_.push_back(std::string(text.cStr()));
    }
    loaded_ = true;
  } catch (const kj::Exception& ex) {
    last_error_ = std::string(ex.getDescription().cStr());
    return false;
  } catch (const std::exception& ex) {
    last_error_ = ex.what();
    return false;
  }

  return true;
}
