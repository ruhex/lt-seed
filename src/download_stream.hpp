#pragma once

#include "engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>

namespace ltseed {

namespace download {

inline std::string rfc5987_encode(std::string_view input) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(input.size() * 2);
  for (unsigned char c : input) {
    const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
                            c == '~';
    if (unreserved) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0x0F]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

inline std::string ascii_fallback_filename(std::string_view name) {
  std::string out;
  out.reserve(name.size());
  for (unsigned char c : name) {
    if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\' && c != '/' && c != ';') {
      out.push_back(static_cast<char>(c));
    } else if (c >= 0x80 || c == ' ') {
      out.push_back('_');
    }
  }
  if (out.empty()) out = "download";
  return out;
}

inline std::string make_content_disposition(std::string_view filename, bool inline_mode = false) {
  return std::string(inline_mode ? "inline" : "attachment") + "; filename=\"" +
         ascii_fallback_filename(filename) + "\"; filename*=UTF-8''" + rfc5987_encode(filename);
}

inline std::string_view mime_type_for_path(const std::filesystem::path& p) {
  std::string ext = p.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (ext == ".mp4" || ext == ".m4v") return "video/mp4";
  if (ext == ".webm") return "video/webm";
  if (ext == ".mov") return "video/quicktime";
  if (ext == ".mkv") return "video/x-matroska";
  if (ext == ".ogv") return "video/ogg";
  if (ext == ".avi") return "video/x-msvideo";
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".png") return "image/png";
  if (ext == ".webp") return "image/webp";
  if (ext == ".gif") return "image/gif";
  if (ext == ".avif") return "image/avif";
  if (ext == ".mp3") return "audio/mpeg";
  if (ext == ".m4a") return "audio/mp4";
  if (ext == ".ogg") return "audio/ogg";
  if (ext == ".flac") return "audio/flac";
  if (ext == ".wav") return "audio/wav";
  return "application/octet-stream";
}

struct ByteRange {
  std::uint64_t start = 0;
  std::uint64_t end = 0; // inclusive
  bool partial = false;
  bool unsatisfiable = false;
};

// Parses a single HTTP Range header ("bytes=start-end", "bytes=start-", "bytes=-suffix").
inline ByteRange parse_byte_range(std::string_view header, std::uint64_t total_size) {
  ByteRange r;
  if (header.empty()) {
    r.start = 0;
    r.end = total_size > 0 ? total_size - 1 : 0;
    return r;
  }
  if (total_size == 0) {
    r.unsatisfiable = true;
    return r;
  }
  if (header.rfind("bytes=", 0) != 0) {
    r.start = 0;
    r.end = total_size - 1;
    return r;
  }
  std::string_view spec = header.substr(6);
  const auto comma = spec.find(',');
  if (comma != std::string_view::npos) spec = spec.substr(0, comma);
  const auto dash = spec.find('-');
  if (dash == std::string_view::npos) {
    r.unsatisfiable = true;
    return r;
  }

  const std::string_view s_part = spec.substr(0, dash);
  const std::string_view e_part = spec.substr(dash + 1);

  try {
    if (s_part.empty()) {
      // Suffix range: bytes=-N
      const std::uint64_t suffix = std::stoull(std::string(e_part));
      if (suffix == 0) {
        r.unsatisfiable = true;
        return r;
      }
      r.start = (suffix >= total_size) ? 0 : (total_size - suffix);
      r.end = total_size - 1;
    } else {
      r.start = std::stoull(std::string(s_part));
      if (r.start >= total_size) {
        r.unsatisfiable = true;
        return r;
      }
      if (e_part.empty()) {
        r.end = total_size - 1;
      } else {
        r.end = std::min<std::uint64_t>(static_cast<std::uint64_t>(std::stoull(std::string(e_part))),
                                        total_size - 1);
        if (r.end < r.start) {
          r.unsatisfiable = true;
          return r;
        }
      }
    }
  } catch (...) {
    r.unsatisfiable = true;
    return r;
  }

  r.partial = true;
  return r;
}

// ---------------------------------------------------------------------------
// PAX / USTAR TAR header builder (supports >8 GiB files and arbitrary UTF-8 paths)
// ---------------------------------------------------------------------------
inline std::string make_pax_record(std::string_view key, std::string_view value) {
  // Format: "<len> <key>=<value>\n" where <len> includes itself
  const std::size_t base_len = 1 + key.size() + 1 + value.size() + 1;
  std::size_t total = base_len + 1;
  for (int i = 0; i < 4; ++i) {
    const std::size_t digits = std::to_string(total).size();
    total = base_len + digits;
  }
  return std::to_string(total) + " " + std::string(key) + "=" + std::string(value) + "\n";
}

inline std::array<char, 512> make_ustar_header(std::string_view name, std::uint64_t size,
                                               char typeflag, std::int64_t mtime) {
  std::array<char, 512> hdr{};
  const std::size_t name_len = std::min<std::size_t>(name.size(), 99);
  std::memcpy(hdr.data(), name.data(), name_len);
  std::snprintf(hdr.data() + 100, 8, "%07o", typeflag == 'x' ? 0644u : 0644u);
  std::snprintf(hdr.data() + 108, 8, "%07o", 0u);
  std::snprintf(hdr.data() + 116, 8, "%07o", 0u);
  constexpr std::uint64_t kMaxOctalSize = 077777777777ULL;
  std::snprintf(hdr.data() + 124, 12, "%011llo",
                static_cast<unsigned long long>(std::min(size, kMaxOctalSize)));
  std::snprintf(hdr.data() + 136, 12, "%011llo",
                static_cast<unsigned long long>(mtime > 0 ? mtime : 0));
  std::memset(hdr.data() + 148, ' ', 8); // checksum placeholder
  hdr[156] = typeflag;
  std::memcpy(hdr.data() + 257, "ustar", 6); // "ustar\0"
  hdr[263] = '0';
  hdr[264] = '0';

  unsigned int sum = 0;
  for (char c : hdr) sum += static_cast<unsigned char>(c);
  std::snprintf(hdr.data() + 148, 7, "%06o", sum);
  hdr[154] = '\0';
  hdr[155] = ' ';
  return hdr;
}

inline std::vector<char> build_tar_entry_prefix(std::string_view rel_path, std::uint64_t file_size,
                                                std::int64_t mtime) {
  constexpr std::uint64_t kMaxOctalSize = 077777777777ULL;
  bool needs_pax = (rel_path.size() > 99) || (file_size > kMaxOctalSize);
  if (!needs_pax) {
    for (unsigned char c : rel_path) {
      if (c >= 0x80) {
        needs_pax = true;
        break;
      }
    }
  }

  std::vector<char> out;
  if (needs_pax) {
    std::string pax = make_pax_record("path", rel_path);
    if (file_size > kMaxOctalSize) {
      pax += make_pax_record("size", std::to_string(file_size));
    }
    const auto pax_hdr = make_ustar_header("PaxHeader/file", pax.size(), 'x', mtime);
    out.insert(out.end(), pax_hdr.begin(), pax_hdr.end());
    out.insert(out.end(), pax.begin(), pax.end());
    const std::size_t pad = (512 - (pax.size() % 512)) % 512;
    out.insert(out.end(), pad, '\0');
  }

  const auto file_hdr =
      make_ustar_header(rel_path, file_size > kMaxOctalSize ? 0 : file_size, '0', mtime);
  out.insert(out.end(), file_hdr.begin(), file_hdr.end());
  return out;
}

// ---------------------------------------------------------------------------
// Async single-file streamer (64 KiB chunks, supports HTTP Range)
// ---------------------------------------------------------------------------
class AsyncFileDownload : public std::enable_shared_from_this<AsyncFileDownload> {
public:
  AsyncFileDownload(boost::beast::tcp_stream&& stream, std::string response_headers,
                    std::filesystem::path file_path, std::uint64_t offset, std::uint64_t length,
                    bool head_only)
      : stream_(std::move(stream)),
        headers_(std::move(response_headers)),
        file_path_(std::move(file_path)),
        offset_(offset),
        remaining_(length),
        head_only_(head_only) {}

  void start() {
    stream_.expires_never();
    if (!head_only_ && remaining_ > 0) {
      file_.open(file_path_, std::ios::binary);
      if (file_) {
        file_.seekg(static_cast<std::streamoff>(offset_), std::ios::beg);
      }
    }
    boost::asio::async_write(
        stream_, boost::asio::buffer(headers_),
        [self = shared_from_this()](boost::beast::error_code ec, std::size_t) {
          if (ec || self->head_only_ || self->remaining_ == 0) {
            self->close();
            return;
          }
          self->write_next_chunk();
        });
  }

private:
  void write_next_chunk() {
    if (remaining_ == 0) {
      close();
      return;
    }
    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(buf_.size(), remaining_));
    std::size_t got = 0;
    if (file_) {
      file_.read(buf_.data(), static_cast<std::streamsize>(want));
      got = static_cast<std::size_t>(file_.gcount());
    }
    if (got < want) {
      std::memset(buf_.data() + got, 0, want - got);
    }
    remaining_ -= want;

    boost::asio::async_write(
        stream_, boost::asio::buffer(buf_.data(), want),
        [self = shared_from_this()](boost::beast::error_code ec, std::size_t) {
          if (ec) {
            self->close();
            return;
          }
          self->write_next_chunk();
        });
  }

  void close() {
    boost::beast::error_code ec;
    stream_.socket().shutdown(boost::asio::ip::tcp::socket::shutdown_send, ec);
  }

  boost::beast::tcp_stream stream_;
  std::string headers_;
  std::filesystem::path file_path_;
  std::ifstream file_;
  std::uint64_t offset_ = 0;
  std::uint64_t remaining_ = 0;
  bool head_only_ = false;
  std::array<char, 65536> buf_{};
};

// ---------------------------------------------------------------------------
// Async uncompressed PAX/USTAR TAR archive streamer (0% CPU compression, 0 SSD writes)
// ---------------------------------------------------------------------------
struct TarFileItem {
  std::string rel_path;
  std::filesystem::path abs_path;
  std::uint64_t size = 0;
  std::int64_t mtime = 0;
  std::vector<char> header_bytes;
};

class AsyncTarDownload : public std::enable_shared_from_this<AsyncTarDownload> {
public:
  AsyncTarDownload(boost::beast::tcp_stream&& stream, std::string response_headers,
                   std::vector<TarFileItem> items, bool head_only)
      : stream_(std::move(stream)),
        headers_(std::move(response_headers)),
        items_(std::move(items)),
        head_only_(head_only) {}

  void start() {
    stream_.expires_never();
    boost::asio::async_write(
        stream_, boost::asio::buffer(headers_),
        [self = shared_from_this()](boost::beast::error_code ec, std::size_t) {
          if (ec || self->head_only_) {
            self->close();
            return;
          }
          self->next_entry();
        });
  }

private:
  void next_entry() {
    if (cur_idx_ >= items_.size()) {
      // Final 1024-byte TAR end-of-archive zero marker
      trailer_.fill('\0');
      boost::asio::async_write(
          stream_, boost::asio::buffer(trailer_),
          [self = shared_from_this()](boost::beast::error_code, std::size_t) { self->close(); });
      return;
    }

    auto& item = items_[cur_idx_];
    cur_file_.close();
    cur_file_.clear();
    if (item.size > 0) {
      cur_file_.open(item.abs_path, std::ios::binary);
    }
    cur_remaining_ = item.size;
    cur_pad_ = static_cast<std::size_t>((512 - (item.size % 512)) % 512);

    boost::asio::async_write(
        stream_, boost::asio::buffer(item.header_bytes),
        [self = shared_from_this()](boost::beast::error_code ec, std::size_t) {
          if (ec) {
            self->close();
            return;
          }
          self->write_file_chunk();
        });
  }

  void write_file_chunk() {
    if (cur_remaining_ == 0) {
      if (cur_pad_ > 0) {
        std::memset(buf_.data(), 0, cur_pad_);
        const std::size_t pad = cur_pad_;
        cur_pad_ = 0;
        boost::asio::async_write(
            stream_, boost::asio::buffer(buf_.data(), pad),
            [self = shared_from_this()](boost::beast::error_code ec, std::size_t) {
              if (ec) {
                self->close();
                return;
              }
              ++self->cur_idx_;
              self->next_entry();
            });
        return;
      }
      ++cur_idx_;
      next_entry();
      return;
    }

    const std::size_t want =
        static_cast<std::size_t>(std::min<std::uint64_t>(buf_.size(), cur_remaining_));
    std::size_t got = 0;
    if (cur_file_) {
      cur_file_.read(buf_.data(), static_cast<std::streamsize>(want));
      got = static_cast<std::size_t>(cur_file_.gcount());
    }
    if (got < want) {
      std::memset(buf_.data() + got, 0, want - got);
    }
    cur_remaining_ -= want;

    boost::asio::async_write(
        stream_, boost::asio::buffer(buf_.data(), want),
        [self = shared_from_this()](boost::beast::error_code ec, std::size_t) {
          if (ec) {
            self->close();
            return;
          }
          self->write_file_chunk();
        });
  }

  void close() {
    cur_file_.close();
    boost::beast::error_code ec;
    stream_.socket().shutdown(boost::asio::ip::tcp::socket::shutdown_send, ec);
  }

  boost::beast::tcp_stream stream_;
  std::string headers_;
  std::vector<TarFileItem> items_;
  bool head_only_ = false;

  std::size_t cur_idx_ = 0;
  std::ifstream cur_file_;
  std::uint64_t cur_remaining_ = 0;
  std::size_t cur_pad_ = 0;
  std::array<char, 65536> buf_{};
  std::array<char, 1024> trailer_{};
};

} // namespace download

} // namespace ltseed
